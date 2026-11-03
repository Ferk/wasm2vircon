(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1 2)
  ;; The same versioned loop is invoked with ordinary, zero-trip, negative,
  ;; unaligned and wrapping inputs. local.tee's byte pointer is live on return.
  (func $top (param $i i32) (param $limit i32) (param $base i32) (result i32)
    (local $p i32) (local $sum i32)
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (i32.store
            (local.tee $p (i32.add (local.get $base) (i32.shl (local.get $i) (i32.const 4))))
            (i32.add (i32.load (local.get $p)) (i32.const 1)))
          (i32.store offset=4 (local.get $p)
            (i32.add (i32.load offset=4 (local.get $p)) (i32.const 10)))
          (local.set $sum (i32.add (local.get $sum)
            (i32.add (i32.load (local.get $p)) (i32.load offset=4 (local.get $p)))))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $scan))))
    (i32.add (local.get $sum) (local.get $p)))
  ;; A bottom-tested loop exercises multiplication and a constant origin.
  (func $bottom (param $limit i32) (result i32)
    (local $i i32) (local $p i32) (local $sum i32)
    (loop $scan
      (i32.store (local.tee $p
        (i32.add (i32.const 256) (i32.mul (local.get $i) (i32.const 12)))) (local.get $i))
      (i32.store offset=4 (local.get $p) (i32.const 7))
      (local.set $sum (i32.add (local.get $sum)
        (i32.add (i32.load (local.get $p)) (i32.load offset=4 (local.get $p)))))
      (br_if $scan (i32.lt_s
        (local.tee $i (i32.add (local.get $i) (i32.const 1))) (local.get $limit))))
    (local.get $sum))
  ;; Control-flow recognition must also work independently of scaled matching.
  (func $striding (param $limit i32) (result i32)
    (local $i i32) (local $p i32)
    (local.set $p (i32.const 512))
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (i32.store (local.get $p) (i32.const 3))
          (i32.store offset=4 (local.get $p) (i32.const 4))
          (local.set $p (i32.add (local.get $p) (i32.const 8)))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $scan))))
    (i32.add (local.get $p) (local.get $i)))
  ;; Reassigning an alias must stop it from naming the retained native pointer.
  (func $alias_reset (param $limit i32) (result i32)
    (local $i i32) (local $p i32) (local $sum i32)
    (i32.store (i32.const 4096) (i32.const 30))
    (loop $scan
      (if (i32.lt_s (local.get $i) (local.get $limit))
        (then
          (i32.store (local.tee $p (i32.shl (local.get $i) (i32.const 4))) (i32.const 1))
          (i32.store offset=4 (local.get $p) (i32.const 2))
          (local.set $p (i32.const 4096))
          (local.set $sum (i32.add (local.get $sum) (i32.load (local.get $p))))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $scan))))
    (local.get $sum))
  (func $entry
    (local $errors i32)
    (local.set $errors (i32.ne (call $top (i32.const 0) (i32.const 4) (i32.const 128)) (i32.const 220)))
    (local.set $errors (i32.or (local.get $errors)
      (i32.ne (call $top (i32.const 4) (i32.const 4) (i32.const -1)) (i32.const 0))))
    (local.set $errors (i32.or (local.get $errors)
      (i32.ne (call $top (i32.const -1) (i32.const 0) (i32.const 16)) (i32.const 11))))
    (local.set $errors (i32.or (local.get $errors)
      (i32.ne (call $top (i32.const 1) (i32.const 2) (i32.const -16)) (i32.const 22))))
    (local.set $errors (i32.or (local.get $errors)
      (i32.ne (call $top (i32.const 268435456) (i32.const 268435457) (i32.const 0)) (i32.const 33))))
    (local.set $errors (i32.or (local.get $errors)
      (i32.ne (call $top (i32.const 0) (i32.const 1) (i32.const 1025)) (i32.const 1036))))
    (local.set $errors (i32.or (local.get $errors)
      (i32.ne (call $bottom (i32.const 4)) (i32.const 34))))
    (local.set $errors (i32.or (local.get $errors)
      (i32.ne (call $striding (i32.const 4)) (i32.const 548))))
    (local.set $errors (i32.or (local.get $errors)
      (i32.ne (call $alias_reset (i32.const 2)) (i32.const 60))))
    (call $point (local.get $errors) (i32.const 700)))
  (export "main" (func $entry)))
