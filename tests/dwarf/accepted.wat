(module
  (global $__stack_pointer (mut i32) (i32.const 65536))
  (memory 1)
  (func $main (result i32)
    (global.set $__stack_pointer
      (i32.sub
        (global.get $__stack_pointer)
        (i32.const 4)))
    (i32.add (call $worker) (i32.const 0)))
  (func $worker (result i32)
    (global.get $__stack_pointer))
  (export "main" (func $main)))
