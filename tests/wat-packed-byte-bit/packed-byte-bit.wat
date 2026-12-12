(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1)
  (data (i32.const 65532) "\81\a5\00\80")
  (func $check (param $index i32) (local $column i32) (local $expected i32)
    (local.set $expected (i32.and (i32.shr_u (i32.const 0x8000a581) (local.get $index)) (i32.const 1)))
    ;; Evaluate the address first. Its tee also sets the local used by the bit index.
    (if (i32.ne
          (i32.ne
            (i32.and
              (i32.load8_u
                (i32.add (i32.const 65532)
                  (i32.shr_u (local.tee $column (i32.and (local.get $index) (i32.const 31))) (i32.const 3))))
              (i32.shl (i32.const 1) (i32.and (local.get $column) (i32.const 7))))
            (i32.const 0))
          (local.get $expected))
      (then (unreachable)))
    (if (i32.ne
          (i32.and
            (i32.shr_u
              (i32.load8_u (i32.add (i32.const 65532) (i32.shr_u (i32.and (local.get $index) (i32.const 31)) (i32.const 3))))
              (i32.and (local.get $index) (i32.const 7)))
            (i32.const 1))
          (local.get $expected))
      (then (unreachable)))
    ;; With the mask first, the lane is read before the address updates it.
    (local.set $column (i32.const 0))
    (if (i32.eqz
          (i32.ne
            (i32.and
              (i32.shl (i32.const 1) (i32.and (local.get $column) (i32.const 7)))
              (i32.load8_u (i32.add (i32.const 65531) (local.tee $column (i32.const 1)))))
            (i32.const 0)))
      (then (unreachable))))
  (func $edge (param $index i32)
    ;; The masked pointer fits the page, but the memarg pushes the byte past it.
    (call $point
      (i32.and
        (i32.shr_u
          (i32.load8_u offset=1 (i32.add (i32.const 65528) (i32.and (local.get $index) (i32.const 7))))
          (i32.and (local.get $index) (i32.const 7)))
        (i32.const 1))
      (i32.const 819)))
  (func (export "main") (local $index i32)
    (loop $bits
      (call $check (local.get $index))
      (br_if $bits (i32.lt_u (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 32))))
    (call $point (i32.const 32) (i32.const 818))
    (call $edge (i32.const 7))))
