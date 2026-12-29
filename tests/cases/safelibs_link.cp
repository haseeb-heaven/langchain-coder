#include <stdio.h>
#include "stdlib/safe/safe_alloc.h"

int main(void) {
    int *nums = (int *)calloc_s(3, sizeof(int));
    if (nums == NULL) return 1;
    nums[0] = 7;
    nums[1] = 8;
    nums[2] = 9;
    printf("%d %d %d\n", nums[0], nums[1], nums[2]);
    free_s(nums);
    return 0;
}
