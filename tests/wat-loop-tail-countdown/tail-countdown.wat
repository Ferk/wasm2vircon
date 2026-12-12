(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)

  (func $run (param $ptr i32) (param $remaining i32) (result i32)
    (local $field i32)
    (loop $again
      (i32.store (local.get $ptr) (local.get $remaining))
      (i32.store
        (local.tee $field (i32.add (local.get $ptr) (i32.const 4)))
        (i32.load (local.get $ptr)))
      (if (i32.eq (local.get $remaining) (i32.const 2))
        (then (i32.store (local.get $field) (i32.const 5))))
      (local.set $ptr (i32.add (local.get $ptr) (i32.const 8)))
      (br_if $again
        (local.tee $remaining (i32.sub (local.get $remaining) (i32.const 1)))))
    (i32.add (local.get $remaining)
      (i32.add (i32.load (local.get $field))
        (i32.load offset=4 (i32.sub (local.get $ptr) (i32.const 16))))))

  ;; The same countdown cannot guard an envelope based on the old pointer
  ;; when even the first iteration touches memory after advancing it.
  (func $after_update (param $ptr i32) (param $remaining i32)
    (loop $again
      (local.set $ptr (i32.add (local.get $ptr) (i32.const 8)))
      (i32.store (local.get $ptr) (i32.const 33))
      (i32.store offset=4 (local.get $ptr) (i32.const 44))
      (br_if $again
        (local.tee $remaining (i32.sub (local.get $remaining) (i32.const 1))))))

  (func (export "main")
    (call $point
      (i32.and
        (i32.eq (call $run (i32.const 0) (i32.const 2)) (i32.const 6))
        (i32.eq (call $run (i32.const 33) (i32.const 2)) (i32.const 6)))
      (i32.const 809))
    (call $after_update (i32.const 65528) (i32.const 1))))
