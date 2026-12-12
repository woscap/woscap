#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>

/* Minimal Vulkan ABI declarations for headless instance/device enumeration. */
typedef struct VkInstance_T *Instance;
typedef struct VkPhysicalDevice_T *PhysicalDevice;
typedef void (*Proc)(void);
typedef Proc (*GetProc)(Instance, const char *);

typedef struct {
    uint32_t type;
    const void *next;
    const char *application;
    uint32_t application_version;
    const char *engine;
    uint32_t engine_version;
    uint32_t api_version;
} AppInfo;

typedef struct {
    uint32_t type;
    const void *next;
    uint32_t flags;
    const AppInfo *application;
    uint32_t layer_count;
    const char *const *layers;
    uint32_t extension_count;
    const char *const *extensions;
} InstanceInfo;

int main(void)
{
    void *library = dlopen("/usr/lib/libmali.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }

    int32_t (*negotiate)(uint32_t *) =
        dlsym(library, "vk_icdNegotiateLoaderICDInterfaceVersion");
    GetProc get_proc = dlsym(library, "vk_icdGetInstanceProcAddr");
    uint32_t interface = 5;
    if (!get_proc || !negotiate || negotiate(&interface) != 0) {
        fprintf(stderr, "Vulkan ICD initialization failed\n");
        return 1;
    }
    printf("ICD interface: %u\n", interface);

    uint32_t version = 1u << 22;
    int32_t (*enumerate_version)(uint32_t *) =
        (void *)get_proc(NULL, "vkEnumerateInstanceVersion");
    if (enumerate_version && enumerate_version(&version) != 0)
        return 1;
    printf("Vulkan instance API: %u.%u.%u\n",
           (version >> 22) & 127, (version >> 12) & 1023, version & 4095);

    int32_t (*create)(const InstanceInfo *, const void *, Instance *) =
        (void *)get_proc(NULL, "vkCreateInstance");
    const AppInfo app = {.type = 0, .application = "TV Stream probe", .api_version = version};
    const InstanceInfo info = {.type = 1, .application = &app};
    Instance instance = NULL;
    int32_t result = create ? create(&info, NULL, &instance) : -1;
    if (result != 0) {
        fprintf(stderr, "vkCreateInstance failed: %d\n", result);
        return 1;
    }

    int32_t (*enumerate)(Instance, uint32_t *, PhysicalDevice *) =
        (void *)get_proc(instance, "vkEnumeratePhysicalDevices");
    void (*destroy)(Instance, const void *) =
        (void *)get_proc(instance, "vkDestroyInstance");
    uint32_t count = 0;
    result = enumerate ? enumerate(instance, &count, NULL) : -1;
    printf("vkEnumeratePhysicalDevices: result=%d devices=%u\n", result, count);
    if (destroy)
        destroy(instance, NULL);
    return result != 0 || count == 0;
}
