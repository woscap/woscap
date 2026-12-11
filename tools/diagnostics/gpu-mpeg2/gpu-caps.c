// Print Vulkan features, limits, and image layouts (including AFBC) that matter
// for video encoding. Only queries the driver; submits no GPU work.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    void *library = dlopen("/usr/lib/libmali.so", RTLD_NOW | RTLD_LOCAL);
    if (!library)
        return 1;
    VkResult (*negotiate)(uint32_t *) = (VkResult (*)(uint32_t *))dlsym(library, "vk_icdNegotiateLoaderICDInterfaceVersion");
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)dlsym(library, "vk_icdGetInstanceProcAddr");
    uint32_t version = 5;
    if (!negotiate || !get || negotiate(&version))
        return 1;
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance;
    if (((PFN_vkCreateInstance)get(NULL, "vkCreateInstance"))(&info, NULL, &instance))
        return 1;
#define LOAD(name) PFN_vk##name name = (PFN_vk##name)get(instance, "vk" #name)
    LOAD(EnumeratePhysicalDevices);
    LOAD(EnumerateDeviceExtensionProperties);
    LOAD(GetPhysicalDeviceFeatures2);
    LOAD(GetPhysicalDeviceProperties2);
    LOAD(GetPhysicalDeviceFormatProperties2);
    uint32_t one = 1;
    VkPhysicalDevice gpu;
    EnumeratePhysicalDevices(instance, &one, &gpu);

    static VkExtensionProperties extensions[512];
    uint32_t count = 512;
    EnumerateDeviceExtensionProperties(gpu, NULL, &count, extensions);
    printf("extensions (%u):", count);
    for (uint32_t i = 0; i < count; ++i)
        printf(" %s", extensions[i].extensionName + 3);

    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12};
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11};
    GetPhysicalDeviceFeatures2(gpu, &features);
    printf("\nint8=%u float16=%u int16=%u storage8=%u storage16=%u\n", f12.shaderInt8, f12.shaderFloat16,
           features.features.shaderInt16, f12.storageBuffer8BitAccess, f11.storageBuffer16BitAccess);
    VkPhysicalDeviceShaderIntegerDotProductProperties dot = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_PROPERTIES};
    VkPhysicalDeviceSubgroupProperties subgroup = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, .pNext = &dot};
    VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &subgroup};
    GetPhysicalDeviceProperties2(gpu, &properties);
    printf("dot4x8 accelerated: unsigned=%u signed=%u accumulate=%u; subgroup=%u ops=0x%x shared=%u\n",
           dot.integerDotProduct4x8BitPackedUnsignedAccelerated, dot.integerDotProduct4x8BitPackedSignedAccelerated,
           dot.integerDotProductAccumulatingSaturating4x8BitPackedUnsignedAccelerated, subgroup.subgroupSize,
           subgroup.supportedOperations, properties.properties.limits.maxComputeSharedMemorySize);

    static const struct { VkFormat format; const char *name; } formats[] = {
        {VK_FORMAT_R8_UNORM, "R8"}, {VK_FORMAT_R8G8_UNORM, "R8G8"}, {VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8"},
        {VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, "NV12"}, {VK_FORMAT_R16G16B16A16_SFLOAT, "RGBA16F"},
        {VK_FORMAT_R16G16B16A16_SINT, "RGBA16I"}};
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        VkDrmFormatModifierPropertiesEXT modifiers[64];
        VkDrmFormatModifierPropertiesListEXT list = {.sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT,
            .drmFormatModifierCount = 64, .pDrmFormatModifierProperties = modifiers};
        VkFormatProperties2 p = {.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &list};
        GetPhysicalDeviceFormatProperties2(gpu, formats[i].format, &p);
        printf("%s linear=0x%x optimal=0x%x modifiers=%u\n", formats[i].name, p.formatProperties.linearTilingFeatures,
               p.formatProperties.optimalTilingFeatures, list.drmFormatModifierCount);
        for (uint32_t k = 0; k < list.drmFormatModifierCount; ++k) {
            const uint64_t m = modifiers[k].drmFormatModifier;
            const VkFormatFeatureFlags f = modifiers[k].drmFormatModifierTilingFeatures;
            // Arm is vendor 8; type 0 is AFBC, 1 is miscellaneous, 2 is AFRC.
            const unsigned type = (unsigned)(m >> 52) & 15;
            printf("  %016llx %-6s sampled=%d storage=%d color=%d\n", (unsigned long long)m,
                   !m ? "linear" : m >> 56 != 8 ? "other" : type == 0 ? "AFBC" : type == 2 ? "AFRC" : "ARM",
                   !!(f & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT), !!(f & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT),
                   !!(f & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT));
        }
    }
    return 0;
}
