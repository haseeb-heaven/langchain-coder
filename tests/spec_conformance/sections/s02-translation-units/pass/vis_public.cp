/* spec: VIS-1, VIS-2, VIS-4 */
private int vis_private_same_file(int x) { return x + 1; }
internal int vis_internal_same_file(int x) { return x + 2; }

int main(void) {
  return (vis_private_same_file(1) == 2 && vis_internal_same_file(1) == 3) ? 0 : 1;
}
