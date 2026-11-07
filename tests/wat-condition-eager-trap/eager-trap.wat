(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func $entry
    (local $p i32) (local $q i32) (local $i i32) (local $discard i32)
    (local.set $p (i32.const 256))
    (loop $walk
      (local.set $discard (i32.load (local.tee $q (local.get $p))))
      (local.set $discard (i32.load offset=4 (local.get $p)))
      (call $point (i32.const 77) (i32.const 710))
      ;; OR is eager. The left side invalidates q's former valid field alias;
      ;; the right load must trap even though the left comparison is true.
      (if (i32.or (i32.eq (local.tee $q (i32.const -1)) (i32.const -1))
                  (i32.eq (i32.load (local.get $q)) (i32.const 0)))
        (then (local.set $discard (i32.const 1))))
      (local.set $p (i32.add (local.get $p) (i32.const 8)))
      (br_if $walk (i32.lt_s (local.tee $i (i32.add (local.get $i) (i32.const 1))) (i32.const 2))))
    (call $point (i32.const 99) (i32.const 710)))
  (export "main" (func $entry)))
