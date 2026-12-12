(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func $worker (param $incoming i64) (local $pair i64)
    (local.set $pair (i64.xor (local.get $incoming) (i64.const -1)))
    (call $point (i32.wrap_i64 (local.get $pair)) (i32.const 888)))
  (func (export "main")
    (call $worker (i64.const 0x89abcdef01234567))))
