// Vulkan setup shared by gpu-bench.c and gpu-h264.c.
#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"

#include "picture-size.h"
enum { FRAME = W * H * 3 / 2, MACROBLOCKS = MB_W * MB_H, BLOCKS = MACROBLOCKS * 6 };

struct heap_allocation { uint64_t len; uint32_t fd, fd_flags; uint64_t heap_flags; };
#define HEAP_ALLOC _IOWR('H', 0, struct heap_allocation)
struct buffer_sync { uint64_t flags; };
#define BUFFER_SYNC _IOW('b', 0, struct buffer_sync)
enum { SYNC_WRITE = 2, SYNC_START = 0, SYNC_END = 4 };

#define FUNCTIONS(X) \
    X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) \
    X(GetPhysicalDeviceMemoryProperties) X(CreateDevice) X(GetDeviceQueue) X(DestroyDevice) \
    X(DeviceWaitIdle) X(CreateBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(AllocateMemory) X(MapMemory) X(CreateImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(GetImageSubresourceLayout) X(CreateImageView) X(CreateSampler) X(CreateShaderModule) \
    X(CreateDescriptorSetLayout) X(CreatePipelineLayout) X(CreateComputePipelines) \
    X(CreateDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateCommandPool) \
    X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) \
    X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdDispatch) \
    X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer) X(CmdClearColorImage) X(CreateQueryPool) \
    X(CmdResetQueryPool) X(CmdWriteTimestamp) X(GetQueryPoolResults) X(CreateFence) X(ResetFences) \
    X(WaitForFences) X(QueueSubmit) X(InvalidateMappedMemoryRanges) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(CreateGraphicsPipelines) X(CmdDraw) X(CmdBeginRendering) X(CmdEndRendering)
#define DECLARE(name) static PFN_vk##name vk##name;
FUNCTIONS(DECLARE)
static PFN_vkGetMemoryFdPropertiesKHR vkGetMemoryFdPropertiesKHR;

static PFN_vkGetImageSubresourceLayout2EXT vkGetImageSubresourceLayout2EXT;

static PFN_vkGetInstanceProcAddr get;
static VkInstance instance;
static VkPhysicalDeviceProperties properties;
static VkQueue queue;
static VkPhysicalDevice gpu;
static VkDevice device;
static VkPhysicalDeviceMemoryProperties memory;

static void check(VkResult result, const char *what)
{
    if (result == VK_SUCCESS)
        return;
    fprintf(stderr, "%s failed: %d\n", what, (int)result);
    _exit(1);
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags preferred)
{
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
            const VkMemoryPropertyFlags flags = memory.memoryTypes[i].propertyFlags;
            const VkMemoryPropertyFlags need = wanted | (pass ? 0 : preferred);
            if ((bits & (1u << i)) && (flags & need) == need)
                return i;
        }
    fprintf(stderr, "No suitable memory type\n");
    _exit(1);
}

static VkDeviceMemory allocate(VkMemoryRequirements r, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags preferred)
{
    const VkMemoryAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size,
        .memoryTypeIndex = memory_type(r.memoryTypeBits, wanted, preferred)};
    VkDeviceMemory m;
    check(vkAllocateMemory(device, &info, NULL, &m), "vkAllocateMemory");
    return m;
}

static VkBuffer make_buffer(VkDeviceSize size, void **mapped)
{
    const VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer b;
    check(vkCreateBuffer(device, &info, NULL, &b), "vkCreateBuffer");
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(device, b, &r);
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkDeviceMemory m = mapped ? allocate(r, host, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
                              : allocate(r, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkBindBufferMemory(device, b, m, 0), "vkBindBufferMemory");
    if (mapped)
        check(vkMapMemory(device, m, 0, VK_WHOLE_SIZE, 0, mapped), "vkMapMemory");
    return b;
}

// A buffer the CPU reads. Prefers cached memory, which may not be coherent:
// call invalidate() after the GPU finishes and before reading.
static VkBuffer make_output(VkDeviceSize size, void **mapped, VkDeviceMemory *m)
{
    const VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer b;
    check(vkCreateBuffer(device, &info, NULL, &b), "vkCreateBuffer output");
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(device, b, &r);
    *m = allocate(r, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    check(vkBindBufferMemory(device, b, *m, 0), "vkBindBufferMemory output");
    check(vkMapMemory(device, *m, 0, VK_WHOLE_SIZE, 0, mapped), "vkMapMemory output");
    return b;
}

static void invalidate(const VkDeviceMemory *m, uint32_t count)
{
    VkMappedMemoryRange ranges[8];
    for (uint32_t i = 0; i < count; ++i)
        ranges[i] = (VkMappedMemoryRange){.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = m[i], .size = VK_WHOLE_SIZE};
    check(vkInvalidateMappedMemoryRanges(device, count, ranges), "vkInvalidateMappedMemoryRanges");
}

struct image { VkImage image; VkImageView view; VkBuffer alias; int pitch; uint8_t *mapped; };

static VkImageView make_view(VkImage image, VkFormat format)
{
    const VkImageViewCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView view;
    check(vkCreateImageView(device, &info, NULL, &view), "vkCreateImageView");
    return view;
}

static struct image make_image(int width, int height, VkFormat format, VkImageUsageFlags usage, bool linear)
{
    struct image out = {0};
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .flags = linear ? VK_IMAGE_CREATE_ALIAS_BIT : 0,
        .format = format, .extent = {(uint32_t)width, (uint32_t)height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = linear ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL,
        .usage = usage};
    check(vkCreateImage(device, &info, NULL, &out.image), "vkCreateImage");
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(device, out.image, &r);
    if (linear) {
        const VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout layout;
        vkGetImageSubresourceLayout(device, out.image, &sub, &layout);
        out.pitch = (int)layout.rowPitch;
        const VkBufferCreateInfo buffer = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = r.size,
            .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
        check(vkCreateBuffer(device, &buffer, NULL, &out.alias), "vkCreateBuffer alias");
        VkMemoryRequirements b;
        vkGetBufferMemoryRequirements(device, out.alias, &b);
        r.memoryTypeBits &= b.memoryTypeBits;
        if (b.size > r.size)
            r.size = b.size;
        if (layout.offset || out.pitch % 8) {
            fprintf(stderr, "Unsupported linear layout\n");
            _exit(1);
        }
    }
    VkDeviceMemory m = allocate(r, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkBindImageMemory(device, out.image, m, 0), "vkBindImageMemory");
    if (linear)
        check(vkBindBufferMemory(device, out.alias, m, 0), "vkBindBufferMemory alias");
    out.view = make_view(out.image, format);
    return out;
}

static const char *compression(VkImage image)
{
    if (!vkGetImageSubresourceLayout2EXT)
        return "unknown";
    VkImageCompressionPropertiesEXT c = {.sType = VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_PROPERTIES_EXT};
    VkSubresourceLayout2EXT layout = {.sType = VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT, .pNext = &c};
    const VkImageSubresource2EXT sub = {.sType = VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}};
    vkGetImageSubresourceLayout2EXT(device, image, &sub, &layout);
    return c.imageCompressionFlags == VK_IMAGE_COMPRESSION_DISABLED_EXT ? "off" : "on";
}

// A render target. Level targets are linear and mapped, so the CPU can read them.
static struct image make_target(int width, int height, VkFormat format, bool mapped, bool compress, bool copy)
{
    struct image out = {0};
    const VkImageCompressionControlEXT control = {.sType = VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT,
        .flags = VK_IMAGE_COMPRESSION_DISABLED_EXT};
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = !mapped && !compress && vkGetImageSubresourceLayout2EXT ? &control : NULL,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {(uint32_t)width, (uint32_t)height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = mapped ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 (copy ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0)};
    check(vkCreateImage(device, &info, NULL, &out.image), "vkCreateImage target");
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(device, out.image, &r);
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkDeviceMemory m = mapped ? allocate(r, host, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
                              : allocate(r, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkBindImageMemory(device, out.image, m, 0), "vkBindImageMemory target");
    if (mapped) {
        const VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout layout;
        vkGetImageSubresourceLayout(device, out.image, &sub, &layout);
        void *data;
        check(vkMapMemory(device, m, 0, VK_WHOLE_SIZE, 0, &data), "vkMapMemory target");
        out.mapped = (uint8_t *)data + layout.offset;
        out.pitch = (int)layout.rowPitch;
    }
    out.view = make_view(out.image, format);
    return out;
}

// A plane in system dma-buf memory, sampled by the GPU without a copy.
static struct image import_plane(int width, int height, VkFormat format, int *fd, uint8_t **mapped)
{
    struct image out = {.pitch = W};
    const size_t size = ((size_t)W * (size_t)height + 4095) & ~(size_t)4095;
    const int heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
    struct heap_allocation a = {.len = size, .fd_flags = O_RDWR | O_CLOEXEC};
    if (heap < 0 || ioctl(heap, HEAP_ALLOC, &a) < 0) {
        fprintf(stderr, "dma-buf allocation failed: %s\n", strerror(errno));
        _exit(1);
    }
    close(heap);
    *fd = (int)a.fd;
    *mapped = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, 0);
    if (*mapped == MAP_FAILED) {
        fprintf(stderr, "dma-buf map failed: %s\n", strerror(errno));
        _exit(1);
    }
    const VkSubresourceLayout plane = {.rowPitch = W};
    const VkImageDrmFormatModifierExplicitCreateInfoEXT modifier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
        .drmFormatModifier = 0, .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &plane};
    const VkExternalMemoryImageCreateInfo external = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .pNext = &modifier, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &external,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {(uint32_t)width, (uint32_t)height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, .usage = VK_IMAGE_USAGE_SAMPLED_BIT};
    check(vkCreateImage(device, &info, NULL, &out.image), "vkCreateImage dma-buf");
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(device, out.image, &r);
    VkMemoryFdPropertiesKHR fd_properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    check(vkGetMemoryFdPropertiesKHR(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, *fd, &fd_properties),
          "vkGetMemoryFdPropertiesKHR");
    const VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .image = out.image};
    const VkImportMemoryFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .pNext = &dedicated,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = dup(*fd)};
    const VkMemoryAllocateInfo allocation = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &import,
        .allocationSize = size, .memoryTypeIndex = memory_type(r.memoryTypeBits & fd_properties.memoryTypeBits, 0, 0)};
    VkDeviceMemory m;
    check(vkAllocateMemory(device, &allocation, NULL, &m), "dma-buf import");
    check(vkBindImageMemory(device, out.image, m, 0), "vkBindImageMemory dma-buf");
    out.view = make_view(out.image, format);
    return out;
}

static VkSampler sampler;
static VkDescriptorPool descriptor_pool;

struct pipeline { VkPipeline pipeline; VkPipelineLayout layout; VkDescriptorSetLayout set; };
enum { SAMPLED = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, IMAGE = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
       BUFFER = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };

static const VkShaderStageFlags shader_stages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

#ifdef EMBED_SHADERS
#include "shaders.h"
#endif

// Reads directory/name.spv, or a built-in shader when directory is NULL.
static VkShaderModule load_shader(const char *directory, const char *name)
{
#ifdef EMBED_SHADERS
    for (size_t i = 0; !directory && i < sizeof(built_in) / sizeof(built_in[0]); ++i)
        if (!strcmp(built_in[i].name, name)) {
            const VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                .codeSize = built_in[i].size, .pCode = built_in[i].code};
            VkShaderModule module;
            check(vkCreateShaderModule(device, &info, NULL, &module), name);
            return module;
        }
#endif
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.spv", directory ? directory : ".", name);
    FILE *file = fopen(path, "rb");
    static uint32_t code[65536];
    const size_t words = file ? fread(code, 4, 65536, file) : 0;
    if (!words) {
        fprintf(stderr, "Cannot read %s\n", path);
        _exit(1);
    }
    fclose(file);
    const VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = words * 4, .pCode = code};
    VkShaderModule module;
    check(vkCreateShaderModule(device, &info, NULL, &module), name);
    return module;
}

static struct pipeline make_layout(const int *types, uint32_t count)
{
    struct pipeline p = {0};
    VkDescriptorSetLayoutBinding bindings[8] = {0};
    for (uint32_t i = 0; i < count; ++i)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, (VkDescriptorType)types[i], 1, shader_stages, NULL};
    const VkDescriptorSetLayoutCreateInfo set = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = count, .pBindings = bindings};
    check(vkCreateDescriptorSetLayout(device, &set, NULL, &p.set), "set layout");
    const VkPushConstantRange range = {shader_stages, 0, 80};
    const VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &p.set, .pushConstantRangeCount = 1, .pPushConstantRanges = &range};
    check(vkCreatePipelineLayout(device, &layout, NULL, &p.layout), "pipeline layout");
    return p;
}

static struct pipeline make_pipeline(const char *directory, const char *name, const int *types, uint32_t count,
                                     const int32_t *constants, uint32_t constant_count)
{
    struct pipeline p = make_layout(types, count);
    VkSpecializationMapEntry entries[8];
    if (constant_count > 8)
        exit(1);
    for (uint32_t i = 0; i < constant_count; ++i)
        entries[i] = (VkSpecializationMapEntry){i, i * 4, 4};
    const VkSpecializationInfo special = {constant_count, entries, constant_count * 4, constants};
    const VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = load_shader(directory, name), .pName = "main", .pSpecializationInfo = &special},
        .layout = p.layout};
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &p.pipeline), name);
    return p;
}

static struct pipeline make_draw(const char *directory, const char *name, const int *types, uint32_t count,
                                 VkFormat format, uint32_t targets, VkExtent2D size)
{
    struct pipeline p = make_layout(types, count);
    const VkPipelineShaderStageCreateInfo shaders[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = load_shader(directory, "triangle"), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = load_shader(directory, name), .pName = "main"}};
    const VkFormat formats[2] = {format, format};
    const VkPipelineRenderingCreateInfo rendering = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = targets, .pColorAttachmentFormats = formats};
    const VkPipelineVertexInputStateCreateInfo vertex = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkViewport viewport = {0, 0, (float)size.width, (float)size.height, 0, 1};
    const VkRect2D scissor = {{0, 0}, size};
    const VkPipelineViewportStateCreateInfo view = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor};
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineColorBlendAttachmentState write[2] = {{.colorWriteMask = 15}, {.colorWriteMask = 15}};
    const VkPipelineColorBlendStateCreateInfo blend = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = targets, .pAttachments = write};
    const VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering, .stageCount = 2, .pStages = shaders, .pVertexInputState = &vertex,
        .pInputAssemblyState = &assembly, .pViewportState = &view, .pRasterizationState = &raster,
        .pMultisampleState = &samples, .pColorBlendState = &blend, .layout = p.layout};
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &p.pipeline), name);
    return p;
}

static void draw(VkCommandBuffer c, const struct image *targets, uint32_t count, VkExtent2D size)
{
    VkRenderingAttachmentInfo color[2];
    for (uint32_t i = 0; i < count; ++i)
        color[i] = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = targets[i].view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    const VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, size},
        .layerCount = 1, .colorAttachmentCount = count, .pColorAttachments = color};
    vkCmdBeginRendering(c, &info);
    vkCmdDraw(c, 3, 1, 0, 0);
    vkCmdEndRendering(c);
}

union resource { VkImageView view; VkBuffer buffer; };

static VkDescriptorSet make_set(struct pipeline p, const int *types, const union resource *resources, uint32_t count)
{
    const VkDescriptorSetAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descriptor_pool, .descriptorSetCount = 1, .pSetLayouts = &p.set};
    VkDescriptorSet set;
    check(vkAllocateDescriptorSets(device, &info, &set), "descriptor set");
    for (uint32_t i = 0; i < count; ++i) {
        VkDescriptorImageInfo image = {sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorBufferInfo buffer = {VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
        if (types[i] == BUFFER)
            buffer.buffer = resources[i].buffer;
        else
            image.imageView = resources[i].view;
        const VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .dstBinding = i, .descriptorCount = 1, .descriptorType = (VkDescriptorType)types[i],
            .pImageInfo = &image, .pBufferInfo = &buffer};
        vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    }
    return set;
}

static void barrier(VkCommandBuffer c)
{
    const VkMemoryBarrier all = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &all, 0, NULL, 0, NULL);
}

static void to_general(VkCommandBuffer c, VkImage image, VkImageLayout from)
{
    const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = from, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// Exits on failure. dmabuf enables importing input planes.
static void open_device(bool dmabuf)
{
    // The TV has no Vulkan loader, so use the Mali driver's ICD entry point.
    void *library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (library) {
        get = (PFN_vkGetInstanceProcAddr)dlsym(library, "vkGetInstanceProcAddr");
    } else if ((library = dlopen("/usr/lib/libmali.so", RTLD_NOW | RTLD_LOCAL))) {
        VkResult (*negotiate)(uint32_t *) = (VkResult (*)(uint32_t *))dlsym(library, "vk_icdNegotiateLoaderICDInterfaceVersion");
        uint32_t version = 5;
        if (negotiate && negotiate(&version) == VK_SUCCESS)
            get = (PFN_vkGetInstanceProcAddr)dlsym(library, "vk_icdGetInstanceProcAddr");
    }
    if (!get) {
        fprintf(stderr, "No Vulkan driver\n");
        _exit(1);
    }
    const VkApplicationInfo application = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "gpu-bench", .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo instance_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &application};
    check(((PFN_vkCreateInstance)get(NULL, "vkCreateInstance"))(&instance_info, NULL, &instance), "vkCreateInstance");
#define LOAD(name) if (!(vk##name = (PFN_vk##name)get(instance, "vk" #name))) { fprintf(stderr, "Missing vk" #name "\n"); _exit(1); }
    FUNCTIONS(LOAD)
    vkGetMemoryFdPropertiesKHR = (PFN_vkGetMemoryFdPropertiesKHR)get(instance, "vkGetMemoryFdPropertiesKHR");
    uint32_t one = 1;
    PFN_vkEnumerateDeviceExtensionProperties list_extensions =
        (PFN_vkEnumerateDeviceExtensionProperties)get(instance, "vkEnumerateDeviceExtensionProperties");
    const VkResult enumerated = vkEnumeratePhysicalDevices(instance, &one, &gpu);
    if ((enumerated != VK_SUCCESS && enumerated != VK_INCOMPLETE) || !one)
        _exit(1);
    vkGetPhysicalDeviceProperties(gpu, &properties);
    vkGetPhysicalDeviceMemoryProperties(gpu, &memory);

    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority};
    VkPhysicalDeviceShaderFloat16Int8Features float16 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES, .shaderFloat16 = VK_TRUE};
    VkPhysicalDeviceDynamicRenderingFeatures rendering = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, .dynamicRendering = VK_TRUE};
    VkPhysicalDeviceImageCompressionControlFeaturesEXT control = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT, .imageCompressionControl = VK_TRUE};
    float16.pNext = &rendering;
    const VkPhysicalDeviceFeatures features = {.shaderStorageImageExtendedFormats = VK_TRUE, .shaderInt16 = VK_TRUE};
    const char *extensions[4];
    uint32_t extension_count = 0;
    if (dmabuf) {
        extensions[extension_count++] = "VK_KHR_external_memory_fd";
        extensions[extension_count++] = "VK_EXT_external_memory_dma_buf";
        extensions[extension_count++] = "VK_EXT_image_drm_format_modifier";
    }
    static VkExtensionProperties available[512];
    uint32_t available_count = 512;
    list_extensions(gpu, NULL, &available_count, available);
    for (uint32_t i = 0; i < available_count; ++i)
        if (!strcmp(available[i].extensionName, "VK_EXT_image_compression_control")) {
            extensions[extension_count++] = "VK_EXT_image_compression_control";
            rendering.pNext = &control;
            vkGetImageSubresourceLayout2EXT =
                (PFN_vkGetImageSubresourceLayout2EXT)get(instance, "vkGetImageSubresourceLayout2EXT");
        }
    const VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &float16,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .enabledExtensionCount = extension_count,
        .ppEnabledExtensionNames = extensions, .pEnabledFeatures = &features};
    check(vkCreateDevice(gpu, &device_info, NULL, &device), "vkCreateDevice");
    vkGetDeviceQueue(device, 0, 0, &queue);

    const VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    check(vkCreateSampler(device, &sampler_info, NULL, &sampler), "vkCreateSampler");
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 160},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 32}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 160}};
    const VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 64, .poolSizeCount = 3, .pPoolSizes = sizes};
    check(vkCreateDescriptorPool(device, &pool_info, NULL, &descriptor_pool), "vkCreateDescriptorPool");
}
#pragma GCC diagnostic pop
