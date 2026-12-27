static int value = 4;
void gs_qput(int *p) { (void)p; }
int main(void) { gs_qput(&value); return 0; }
