(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func $barrier
    (call $point (i32.const 0) (i32.const 885)))
  (func $worker (param $value i32) (local $saved i32)
    (local.set $saved (i32.add (local.get $value) (i32.const 9)))
    (call $barrier)
    (call $point (local.get $saved) (i32.const 889)))
  (func (export "main")
    (call $worker (i32.const 37))))
