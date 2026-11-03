(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1 2)
  (func $helper (i32.store (i32.const 900) (i32.const 1)))
  ;; Stores can change this memory-backed limit. P0 must not hoist the load.
  (func $mutable_bound (result i32)
    (local $i i32) (local $p i32) (local $discard i32)
    (i32.store (i32.const 100) (i32.const 4))
    (loop $scan
      (if (i32.lt_s (local.get $i) (i32.load (i32.const 100)))
        (then
          (local.set $discard (i32.load (local.tee $p
            (i32.add (i32.shl (local.get $i) (i32.const 4)) (i32.const 128)))))
          (local.set $discard (i32.load offset=4 (local.get $p)))
          (i32.store (i32.const 100) (i32.const 0))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $scan))))
    (local.get $i))
  ;; A base local modified in the body is not invariant.
  (func $changing_base (param $limit i32)
    (local $i i32) (local $base i32) (local $discard i32)
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (local.set $discard (i32.load (i32.add (local.get $base)
            (i32.shl (local.get $i) (i32.const 4)))))
          (local.set $discard (i32.load offset=4 (i32.add (local.get $base)
            (i32.shl (local.get $i) (i32.const 4)))))
          (local.set $base (i32.add (local.get $base) (i32.const 16)))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $scan)))))
  ;; memory.grow and defined calls remain conservative barriers.
  (func $growing (param $limit i32)
    (local $i i32) (local $discard i32)
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (local.set $discard (i32.load (i32.shl (local.get $i) (i32.const 4))))
          (local.set $discard (i32.load offset=4 (i32.shl (local.get $i) (i32.const 4))))
          (drop (memory.grow (i32.const 0)))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $scan)))))
  (func $calling (param $limit i32)
    (local $i i32) (local $discard i32)
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (local.set $discard (i32.load (i32.shl (local.get $i) (i32.const 4))))
          (local.set $discard (i32.load offset=4 (i32.shl (local.get $i) (i32.const 4))))
          (call $helper)
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $scan)))))
  ;; A second conditional index assignment invalidates the fixed trip proof.
  (func $extra_increment (param $limit i32)
    (local $i i32) (local $discard i32)
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (local.set $discard (i32.load (i32.shl (local.get $i) (i32.const 4))))
          (local.set $discard (i32.load offset=4 (i32.shl (local.get $i) (i32.const 4))))
          (if (local.get $i) (then (local.set $i (i32.add (local.get $i) (i32.const 1)))))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $scan)))))
  ;; A striding pointer incremented before its accesses is not the legacy
  ;; end-of-iteration pointer recurrence accepted by the new top-loop matcher.
  (func $early_pointer (param $limit i32)
    (local $i i32) (local $p i32) (local $discard i32)
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (local.set $p (i32.add (local.get $p) (i32.const 8)))
          (local.set $discard (i32.load (local.get $p)))
          (local.set $discard (i32.load offset=4 (local.get $p)))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $scan)))))
  ;; This tee observes the scaled index BEFORE the dynamic base is added.
  ;; It must not be reconstructed as if it observed the complete pointer.
  (func $inner_tee (param $limit i32) (param $base i32)
    (local $i i32) (local $p i32) (local $discard i32)
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (local.set $discard (i32.load (i32.add (local.get $base)
            (local.tee $p (i32.shl (local.get $i) (i32.const 4))))))
          (local.set $discard (i32.load offset=4 (i32.add (local.get $base)
            (local.tee $p (i32.shl (local.get $i) (i32.const 4))))))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $scan)))))
  (func $entry
    (local $result i32)
    (local.set $result (call $mutable_bound))
    (call $changing_base (i32.const 2)) (call $growing (i32.const 2))
    (call $calling (i32.const 2)) (call $extra_increment (i32.const 2))
    (call $early_pointer (i32.const 2)) (call $inner_tee (i32.const 2) (i32.const 64))
    (call $point (local.get $result) (i32.const 702)))
  (export "main" (func $entry)))
