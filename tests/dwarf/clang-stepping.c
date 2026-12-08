static volatile int result;

__attribute__((noinline)) static int increment(int value) {
  return value + 1;
}

int debug_entry(void) {
  result = 21;
  result = increment(result);
  return result;
}
