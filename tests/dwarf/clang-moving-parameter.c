__attribute__((import_module("env"), import_name("vircon_gpu_set_drawing_point")))
extern void point(int, int);
void worker(int value, float scale, unsigned mask) {
  point(value, 885);
  int original = value;
  value += 5;
  point(1, 886);
  point(value, 887);
  point(original, 888);
  point(value, 889);
  point((int)scale, 890);
  point((int)mask, 891);
}
