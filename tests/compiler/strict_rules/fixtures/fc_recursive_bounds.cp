static void f(int i, int n) {
    int a[4] = {0};
    a[i] = i;
    if (n > 0) f(i + 1, n - 1);
}
int main(int argc, char **argv) { (void)argv; f(argc, 3); return 0; }
