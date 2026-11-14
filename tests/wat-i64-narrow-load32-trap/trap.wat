(module
 (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
 (memory 1)
 (func $load (param $p i32) (drop (i64.load32_u align=1 (local.get $p))))
 (func (export "main")
  (call $point (i32.const 77) (i32.const 732))
  (call $load (i32.const 65533))
  (call $point (i32.const 99) (i32.const 732))))
