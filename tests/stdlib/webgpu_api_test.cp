/* WebGPU facade test for stdlib/webgpu.hp.
 *
 * The WebGPU C API header is an optional external dependency (emdawnwebgpu on
 * the browser target, Dawn/wgpu-native on native hosts). When it is not on the
 * include path this test reports a skip and exits 0, matching the guarded
 * approach used by tests/wasm-emscripten. When it is available, every facade
 * entry point is exercised on capability-safe paths: instance lifecycle and
 * no-op requests that fail without a GPU instead of aborting.
 */
#include <stdio.h>
#include <string.h>

#if defined(__has_include)
#if __has_include(<webgpu/webgpu.h>) || __has_include(<webgpu.h>)
#define CPLUS_TEST_HAS_WEBGPU 1
#endif
#elif defined(__EMSCRIPTEN__)
#define CPLUS_TEST_HAS_WEBGPU 1
#endif

#if defined(CPLUS_TEST_HAS_WEBGPU)
#include "stdlib/webgpu.hp"

static int failures = 0;
static int checks = 0;
static void check(int cond, const char *name) {
    checks++;
    if (!cond) {
        failures++;
        printf("FAIL %s\n", name);
    }
}

int main(void) {
    webgpu_instance instance = webgpu_instance();
    check(instance.valid() == 1, "instance-valid");
    WGPUInstance raw = instance.native();
    check(raw != (WGPUInstance)0, "instance-native");

    WGPUStringView label = webgpu_string("cplus-webgpu");
    check(webgpu_string_equals(label, "cplus-webgpu") == 1, "string-equals");
    check(webgpu_string_equals(label, "other") == 0, "string-not-equals");
    WGPUStringView empty = webgpu_string_length("ab", 1);
    check(webgpu_string_equals(empty, "a") == 1, "string-length-equals");
    check(webgpu_string_equals(empty, "ab") == 0, "string-length-not-equals");
    WGPUStringView null_view = webgpu_string((const char *)0);
    check(null_view.length == WGPU_STRLEN, "string-null-view");
    check(webgpu_string_equals(null_view, (const char *)0) == 1,
          "string-null-equals");
    check(webgpu_string_equals(label, (const char *)0) == 0,
          "string-null-arg");

    check(strcmp(webgpu_backend_name(WGPUBackendType_WebGPU), "webgpu") == 0,
          "backend-webgpu");
    check(strcmp(webgpu_backend_name(WGPUBackendType_D3D11), "d3d11") == 0,
          "backend-d3d11");
    check(strcmp(webgpu_backend_name(WGPUBackendType_D3D12), "d3d12") == 0,
          "backend-d3d12");
    check(strcmp(webgpu_backend_name(WGPUBackendType_Metal), "metal") == 0,
          "backend-metal");
    check(strcmp(webgpu_backend_name(WGPUBackendType_Vulkan), "vulkan") == 0,
          "backend-vulkan");
    check(strcmp(webgpu_backend_name(WGPUBackendType_OpenGL), "opengl") == 0,
          "backend-opengl");
    check(strcmp(webgpu_backend_name(WGPUBackendType_OpenGLES), "opengles") == 0,
          "backend-opengles");
    check(strcmp(webgpu_backend_name(WGPUBackendType_Null), "undefined") == 0,
          "backend-default");

    instance.process_events();
    WGPUFuture pending = webgpu_request_adapter(
        raw, (const WGPURequestAdapterOptions *)0,
        (WGPURequestAdapterCallback)0, (void *)0);
    check(pending.id == 0, "request-adapter-null-callback");
    WGPUFuture pending_device = webgpu_request_device(
        (WGPUAdapter)0, (const WGPUDeviceDescriptor *)0,
        (WGPURequestDeviceCallback)0, (void *)0);
    check(pending_device.id == 0, "request-device-null-adapter");

    WGPUFuture no_future;
    no_future.id = 0;
    int waited = instance.wait(no_future, 0);
    check(waited == 0 || waited == 1, "wait-settled-future");
    instance.drop();
    check(instance.valid() == 0, "instance-dropped");
    instance.process_events();
    check(instance.wait(no_future, 0) == 0, "wait-invalid-instance");
    instance.drop();
    check(instance.valid() == 0, "instance-drop-idempotent");

    printf("WEBGPU_API checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
#else
int main(void) {
    printf("WEBGPU_API skipped: webgpu/webgpu.h is not on the include path\n");
    return 0;
}
#endif
