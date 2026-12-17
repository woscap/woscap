// Persistent 32-bit B5 Vulkan worker. The 64-bit encoder owns the dma-buf.
// stdin carries batches of dispatches. stdout acknowledges the completed fence.
#include "../gpu-mpeg2/vk-common.h"

static VkBuffer import_buffer(int fd, uint32_t size)
{
    const VkExternalMemoryBufferCreateInfo ext = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = &ext, .size = size, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkBuffer b;
    check(vkCreateBuffer(device, &info, NULL, &b), "create external buffer");
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(device, b, &r);
    if (r.size > size || !vkGetMemoryFdPropertiesKHR) _exit(1);
    VkMemoryFdPropertiesKHR props = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    check(vkGetMemoryFdPropertiesKHR(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
                                    fd, &props), "dma-buf properties");
    const VkMemoryDedicatedAllocateInfo dedicated = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = b};
    const VkImportMemoryFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        .pNext = &dedicated, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = fd};
    const VkMemoryAllocateInfo allocation = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &import, .allocationSize = size,
        .memoryTypeIndex = memory_type(r.memoryTypeBits & props.memoryTypeBits, 0, 0)};
    VkDeviceMemory m;
    check(vkAllocateMemory(device, &allocation, NULL, &m), "import buffer");
    check(vkBindBufferMemory(device, b, m, 0), "bind external buffer");
    return b;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 1;
    const uint32_t size = strtoul(argv[2], NULL, 10);
    if (!size || size > 64*1024*1024) return 1;
    open_device(true);
    VkPhysicalDeviceSubgroupProperties sg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sg};
    PFN_vkGetPhysicalDeviceProperties2 query =
        (PFN_vkGetPhysicalDeviceProperties2)get(instance, "vkGetPhysicalDeviceProperties2");
    if (!query) return 1;
    query(gpu, &props);
    if (!(sg.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT) || sg.subgroupSize != 16 || !(sg.supportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)) return 1;
    union resource buffers[] = {
        {.buffer = import_buffer(atoi(argv[1]), size)},
        {.buffer = make_buffer(size, NULL)}
    };
    const int types[] = {BUFFER, BUFFER};
    const char *names[] = {"forward", "inverse", "band", "down", "up"};
    struct pipeline pipes[5];
    VkDescriptorSet sets[5];
    for (int i = 0; i < 5; i++) {
        pipes[i] = make_pipeline(".", names[i], types, 2, NULL, 0);
        sets[i] = make_set(pipes[i], types, buffers, 2);
    }
    VkCommandPool command_pool;
    const VkCommandPoolCreateInfo command_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    check(vkCreateCommandPool(device, &command_info, NULL, &command_pool), "vkCreateCommandPool");
    VkCommandBuffer c;
    const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    check(vkAllocateCommandBuffers(device, &commands, &c), "vkAllocateCommandBuffers");
    VkQueryPool queries;
    const VkQueryPoolCreateInfo query_info = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2};
    check(vkCreateQueryPool(device, &query_info, NULL, &queries), "vkCreateQueryPool");
    VkFence fence;
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    check(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");
    puts("ready");
    fflush(stdout);
    uint32_t op, count;
    while (scanf("%u%u", &op, &count) == 2) {
        if (op > 2 || !count || count > 256) return 1;
        const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        check(vkBeginCommandBuffer(c, &begin), "begin");
        vkCmdResetQueryPool(c, queries, 0, 2);
        vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, 0);
        unsigned bound = 5;
        for (unsigned i = 0; i < count; i++) {
            uint32_t p[7];
            for (int j = 0; j < 7; j++)
                if (scanf("%u", &p[j]) != 1) return 1;
            uint32_t w = p[2], h = p[3];
            if (!w || !h || w > 4096 || h > 4096 || w > p[1] ||
                p[0] + (uint64_t)p[1]*(h-1) + w > size/4) return 1;
            uint32_t x, y;
            if (op == 2) {
                x = (w+127)/128;
                y = h;
                if ((uint64_t)p[6]+x*y > size/4) return 1;
            } else {
                if (w < 6 || h < 6) return 1;
                x = p[4] ? (w+15)/16 : (w+23)/24;
                y = p[4] ? (h+31)/32 : h;
                if (i && p[5]) {
                    const VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
                    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
                }
            }
            unsigned k = op < 2 && p[4] ? op+3 : op;
            if (bound != k) {
                vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k].pipeline);
                vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k].layout,
                                        0, 1, &sets[k], 0, NULL);
                bound = k;
            }
            vkCmdPushConstants(c, pipes[k].layout, shader_stages, 0, sizeof(p), p);
            vkCmdDispatch(c, x, y, 1);
        }
        const VkMemoryBarrier end = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 1, &end, 0, NULL, 0, NULL);
        vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 1);
        check(vkEndCommandBuffer(c), "end");
        const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1, .pCommandBuffers = &c};
        check(vkQueueSubmit(queue, 1, &submit, fence), "submit");
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, 2000000000ull), "wait");
        check(vkResetFences(device, 1, &fence), "reset");
        uint64_t t[2];
        check(vkGetQueryPoolResults(device, queries, 0, 2, sizeof(t), t, 8,
              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "timestamps");
        printf("%.6f\n", (t[1]-t[0])*properties.limits.timestampPeriod/1e6);
        fflush(stdout);
    }
    return 0;
}
