;; The signed trip-count guard must leave the original != latch in the fallback.
(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (data (i32.const 0) "\01\00\00\00\02\00\00\00\04\00\00\00\08\00\00\00")
  (func $sum (param $index i32) (param $limit i32) (result i32)
    (local $pointer i32)
    (local $total i32)
    (loop $again
      (local.set $total
        (i32.add (local.get $total)
          (i32.add (i32.load (local.get $pointer))
                   (i32.load offset=4 (local.get $pointer)))))
      (local.set $pointer (i32.add (local.get $pointer) (i32.const 8)))
      (br_if $again
        (i32.ne (local.get $limit)
          (local.tee $index (i32.add (local.get $index) (i32.const 1))))))
    (local.get $total))
  (func (export "main")
    ;; The fallback must loop twice from -2 to zero, just like Wasm.
    (call $point
      (i32.and (i32.eq (call $sum (i32.const 0) (i32.const 2)) (i32.const 15))
               (i32.eq (call $sum (i32.const -2) (i32.const 0)) (i32.const 15)))
      (i32.const 807))))
