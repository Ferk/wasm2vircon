(module
  (memory 1)
  (func (result f32)
    (f32.sqrt (f32.const 1)))
  (func $world_initialize (result i32)
    (drop (call 0))
    (i32.const 0))
  (export "__original_main" (func $world_initialize)))
