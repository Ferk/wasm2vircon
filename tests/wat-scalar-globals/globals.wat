(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (global $__stack_pointer (mut i32) (i32.const 65536))
  (global $count (mut i32) (i32.const 7))
  (global $ratio (mut f32) (f32.const 2))
  (global $increment i32 (i32.const 3))
  (memory 1)
  (func $bump (result i32)
    (global.set $count
      (i32.add (global.get $count) (global.get $increment)))
    (global.set $ratio
      (f32.add (global.get $ratio) (f32.const 1)))
    (global.get $count))
  (func $main
    (drop (call $bump))
    (call $point
      (i32.add (global.get $count)
        (f32.eq (global.get $ratio) (f32.const 3)))
      (i32.const 807)))
  (export "increment" (global $increment))
  (export "main" (func $main)))
