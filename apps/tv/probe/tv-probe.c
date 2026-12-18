/* Read-only helper for woscap-probe. It never submits GPU work, never
 * creates a Vulkan device, and never sets a V4L2 format or requests buffers.
 *
 *   tv-probe elf FILE...         ELF class, machine, float ABI and interpreter
 *   tv-probe vulkan LIBRARY      Vulkan driver properties, features and limits
 *   tv-probe v4l2                codec nodes: capabilities, formats, controls
 *   tv-probe omx LIBRARY         OpenMAX component names and roles
 *
 * Each command stops itself after a time limit (SIGALRM), so a hanging
 * driver cannot stall the report. Build: tools/dev/tv-capture.sh. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifndef EM_AARCH64 /* the webOS SDK's headers predate it */
#define EM_AARCH64 183
#endif

/* ---------------------------------------------------------------- elf */

static void elf_file(const char *path)
{
    unsigned char h[64] = {0};
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("%s: missing\n", path);
        return;
    }
    const size_t n = fread(h, 1, sizeof(h), f);
    if (n < 52 || memcmp(h, ELFMAG, SELFMAG)) {
        printf("%s: not ELF\n", path);
        fclose(f);
        return;
    }
    const int is64 = h[EI_CLASS] == ELFCLASS64;
    if (h[EI_DATA] != ELFDATA2LSB) {
        printf("%s: big-endian ELF\n", path);
        fclose(f);
        return;
    }
    uint16_t machine;
    uint32_t flags;
    uint64_t phoff;
    uint16_t phentsize, phnum;
    memcpy(&machine, h + 18, 2);
    if (is64) {
        memcpy(&phoff, h + 32, 8);
        memcpy(&flags, h + 48, 4);
        memcpy(&phentsize, h + 54, 2);
        memcpy(&phnum, h + 56, 2);
    } else {
        uint32_t off32;
        memcpy(&off32, h + 28, 4);
        phoff = off32;
        memcpy(&flags, h + 36, 4);
        memcpy(&phentsize, h + 42, 2);
        memcpy(&phnum, h + 44, 2);
    }
    const char *abi = "";
    if (machine == EM_ARM)
        abi = flags & 0x400 ? " float=hard" : flags & 0x200 ? " float=soft" : " float=unmarked";
    printf("%s: %s %s eabi=%u%s", path, is64 ? "ELF64" : "ELF32",
           machine == EM_ARM ? "arm" : machine == EM_AARCH64 ? "aarch64" : "other-machine",
           machine == EM_ARM ? flags >> 24 : 0, abi);
    /* The interpreter names the dynamic loader the binary needs. */
    for (uint16_t i = 0; i < phnum && i < 64; ++i) {
        unsigned char p[56];
        if (fseek(f, (long)(phoff + (uint64_t)i * phentsize), SEEK_SET) || fread(p, 1, is64 ? 56 : 32, f) != (is64 ? 56u : 32u))
            break;
        uint32_t type;
        memcpy(&type, p, 4);
        if (type != PT_INTERP)
            continue;
        uint64_t off, size;
        if (is64) {
            memcpy(&off, p + 8, 8);
            memcpy(&size, p + 32, 8);
        } else {
            uint32_t o, s;
            memcpy(&o, p + 4, 4);
            memcpy(&s, p + 16, 4);
            off = o;
            size = s;
        }
        char interp[128] = {0};
        if (size < sizeof(interp) && !fseek(f, (long)off, SEEK_SET) && fread(interp, 1, size, f) == size)
            printf(" interpreter=%s", interp);
        break;
    }
    printf("\n");
    fclose(f);
}

/* ------------------------------------------------------------- vulkan */

static PFN_vkGetInstanceProcAddr get_proc;

static const char *version_text(uint32_t v, char *b)
{
    sprintf(b, "%u.%u.%u", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
    return b;
}

static int has_extension(const VkExtensionProperties *list, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; ++i)
        if (!strcmp(list[i].extensionName, name))
            return 1;
    return 0;
}

static void subgroup_ops(VkSubgroupFeatureFlags ops)
{
    static const struct { VkSubgroupFeatureFlags bit; const char *name; } names[] = {
        {VK_SUBGROUP_FEATURE_BASIC_BIT, "basic"}, {VK_SUBGROUP_FEATURE_VOTE_BIT, "vote"},
        {VK_SUBGROUP_FEATURE_ARITHMETIC_BIT, "arithmetic"}, {VK_SUBGROUP_FEATURE_BALLOT_BIT, "ballot"},
        {VK_SUBGROUP_FEATURE_SHUFFLE_BIT, "shuffle"}, {VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT, "shuffle_relative"},
        {VK_SUBGROUP_FEATURE_CLUSTERED_BIT, "clustered"}, {VK_SUBGROUP_FEATURE_QUAD_BIT, "quad"}};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (ops & names[i].bit)
            printf(" %s", names[i].name);
}

static void device_report(VkInstance instance, VkPhysicalDevice gpu, uint32_t instance_version, int index)
{
#define LOAD(name) PFN_vk##name name = (PFN_vk##name)get_proc(instance, "vk" #name)
    LOAD(GetPhysicalDeviceProperties);
    LOAD(GetPhysicalDeviceFeatures);
    LOAD(GetPhysicalDeviceQueueFamilyProperties);
    LOAD(GetPhysicalDeviceMemoryProperties);
    LOAD(EnumerateDeviceExtensionProperties);
    LOAD(GetPhysicalDeviceProperties2);
    LOAD(GetPhysicalDeviceFeatures2);
    LOAD(GetPhysicalDeviceFormatProperties2);
#undef LOAD
    char v[32];
    VkPhysicalDeviceProperties p;
    GetPhysicalDeviceProperties(gpu, &p);
    const uint32_t api = p.apiVersion < instance_version ? p.apiVersion : instance_version;
    printf("device %d: %s\n", index, p.deviceName);
    printf("  vendor_id: 0x%04x\n  device_id: 0x%08x\n  type: %u\n", p.vendorID, p.deviceID, p.deviceType);
    printf("  api_version: %s\n  driver_version: 0x%08x\n", version_text(p.apiVersion, v), p.driverVersion);

    static VkExtensionProperties ext[1024];
    uint32_t ext_count = 1024;
    if (EnumerateDeviceExtensionProperties(gpu, NULL, &ext_count, ext) < 0)
        ext_count = 0;
    printf("  extensions (%u):", ext_count);
    for (uint32_t i = 0; i < ext_count; ++i)
        printf(" %s", ext[i].extensionName);
    printf("\n");

    VkPhysicalDeviceFeatures f;
    GetPhysicalDeviceFeatures(gpu, &f);
    printf("  features: shaderInt16=%u shaderInt64=%u shaderFloat64=%u shaderStorageImageExtendedFormats=%u\n",
           f.shaderInt16, f.shaderInt64, f.shaderFloat64, f.shaderStorageImageExtendedFormats);

    const VkPhysicalDeviceLimits *l = &p.limits;
    printf("  limits: maxComputeSharedMemorySize=%u maxComputeWorkGroupInvocations=%u "
           "maxComputeWorkGroupSize=%ux%ux%u maxComputeWorkGroupCount=%ux%ux%u\n",
           l->maxComputeSharedMemorySize, l->maxComputeWorkGroupInvocations, l->maxComputeWorkGroupSize[0],
           l->maxComputeWorkGroupSize[1], l->maxComputeWorkGroupSize[2], l->maxComputeWorkGroupCount[0],
           l->maxComputeWorkGroupCount[1], l->maxComputeWorkGroupCount[2]);
    printf("  limits: maxImageDimension2D=%u maxStorageBufferRange=%u timestampPeriod=%g "
           "minStorageBufferOffsetAlignment=%llu nonCoherentAtomSize=%llu\n",
           l->maxImageDimension2D, l->maxStorageBufferRange, l->timestampPeriod,
           (unsigned long long)l->minStorageBufferOffsetAlignment, (unsigned long long)l->nonCoherentAtomSize);

    uint32_t family_count = 16;
    VkQueueFamilyProperties families[16];
    GetPhysicalDeviceQueueFamilyProperties(gpu, &family_count, families);
    for (uint32_t i = 0; i < family_count && i < 16; ++i)
        printf("  queue_family %u: flags=0x%x count=%u timestampValidBits=%u\n", i, families[i].queueFlags,
               families[i].queueCount, families[i].timestampValidBits);

    VkPhysicalDeviceMemoryProperties m;
    GetPhysicalDeviceMemoryProperties(gpu, &m);
    for (uint32_t i = 0; i < m.memoryHeapCount; ++i)
        printf("  memory_heap %u: %llu MiB flags=0x%x\n", i, (unsigned long long)(m.memoryHeaps[i].size >> 20),
               m.memoryHeaps[i].flags);
    for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
        printf("  memory_type %u: heap=%u flags=0x%x\n", i, m.memoryTypes[i].heapIndex,
               m.memoryTypes[i].propertyFlags);

    /* Everything below needs Vulkan 1.1 queries. Chain each structure only
     * when the driver's version or an extension promises it. */
    if (api < VK_API_VERSION_1_1 || !GetPhysicalDeviceProperties2 || !GetPhysicalDeviceFeatures2) {
        printf("  vulkan_1_1: no; subgroup properties unavailable\n");
        printf("  gpu_h264: unsupported: Vulkan 1.1 is required\n");
        printf("  gpu_wavelet: unsupported: Vulkan 1.1 is required\n");
        return;
    }
    VkPhysicalDeviceSubgroupProperties subgroup = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceSubgroupSizeControlProperties size_control = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES};
    VkPhysicalDeviceDriverProperties driver = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceShaderIntegerDotProductProperties dot = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_PROPERTIES};
    void **tail = &subgroup.pNext;
    const int has_size_control = api >= VK_API_VERSION_1_3 || has_extension(ext, ext_count, "VK_EXT_subgroup_size_control");
    const int has_driver = api >= VK_API_VERSION_1_2 || has_extension(ext, ext_count, "VK_KHR_driver_properties");
    const int has_dot = api >= VK_API_VERSION_1_3 || has_extension(ext, ext_count, "VK_KHR_shader_integer_dot_product");
    if (has_size_control) {
        *tail = &size_control;
        tail = &size_control.pNext;
    }
    if (has_driver) {
        *tail = &driver;
        tail = &driver.pNext;
    }
    if (has_dot) {
        *tail = &dot;
        tail = &dot.pNext;
    }
    VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &subgroup};
    GetPhysicalDeviceProperties2(gpu, &properties);
    if (has_driver)
        printf("  driver: %s; %s; conformance %u.%u.%u.%u\n", driver.driverName, driver.driverInfo,
               driver.conformanceVersion.major, driver.conformanceVersion.minor,
               driver.conformanceVersion.subminor, driver.conformanceVersion.patch);
    printf("  subgroup_size: %u\n  subgroup_stages: 0x%x\n  subgroup_operations:", subgroup.subgroupSize,
           subgroup.supportedStages);
    subgroup_ops(subgroup.supportedOperations);
    printf("\n");
    if (has_size_control)
        printf("  subgroup_size_control: min=%u max=%u required_stages=0x%x\n", size_control.minSubgroupSize,
               size_control.maxSubgroupSize, size_control.requiredSubgroupSizeStages);
    if (has_dot)
        printf("  dot_product_4x8_accelerated: unsigned=%u signed=%u\n",
               dot.integerDotProduct4x8BitPackedUnsignedAccelerated, dot.integerDotProduct4x8BitPackedSignedAccelerated);

    VkPhysicalDevice16BitStorageFeatures storage16 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES};
    VkPhysicalDeviceShaderFloat16Int8Features float16 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
    VkPhysicalDevice8BitStorageFeatures storage8 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES};
    /* Asked of every driver: one that does not know it leaves it at 0. */
    VkPhysicalDeviceDynamicRenderingFeatures rendering = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    const int has_float16 = api >= VK_API_VERSION_1_2 || has_extension(ext, ext_count, "VK_KHR_shader_float16_int8");
    const int has_storage8 = api >= VK_API_VERSION_1_2 || has_extension(ext, ext_count, "VK_KHR_8bit_storage");
    tail = &storage16.pNext;
    *tail = &rendering;
    tail = &rendering.pNext;
    if (has_float16) {
        *tail = &float16;
        tail = &float16.pNext;
    }
    if (has_storage8) {
        *tail = &storage8;
        tail = &storage8.pNext;
    }
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &storage16};
    GetPhysicalDeviceFeatures2(gpu, &features);
    printf("  features: storageBuffer16BitAccess=%u shaderFloat16=%u shaderInt8=%u storageBuffer8BitAccess=%u\n",
           storage16.storageBuffer16BitAccess, float16.shaderFloat16, float16.shaderInt8,
           storage8.storageBuffer8BitAccess);

    static const struct { VkFormat format; const char *name; } formats[] = {
        {VK_FORMAT_R8_UNORM, "R8"}, {VK_FORMAT_R8G8_UNORM, "R8G8"}, {VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8"},
        {VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, "NV12"}};
    const int has_modifiers = has_extension(ext, ext_count, "VK_EXT_image_drm_format_modifier");
    for (size_t i = 0; GetPhysicalDeviceFormatProperties2 && i < sizeof(formats) / sizeof(formats[0]); ++i) {
        VkDrmFormatModifierPropertiesEXT modifiers[64];
        VkDrmFormatModifierPropertiesListEXT list = {.sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT,
            .drmFormatModifierCount = 64, .pDrmFormatModifierProperties = modifiers};
        VkFormatProperties2 fp = {.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = has_modifiers ? &list : NULL};
        GetPhysicalDeviceFormatProperties2(gpu, formats[i].format, &fp);
        printf("  format %s: linear=0x%x optimal=0x%x", formats[i].name, fp.formatProperties.linearTilingFeatures,
               fp.formatProperties.optimalTilingFeatures);
        if (has_modifiers) {
            int afbc = 0;
            for (uint32_t k = 0; k < list.drmFormatModifierCount && k < 64; ++k)
                afbc += modifiers[k].drmFormatModifier >> 56 == 8 && ((modifiers[k].drmFormatModifier >> 52) & 15) == 0;
            printf(" modifiers=%u afbc=%d", list.drmFormatModifierCount, afbc);
        }
        printf("\n");
    }

    /* What the current GPU H.264 sender needs (docs/research/gpu.md,
     * portability). The shaders treat 16 invocations as one subgroup. */
    const VkSubgroupFeatureFlags needed = VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
                                          VK_SUBGROUP_FEATURE_CLUSTERED_BIT;
    /* The device that vk-common.h opens for both GPU encoders. */
    const char *both = !rendering.dynamicRendering ? "no dynamic rendering (Vulkan 1.3)"
        : !float16.shaderFloat16 ? "no shaderFloat16"
        : !f.shaderInt16 ? "no shaderInt16"
        : !f.shaderStorageImageExtendedFormats ? "no extended storage image formats"
        : NULL;
    const char *missing = both ? both
        : !family_count || !(families[0].queueFlags & VK_QUEUE_COMPUTE_BIT) ? "no compute queue in family 0"
        : !(subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) ? "no subgroup operations in compute"
        : (subgroup.supportedOperations & needed) != needed ? "missing subgroup arithmetic, shuffle or clustered operations"
        : subgroup.subgroupSize < 16 ? "subgroup size below 16 (needs the small-subgroup shaders, not built yet)"
        : NULL;
    printf("  shader_set: %s\n", subgroup.subgroupSize >= 16 ? "vk-sg16" : subgroup.subgroupSize >= 8 ? "vk-sg8"
                                 : subgroup.subgroupSize >= 4 ? "vk-sg4" : "none");
    printf("  gpu_h264: %s%s\n", missing ? "unsupported: " : "requirements met (speed and exactness not tested)",
           missing ? missing : "");
    /* The Wavelet shaders work with any subgroup size. */
    printf("  gpu_wavelet: %s%s\n", both ? "unsupported: " : "requirements met (speed and exactness not tested)",
           both ? both : "");
}

static int vulkan(const char *path)
{
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        printf("library: %s\n", dlerror());
        return 1;
    }
    printf("library: %s\n", path);
    VkResult (*negotiate)(uint32_t *) = (VkResult (*)(uint32_t *))dlsym(library, "vk_icdNegotiateLoaderICDInterfaceVersion");
    get_proc = (PFN_vkGetInstanceProcAddr)dlsym(library, "vk_icdGetInstanceProcAddr");
    if (!get_proc)
        get_proc = (PFN_vkGetInstanceProcAddr)dlsym(library, "vkGetInstanceProcAddr");
    printf("vk_icdNegotiateLoaderICDInterfaceVersion: %s\n", negotiate ? "yes" : "no");
    printf("vk_icdGetInstanceProcAddr: %s\n", dlsym(library, "vk_icdGetInstanceProcAddr") ? "yes" : "no");
    if (!get_proc) {
        printf("vulkan: no entry point in this library\n");
        return 1;
    }
    if (negotiate) {
        uint32_t interface = 5;
        const VkResult r = negotiate(&interface);
        printf("icd_interface_version: %u (result %d)\n", interface, r);
    }
    uint32_t instance_version = VK_API_VERSION_1_0;
    PFN_vkEnumerateInstanceVersion enumerate_version =
        (PFN_vkEnumerateInstanceVersion)get_proc(NULL, "vkEnumerateInstanceVersion");
    if (enumerate_version && enumerate_version(&instance_version) != VK_SUCCESS)
        instance_version = VK_API_VERSION_1_0;
    char v[32];
    printf("instance_version: %s\n", version_text(instance_version, v));
    const uint32_t request = instance_version < VK_API_VERSION_1_3 ? instance_version : VK_API_VERSION_1_3;
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "tv-probe",
        .apiVersion = request};
    const VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance");
    VkInstance instance;
    const VkResult created = create ? create(&info, NULL, &instance) : VK_ERROR_INITIALIZATION_FAILED;
    if (created != VK_SUCCESS) {
        printf("vkCreateInstance: failed (%d)\n", created);
        return 1;
    }
    PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)get_proc(instance, "vkEnumeratePhysicalDevices");
    VkPhysicalDevice gpus[4];
    uint32_t count = 4;
    const VkResult listed = enumerate ? enumerate(instance, &count, gpus) : VK_ERROR_INITIALIZATION_FAILED;
    if (listed != VK_SUCCESS && listed != VK_INCOMPLETE) {
        printf("vkEnumeratePhysicalDevices: failed (%d)\n", listed);
        count = 0;
    }
    printf("devices: %u\n", count);
    for (uint32_t i = 0; i < count && i < 4; ++i)
        device_report(instance, gpus[i], request, (int)i);
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)get_proc(instance, "vkDestroyInstance");
    if (destroy)
        destroy(instance, NULL);
    return 0;
}

/* --------------------------------------------------------------- v4l2 */

static const char *fourcc(unsigned v, char *b)
{
    for (int i = 0; i < 4; ++i) {
        const char c = (char)((v >> (8 * i)) & 0xff);
        b[i] = c >= 32 && c < 127 ? c : '.';
    }
    b[4] = 0;
    return b;
}

static void v4l2_sizes(int fd, unsigned pf)
{
    struct v4l2_frmsizeenum fs = {.pixel_format = pf};
    for (fs.index = 0; fs.index < 32 && !ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs); ++fs.index) {
        if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
            printf("      size %ux%u\n", fs.discrete.width, fs.discrete.height);
            continue;
        }
        printf("      size %s %ux%u..%ux%u step %u/%u\n", fs.type == V4L2_FRMSIZE_TYPE_CONTINUOUS ? "continuous" : "stepwise",
               fs.stepwise.min_width, fs.stepwise.min_height, fs.stepwise.max_width, fs.stepwise.max_height,
               fs.stepwise.step_width, fs.stepwise.step_height);
        break;
    }
}

static void v4l2_formats(int fd, unsigned type, const char *name)
{
    char b[5];
    struct v4l2_fmtdesc d = {.type = type};
    for (d.index = 0; d.index < 32 && !ioctl(fd, VIDIOC_ENUM_FMT, &d); ++d.index) {
        printf("    %s format %s '%s' flags=0x%x\n", name, fourcc(d.pixelformat, b), d.description, d.flags);
        v4l2_sizes(fd, d.pixelformat);
    }
}

static void v4l2_controls(int fd)
{
    struct v4l2_queryctrl q = {.id = V4L2_CTRL_FLAG_NEXT_CTRL};
    for (int n = 0; n < 256 && !ioctl(fd, VIDIOC_QUERYCTRL, &q); ++n) {
        if (!(q.flags & V4L2_CTRL_FLAG_DISABLED) && q.type != V4L2_CTRL_TYPE_CTRL_CLASS) {
            printf("    control 0x%08x '%s' type=%u min=%d max=%d default=%d\n", q.id, q.name, q.type,
                   q.minimum, q.maximum, q.default_value);
            if (q.type == V4L2_CTRL_TYPE_MENU) {
                struct v4l2_querymenu m = {.id = q.id};
                for (m.index = (unsigned)q.minimum; (int)m.index <= q.maximum && m.index < 64; ++m.index)
                    if (!ioctl(fd, VIDIOC_QUERYMENU, &m))
                        printf("      menu %u '%s'\n", m.index, m.name);
            }
        }
        q.id |= V4L2_CTRL_FLAG_NEXT_CTRL;
    }
}

/* Only nodes whose name looks like a codec are opened: capture nodes are
 * never touched, and neither is any node another process holds open. */
static int codec_name(const char *name)
{
    static const char *words[] = {"enc", "vea", "codec", "vpu", "m2m", "h264", "hevc", "jpeg"};
    char lower[64];
    size_t i = 0;
    for (; name[i] && i < sizeof(lower) - 1; ++i)
        lower[i] = (char)(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]);
    lower[i] = 0;
    if (strstr(lower, "cap") || strstr(lower, "vt"))
        return 0;
    for (size_t w = 0; w < sizeof(words) / sizeof(words[0]); ++w)
        if (strstr(lower, words[w]))
            return 1;
    return 0;
}

static int node_in_use(const char *device)
{
    DIR *proc = opendir("/proc");
    if (!proc)
        return 1;
    int used = 0;
    const struct dirent *p;
    while (!used && (p = readdir(proc))) {
        if (p->d_name[0] < '1' || p->d_name[0] > '9')
            continue;
        char path[300];
        snprintf(path, sizeof(path), "/proc/%s/fd", p->d_name);
        DIR *fds = opendir(path);
        if (!fds)
            continue;
        const struct dirent *f;
        while (!used && (f = readdir(fds))) {
            char link[600], target[128];
            snprintf(link, sizeof(link), "%s/%s", path, f->d_name);
            const ssize_t n = readlink(link, target, sizeof(target) - 1);
            if (n > 0) {
                target[n] = 0;
                used = !strcmp(target, device);
            }
        }
        closedir(fds);
    }
    closedir(proc);
    return used;
}

static int v4l2(void)
{
    DIR *dir = opendir("/sys/class/video4linux");
    if (!dir) {
        printf("video4linux: none\n");
        return 0;
    }
    const struct dirent *e;
    while ((e = readdir(dir))) {
        if (strncmp(e->d_name, "video", 5))
            continue;
        char path[300], name[64] = {0}, device[300];
        snprintf(path, sizeof(path), "/sys/class/video4linux/%s/name", e->d_name);
        FILE *f = fopen(path, "r");
        if (f) {
            if (fgets(name, sizeof(name), f))
                name[strcspn(name, "\n")] = 0;
            fclose(f);
        }
        snprintf(device, sizeof(device), "/dev/%s", e->d_name);
        if (!codec_name(name)) {
            printf("%s '%s': not opened (not a codec name)\n", device, name);
            continue;
        }
        if (node_in_use(device)) {
            printf("%s '%s': not opened (in use)\n", device, name);
            continue;
        }
        const int fd = open(device, O_RDWR | O_NONBLOCK);
        if (fd < 0) {
            printf("%s '%s': open failed: %s\n", device, name, strerror(errno));
            continue;
        }
        struct v4l2_capability c = {0};
        if (ioctl(fd, VIDIOC_QUERYCAP, &c)) {
            printf("%s '%s': QUERYCAP failed: %s\n", device, name, strerror(errno));
            close(fd);
            continue;
        }
        const unsigned caps = c.capabilities & V4L2_CAP_DEVICE_CAPS ? c.device_caps : c.capabilities;
        printf("%s '%s': driver '%s' card '%s' device_caps 0x%08x\n", device, name, c.driver, c.card, caps);
        if (caps & (V4L2_CAP_VIDEO_M2M | V4L2_CAP_VIDEO_M2M_MPLANE)) {
            /* Advertised by the driver, not verified: the B5 advertised
             * 1920 wide and hung on anything wider than 1280. */
            v4l2_formats(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, "input");
            v4l2_formats(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT, "input");
            v4l2_formats(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, "output");
            v4l2_formats(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE, "output");
            v4l2_controls(fd);
        }
        close(fd);
    }
    closedir(dir);
    return 0;
}

/* ---------------------------------------------------------------- omx */

static int omx(const char *path)
{
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        printf("library: %s\n", dlerror());
        return 1;
    }
    uint32_t (*init)(void) = (uint32_t (*)(void))dlsym(lib, "OMX_Init");
    uint32_t (*deinit)(void) = (uint32_t (*)(void))dlsym(lib, "OMX_Deinit");
    uint32_t (*enumerate)(char *, uint32_t, uint32_t) = (uint32_t (*)(char *, uint32_t, uint32_t))dlsym(lib, "OMX_ComponentNameEnum");
    uint32_t (*roles)(char *, uint32_t *, unsigned char **) =
        (uint32_t (*)(char *, uint32_t *, unsigned char **))dlsym(lib, "OMX_GetRolesOfComponent");
    if (!init || !deinit || !enumerate) {
        printf("library: missing OpenMAX entry points\n");
        return 1;
    }
    const uint32_t status = init();
    if (status) {
        printf("OMX_Init: 0x%08x\n", status);
        return 1;
    }
    for (uint32_t i = 0; i < 128; ++i) {
        char name[128] = {0};
        if (enumerate(name, sizeof(name), i))
            break;
        printf("component %s roles:", name);
        uint32_t count = 0;
        if (roles && !roles(name, &count, NULL) && count && count <= 32) {
            static unsigned char storage[32][128];
            unsigned char *list[32];
            for (uint32_t j = 0; j < count; ++j)
                list[j] = storage[j];
            if (!roles(name, &count, list) && count <= 32)
                for (uint32_t j = 0; j < count; ++j)
                    printf(" %s", list[j]);
        }
        printf("\n");
    }
    deinit();
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 3 && !strcmp(argv[1], "elf")) {
        alarm(10);
        for (int i = 2; i < argc; ++i)
            elf_file(argv[i]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "vulkan")) {
        alarm(20);
        return vulkan(argv[2]);
    }
    if (argc == 2 && !strcmp(argv[1], "v4l2")) {
        alarm(20);
        return v4l2();
    }
    if (argc == 3 && !strcmp(argv[1], "omx")) {
        alarm(20);
        return omx(argv[2]);
    }
    fprintf(stderr, "usage: tv-probe elf FILE... | vulkan LIBRARY | v4l2 | omx LIBRARY\n");
    return 2;
}
