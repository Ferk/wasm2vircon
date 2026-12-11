(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func $worker (param $wide i64) (param $value i32) (param $scale f32) (local $sum i32)
    (local.set $sum (i32.add (local.get $value) (i32.const 5)))
    (call $point (local.get $sum) (i32.const 888)))
  (func (export "main")
    (call $worker (i64.const 0) (i32.const 37) (f32.const 1.5))))
