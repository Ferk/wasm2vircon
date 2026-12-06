;; Check both words from unconditional, conditional, and fallthrough paths.
(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (func $choose (param $mode i32) (result i64)
    (block $outer (result i64)
      (block $inner (result i64)
        (if (i32.eqz (local.get $mode))
          (then (br $outer (i64.const 0x1122334455667788))))
        (i64.add
          (br_if $inner (i64.const 0x99aabbccffffffff) (i32.eq (local.get $mode) (i32.const 1)))
          (i64.const 1)))))
  (func (export "main")
    (local $ok i32)
    (local.set $ok
      (i32.and
        (i64.eq (call $choose (i32.const 0)) (i64.const 0x1122334455667788))
        (i32.and
          (i64.eq (call $choose (i32.const 1)) (i64.const 0x99aabbccffffffff))
          (i64.eq (call $choose (i32.const 2)) (i64.const 0x99aabbcd00000000)))))
    (call $point (local.get $ok) (i32.const 807))))
