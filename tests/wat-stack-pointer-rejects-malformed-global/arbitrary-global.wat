(module
  (global $__stack_pointer i32 (i32.const 7))
  (memory 1)
  (func $entry (result i32)
    (global.get $__stack_pointer))
  (export "entry" (func $entry)))
