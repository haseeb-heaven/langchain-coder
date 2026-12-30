/* A default template argument is not instantiated by the monomorphiser; the
 * diagnostic names the unsupported form instead of a parser error. */
template <typename T = int>
struct Box {
    T value;
};

int main(void) {
    Box<> box;
    box.value = 1;
    return 0;
}
