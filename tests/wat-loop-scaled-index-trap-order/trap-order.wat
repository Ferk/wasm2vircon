(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  ;; The complete span is invalid. The fallback must execute the first
  ;; iteration's side effects, then trap on the second iteration's load.
  (func $scan (param $limit i32)
    (local $i i32) (local $p i32) (local $discard i32)
    (loop $scan
      (if (i32.lt_s (local.get $i) (i32.load (i32.const 100)))
        (then
          (local.set $discard (i32.load
            (local.tee $p (i32.add (i32.shl (local.get $i) (i32.const 4)) (i32.const 65520)))))
          (i32.store offset=4 (local.get $p) (i32.const 5))
          (call $point (i32.const 77) (i32.const 701))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $scan)))))
  (func $entry (i32.store (i32.const 100) (i32.const 2)) (call $scan (i32.const 2)) (call $point (i32.const 99) (i32.const 701)))
  (export "main" (func $entry)))
