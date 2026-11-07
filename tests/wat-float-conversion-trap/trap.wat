(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func $guarded (param $x f32)
    (if (i32.and (f32.ge (local.get $x) (f32.const -2147483648))
                 (f32.lt (local.get $x) (f32.const 2147483648)))
      (then
        ;; Reassignment invalidates the dominating finite-range proof.
        (local.set $x (f32.const nan))
        (call $point (i32.const 77) (i32.const 713))
        (drop (i32.trunc_f32_s (local.get $x))))))
  (func $entry
    (call $guarded (f32.const 1))
    (call $point (i32.const 99) (i32.const 713)))
  (export "main" (func $entry)))
