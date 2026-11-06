(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func $scan (param $bad i32)
    (local $i i32) (local $discard i32)
    (loop $walk
      (if (i32.lt_s (local.get $i) (i32.load (i32.const 100)))
        (then
          (i32.store (i32.add (i32.const 128) (i32.shl (local.get $i) (i32.const 4))) (i32.const 7))
          (local.set $discard (i32.load offset=4
            (i32.add (i32.const 128) (i32.shl (local.get $i) (i32.const 4)))))
          (call $point (i32.const 77) (i32.const 708))
          (i32.store (i32.add (local.get $bad) (i32.mul (local.get $i) (i32.const 12))) (i32.const 9))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $walk)))))
  (func $entry
    (i32.store (i32.const 100) (i32.const 2))
    (call $scan (i32.const 65536))
    (call $point (i32.const 99) (i32.const 708)))
  (export "main" (func $entry)))
