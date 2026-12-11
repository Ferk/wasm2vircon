__attribute__((import_module("env"), import_name("vircon_gpu_set_drawing_point")))
extern void point(int, int);
void worker(int value, float scale, unsigned mask) {
  point(value, 885);
  value += 5;
  point(1, 886);
  point(value, 887);
  point(value, 888);
  float ratio = scale + 1.0f;
  point((int)ratio, 889);
  point((int)mask, 890);
}
