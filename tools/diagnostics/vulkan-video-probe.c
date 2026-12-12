// List the B5 GPU's Vulkan device, extensions and queue families, to check
// for hardware video encode (VK_KHR_video_encode_* and a queue family with
// VK_QUEUE_VIDEO_ENCODE_BIT_KHR). It loads the stock 32-bit Mali ICD
// directly, like vulkan-icd-probe.c, and declares only the Vulkan types it
// needs because the webOS SDK has no Vulkan headers.
//
// Build: arm-webos-linux-gnueabi-gcc -O2 vulkan-video-probe.c -ldl -o vulkan-video-probe

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t VkFlags;
typedef int32_t VkResult;
typedef void *VkInstance;
typedef void *VkPhysicalDevice;
typedef void (*PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (*GetProc)(VkInstance, const char *);
typedef VkResult (*NegotiateVersion)(uint32_t *);

typedef struct {
    int32_t sType; // VK_STRUCTURE_TYPE_APPLICATION_INFO = 0
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
} VkApplicationInfo;

typedef struct {
    int32_t sType; // VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1
    const void *pNext;
    VkFlags flags;
    const VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct {
    char extensionName[256];
    uint32_t specVersion;
} VkExtensionProperties;

typedef struct {
    VkFlags queueFlags;
    uint32_t queueCount;
    uint32_t timestampValidBits;
    uint32_t minImageTransferGranularity[3];
} VkQueueFamilyProperties;

// Leading members of VkPhysicalDeviceProperties; the probe passes a buffer
// large enough for the whole structure.
typedef struct {
    uint32_t apiVersion, driverVersion, vendorID, deviceID;
    int32_t deviceType;
    char deviceName[256];
} DevicePropertiesHead;

#define VERSION(v) ((v) >> 22), (((v) >> 12) & 0x3ff), ((v) & 0xfff)

static void print_flags(VkFlags flags)
{
    static const struct { VkFlags bit; const char *name; } names[] = {
        {0x1, "GRAPHICS"}, {0x2, "COMPUTE"}, {0x4, "TRANSFER"}, {0x8, "SPARSE"},
        {0x10, "PROTECTED"}, {0x20, "VIDEO_DECODE"}, {0x40, "VIDEO_ENCODE"}, {0x100, "OPTICAL_FLOW"},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (flags & names[i].bit)
            printf(" %s", names[i].name);
    printf(" (0x%x)", flags);
}

int main(void)
{
    void *icd = dlopen("/usr/lib/libmali.so", RTLD_NOW | RTLD_LOCAL);
    if (!icd) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    NegotiateVersion negotiate = (NegotiateVersion)dlsym(icd, "vk_icdNegotiateLoaderICDInterfaceVersion");
    GetProc get_proc = (GetProc)dlsym(icd, "vk_icdGetInstanceProcAddr");
    uint32_t interface = 5;
    if (!get_proc || (negotiate && negotiate(&interface) != 0)) {
        fprintf(stderr, "Vulkan ICD initialisation failed\n");
        return 1;
    }
    typedef VkResult (*EnumInstanceExt)(const char *, uint32_t *, VkExtensionProperties *);
    EnumInstanceExt enum_instance_ext = (EnumInstanceExt)get_proc(NULL, "vkEnumerateInstanceExtensionProperties");
    uint32_t count = 0;
    if (enum_instance_ext && enum_instance_ext(NULL, &count, NULL) == 0) {
        VkExtensionProperties *ext = calloc(count, sizeof(*ext));
        enum_instance_ext(NULL, &count, ext);
        printf("Instance extensions (%u):", count);
        for (uint32_t i = 0; i < count; ++i)
            printf(" %s", ext[i].extensionName);
        printf("\n");
        free(ext);
    }

    const VkApplicationInfo app = {0, NULL, "vulkan-video-probe", 1, NULL, 0, (1u << 22) | (3u << 12)};
    const VkInstanceCreateInfo create = {1, NULL, 0, &app, 0, NULL, 0, NULL};
    typedef VkResult (*CreateInstance)(const VkInstanceCreateInfo *, const void *, VkInstance *);
    VkInstance instance = NULL;
    VkResult result = ((CreateInstance)get_proc(NULL, "vkCreateInstance"))(&create, NULL, &instance);
    if (result != 0) {
        fprintf(stderr, "vkCreateInstance failed: %d\n", result);
        return 1;
    }
    typedef VkResult (*EnumDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
    typedef void (*GetProps)(VkPhysicalDevice, void *);
    typedef void (*GetQueues)(VkPhysicalDevice, uint32_t *, VkQueueFamilyProperties *);
    typedef VkResult (*EnumDeviceExt)(VkPhysicalDevice, const char *, uint32_t *, VkExtensionProperties *);
    EnumDevices enum_devices = (EnumDevices)get_proc(instance, "vkEnumeratePhysicalDevices");
    GetProps get_props = (GetProps)get_proc(instance, "vkGetPhysicalDeviceProperties");
    GetQueues get_queues = (GetQueues)get_proc(instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    EnumDeviceExt enum_device_ext = (EnumDeviceExt)get_proc(instance, "vkEnumerateDeviceExtensionProperties");
    count = 0;
    enum_devices(instance, &count, NULL);
    VkPhysicalDevice devices[8];
    if (count > 8)
        count = 8;
    enum_devices(instance, &count, devices);
    printf("Physical devices: %u\n", count);
    for (uint32_t d = 0; d < count; ++d) {
        static unsigned char props[4096];
        memset(props, 0, sizeof(props));
        get_props(devices[d], props);
        const DevicePropertiesHead *head = (const DevicePropertiesHead *)props;
        printf("\nDevice %u: %s, type %d, vendor 0x%x, device 0x%x, API %u.%u.%u, driver 0x%x\n", d,
               head->deviceName, head->deviceType, head->vendorID, head->deviceID, VERSION(head->apiVersion),
               head->driverVersion);
        uint32_t families = 0;
        get_queues(devices[d], &families, NULL);
        VkQueueFamilyProperties queue[16];
        if (families > 16)
            families = 16;
        get_queues(devices[d], &families, queue);
        for (uint32_t q = 0; q < families; ++q) {
            printf("  Queue family %u: %u queues,", q, queue[q].queueCount);
            print_flags(queue[q].queueFlags);
            printf("\n");
        }
        uint32_t extensions = 0;
        enum_device_ext(devices[d], NULL, &extensions, NULL);
        VkExtensionProperties *ext = calloc(extensions, sizeof(*ext));
        enum_device_ext(devices[d], NULL, &extensions, ext);
        unsigned int video = 0;
        printf("  Device extensions (%u):\n", extensions);
        for (uint32_t i = 0; i < extensions; ++i) {
            const int is_video = strstr(ext[i].extensionName, "video") || strstr(ext[i].extensionName, "VIDEO");
            video += is_video ? 1 : 0;
            printf("    %s%s\n", ext[i].extensionName, is_video ? "   <-- video" : "");
        }
        printf("  Video-related device extensions: %u\n", video);
        free(ext);
    }
    return 0;
}
