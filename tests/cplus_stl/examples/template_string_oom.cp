#define CPLUS_STL_STRING_RESERVE 16u
#include <cplus/stl.h>

int main(void) {
    cplus_stl_string_state *value = cplus_stl_string_create(
        cplus_stl_policy_arena, "this text cannot fit in the reserved string region");
    if (value != (cplus_stl_string_state*)0) {
        cplus_stl_string_release(value);
        return 1;
    }
    printf("TEMPLATE_STRING_OOM refused=1\n");
    return 0;
}
