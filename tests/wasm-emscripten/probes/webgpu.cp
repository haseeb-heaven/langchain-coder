/* webgpu.hp: WebGPU instance lifecycle through the emdawnwebgpu port. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/webgpu.hp"

int main(void) {
    webgpu_instance instance = webgpu_instance();
    WGPUStringView label = webgpu_string("cplus-webgpu");
    WGPUStringView empty = webgpu_string_length("ab", 1);
    printf("webgpu valid=%d label=%d empty=%d backend=%s\n",
           instance.valid(), webgpu_string_equals(label, "cplus-webgpu"),
           webgpu_string_equals(empty, "a"),
           webgpu_backend_name(WGPUBackendType_WebGPU));
    instance.process_events();
    instance.drop();
    printf("webgpu after_drop=%d\n", instance.valid());
    return 0;
}
