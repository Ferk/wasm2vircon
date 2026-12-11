extern void worker(int value, float scale, unsigned mask);

void debug_entry(void) {
  worker(37, 1.5f, 0x80000000u);
}
