(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (global $calls (mut i32) (i32.const 0))
  (func $count (param $x f32) (result f32)
    (global.set $calls (i32.add (global.get $calls) (i32.const 1)))
    (local.get $x))
  (func $folded (param $x f32) (result i32)
    (local $input f32) (local $min_ok i32) (local $fallback i32)
    (local.set $fallback (i32.const 12))
    (global.set $calls (i32.add (global.get $calls) (local.get $fallback)))
    (select
      (select
        (i32.trunc_sat_f32_s (local.tee $input (call $count (local.get $x))))
        (local.tee $fallback
          (select
            (select (i32.const 2147483647) (i32.const -2147483648)
              (local.tee $min_ok (f32.ge (local.get $input) (f32.const -2147483648))))
            (i32.const 0)
            (f32.eq (local.get $input) (local.get $input))))
        (f32.le (local.get $input) (f32.const 2147483520)))
      (local.get $fallback)
      (local.get $min_ok)))
  (func $live (param $x f32) (result i32)
    (local $input f32) (local $min_ok i32) (local $fallback i32)
    (local $again i32)
    (block $done
      (loop $loop
        (br_if $done (local.get $again))
        (drop
          (select
            (select
              (i32.trunc_sat_f32_s (local.tee $input (local.get $x)))
              (local.tee $fallback
                (select
                  (select (i32.const 2147483647) (i32.const -2147483648)
                    (local.tee $min_ok (f32.ge (local.get $input) (f32.const -2147483648))))
                  (i32.const 0)
                  (f32.eq (local.get $input) (local.get $input))))
              (f32.le (local.get $input) (f32.const 2147483520)))
            (local.get $fallback)
            (local.get $min_ok)))
        (local.set $again (i32.const 1))
        (br $loop)))
    (i32.xor (local.get $fallback) (local.get $min_ok)))
  (func (export "main")
    (local $errors i32)
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const -1.75)) (i32.const -1))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const -0.0)) (i32.const 0))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const -2147483904)) (i32.const -2147483648))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const -2147483648)) (i32.const -2147483648))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const 2147483520)) (i32.const 2147483520))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const 2147483648)) (i32.const 2147483647))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const -inf)) (i32.const -2147483648))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const inf)) (i32.const 2147483647))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $folded (f32.const nan:0x123)) (i32.const 0))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $live (f32.const 3)) (i32.const 2147483646))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (global.get $calls) (i32.const 117))))
    (call $point (local.get $errors) (i32.const 712))))
