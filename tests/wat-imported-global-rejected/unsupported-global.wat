(module
  (import "env" "state" (global $state (mut i32)))
  (memory 1)
  (func $entry (result i32)
    global.get $state)
  (export "entry" (func $entry)))
