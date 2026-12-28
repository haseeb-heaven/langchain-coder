#include <stdio.h>

template <typename T, typename F>
T call_with(F f, T x) { return f(x); }

static double scale(double v) { return v * 3.0; }

template <typename F>
struct Holder {
  F fn;
  double apply(double x) { return this->fn(x); }
};

int main(void) {
  double r = call_with<double, double (*)(double)>(scale, 1.5);
  Holder<double (*)(double)> h;
  h.fn = scale;
  printf("fnptr_arg %.2f %.2f\n", r, h.apply(2.0));
  return 0;
}
