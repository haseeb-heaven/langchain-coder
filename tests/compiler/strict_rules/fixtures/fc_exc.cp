int main(void) {
    try { throw "x"; } catch (int e) { return e; }
    return 0;
}
