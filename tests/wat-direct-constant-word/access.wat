;; Constant word addresses use native absolute operands, including memarg offsets.
(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func (export "main")
    (f32.store offset=4 (i32.const 16) (f32.const 2.5))
    (i32.store offset=4 (i32.const 32) (i32.const 41))
    (call $point
      (i32.add
        (i32.load offset=4 (i32.const 32))
        (f32.eq (f32.load offset=4 (i32.const 16)) (f32.const 2.5)))
      (i32.const 807))))
