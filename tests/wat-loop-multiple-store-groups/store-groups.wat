(module
  (import "env" "vircon_gpu_set_drawing_point" (func $point (param i32 i32)))
  (memory 1 2)
  ;; Two independent arrays use different strides. The count can be in a gap
  ;; of either array even when that array's complete envelope crosses it.
  (func $scaled (param $a i32) (param $b i32) (param $limit i32) (result i32)
    (local $i i32) (local $discard i32)
    (i32.store (i32.const 100) (local.get $limit))
    (loop $walk
      (if (i32.lt_s (local.get $i) (i32.load (i32.const 100)))
        (then
          (i32.store (i32.add (local.get $a) (i32.shl (local.get $i) (i32.const 4))) (i32.const 0))
          (local.set $discard (i32.load offset=4
            (i32.add (local.get $a) (i32.shl (local.get $i) (i32.const 4)))))
          (i32.store (i32.add (local.get $b) (i32.mul (local.get $i) (i32.const 12))) (i32.const 0))
          (local.set $discard (i32.load offset=4
            (i32.add (local.get $b) (i32.mul (local.get $i) (i32.const 12)))))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $walk))))
    (local.get $i))
  (func $striding (param $a i32) (param $b i32) (result i32)
    (local $i i32) (local $discard i32)
    (i32.store (i32.const 100) (i32.const 4))
    (loop $walk
      (i32.store (local.get $a) (i32.const 0))
      (local.set $discard (i32.load offset=4 (local.get $a)))
      (i32.store (local.get $b) (i32.const 0))
      (local.set $discard (i32.load offset=4 (local.get $b)))
      (local.set $a (i32.add (local.get $a) (i32.const 16)))
      (local.set $b (i32.add (local.get $b) (i32.const 12)))
      (br_if $walk (i32.lt_s (local.tee $i (i32.add (local.get $i) (i32.const 1)))
                            (i32.load (i32.const 100)))))
    (local.get $i))
  ;; The count word at offset 4 is a hole BETWEEN fields in the same record.
  (func $fields (param $base i32) (result i32)
    (local $i i32) (local $p i32)
    (i32.store (i32.const 100) (i32.const 4))
    (loop $walk
      (if (i32.lt_s (local.get $i) (i32.load (i32.const 100)))
        (then
          (i32.store (local.tee $p (i32.add (local.get $base)
            (i32.shl (local.get $i) (i32.const 4)))) (i32.const 0))
          (i32.store offset=8 (local.get $p) (i32.const 0))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $walk))))
    (local.get $i))
  ;; A narrow write and a repeated invariant write each get an independent proof.
  (func $narrow (param $a i32) (param $b i32) (param $fixed i32) (result i32)
    (local $i i32) (local $discard i32)
    (i32.store (i32.const 100) (i32.const 4))
    (loop $walk
      (if (i32.lt_s (local.get $i) (i32.load (i32.const 100)))
        (then
          (i32.store (i32.add (local.get $a) (i32.shl (local.get $i) (i32.const 4))) (i32.const 0))
          (local.set $discard (i32.load offset=4
            (i32.add (local.get $a) (i32.shl (local.get $i) (i32.const 4)))))
          (i32.store16 (i32.add (local.get $b) (i32.mul (local.get $i) (i32.const 12))) (i32.const 65535))
          (i32.store (local.get $fixed) (i32.const 0))
          (local.set $i (i32.add (local.get $i) (i32.const 1))) (br $walk))))
    (local.get $i))
  (func $entry
    (local $errors i32)
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $scaled (i32.const 128) (i32.const 256) (i32.const 4)) (i32.const 4))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $scaled (i32.const 96) (i32.const 256) (i32.const 4)) (i32.const 4))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $scaled (i32.const 128) (i32.const 96) (i32.const 4)) (i32.const 4))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $scaled (i32.const 100) (i32.const 256) (i32.const 4)) (i32.const 1))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $scaled (i32.const 128) (i32.const 100) (i32.const 4)) (i32.const 1))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $scaled (i32.const 128) (i32.const 88) (i32.const 4)) (i32.const 2))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $scaled (i32.const 128) (i32.const 99) (i32.const 4)) (i32.const 1))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $scaled (i32.const -1) (i32.const -1) (i32.const 0)) (i32.const 0))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $striding (i32.const 128) (i32.const 256)) (i32.const 4))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $striding (i32.const 96) (i32.const 256)) (i32.const 4))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $striding (i32.const 128) (i32.const 96)) (i32.const 4))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $striding (i32.const 128) (i32.const 100)) (i32.const 1))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $striding (i32.const 128) (i32.const 88)) (i32.const 2))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $fields (i32.const 96)) (i32.const 4))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $fields (i32.const 100)) (i32.const 1))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $fields (i32.const 84)) (i32.const 2))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $narrow (i32.const 128) (i32.const 98) (i32.const 512)) (i32.const 4))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $narrow (i32.const 128) (i32.const 99) (i32.const 512)) (i32.const 255))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $narrow (i32.const 128) (i32.const 102) (i32.const 512)) (i32.const 1))))
    (local.set $errors (i32.add (local.get $errors) (i32.ne (call $narrow (i32.const 128) (i32.const 256) (i32.const 100)) (i32.const 1))))
    (drop (memory.grow (i32.const 1)))
    (local.set $errors (i32.add (local.get $errors) (i32.ne
      (call $scaled (i32.const 70000) (i32.const 80000) (i32.const 4)) (i32.const 4))))
    (call $point (local.get $errors) (i32.const 707)))
  (export "main" (func $entry)))
