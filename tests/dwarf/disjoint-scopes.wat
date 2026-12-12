(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func $main
    (call $worker (i32.const 37) (i32.const 42)))
  (func $worker (param i32 i32)
    (call $point (local.get 0) (i32.const 885))
    (call $point (local.get 1) (i32.const 886))
    (call $point (local.get 0) (i32.const 887))
    (call $point (local.get 1) (i32.const 888))
    (call $point (local.get 0) (i32.const 889)))
  (export "main" (func $main)))
