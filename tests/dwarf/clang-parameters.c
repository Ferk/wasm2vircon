__attribute__((import_module("env"), import_name("vircon_gpu_set_drawing_point")))
extern void point(int, int);

void worker(int value, float scale, unsigned mask) {
  int sum = value + 5;
  point(sum, 888);
  float ratio = scale + 1.0f;
  point((int)ratio, 889);
  point((int)mask, 890);
}
