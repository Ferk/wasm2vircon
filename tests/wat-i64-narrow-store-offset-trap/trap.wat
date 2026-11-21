(module
 (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
 (memory 1)
 (func $value (result i64)
  (call $point (i32.const 77) (i32.const 806))
  (i64.const -1))
 (func $store (param $p i32)
  ;; A wrapping i32 addition would incorrectly write to address zero.
  (i64.store32 offset=1 align=1 (local.get $p) (call $value)))
 (func (export "main")
  (call $store (i32.const -1))
  (call $point (i32.const 99) (i32.const 806))))
