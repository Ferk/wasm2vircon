__attribute__((import_module("env"), import_name("vircon_gpu_set_drawing_point")))
extern void point(int, int);

void worker(int value, float scale, unsigned mask) {
  point(value, 885);
  {
    int value = (int)(mask & 15u) + 42;
    point(value, 886);
    {
      int value = (int)scale + 100;
      point(value, 887);
      point(value, 888);
    }
    point(value, 889);
  }
  point(value, 890);
}
