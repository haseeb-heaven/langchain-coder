template <typename T>
T twice(T x) { return x + x; }

template <typename T>
struct Box {
  T item;
  T doubled(void) { return this->item + this->item; }
};

int template_b(void) {
  Box<int> b;
  b.item = 5;
  int d = b.doubled();
  return twice(d) + 1;
}
