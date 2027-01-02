typedef int Row[3];

/* issue #1083: a pointer to a typedef'd row type (`Row *r` / `RowPtr r`)
 * bounds its inner subscript `r[i][j]` at run time. */
int main(int argc, char **argv) {
    (void)argv;
    Row m[2] = {{1, 2, 3}, {4, 5, 6}};
    Row *r = m;
    int j = argc + 30;
    r[1][j] = 1;
    return 0;
}
