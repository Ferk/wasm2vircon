(module
  (memory 1)
  (func $main
    (drop
      (f32.sqrt
        (f32.const 1))))
  (export "main" (func $main)))
