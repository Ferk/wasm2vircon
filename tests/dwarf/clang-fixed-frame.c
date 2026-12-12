__attribute__((import_module("env"), import_name("vircon_gpu_set_drawing_point")))
extern void point(int, int);

static __attribute__((noinline)) int worker(int value) {
  int sum = value + 5;
  return sum;
}

void debug_entry(void) {
  point(worker(37), 888);
}
