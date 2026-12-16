// Offline B5 quantizer. The trace contains one I and one P picture.
#include "../gpu-mpeg2/vk-common.h"

int main(void)
{
    FILE *in = fopen("rows.bin", "rb");
    if (!in || fseek(in, 0, SEEK_END)) return 1;
    long bytes = ftell(in);
    if (bytes <= 0 || bytes % 264 || bytes / 264 > 65535) return 1;
    uint32_t count = bytes / 264;
    rewind(in);
    open_device(false);
    VkPhysicalDeviceSubgroupProperties sg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sg};
    PFN_vkGetPhysicalDeviceProperties2 query =
        (PFN_vkGetPhysicalDeviceProperties2)get(instance, "vkGetPhysicalDeviceProperties2");
    if (!query) return 1;
    query(gpu, &props);
    if (sg.subgroupSize != 16 || !(sg.supportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)) return 1;

    void *rows, *levels, *stats;
    const int types[] = {BUFFER, BUFFER, BUFFER};
    struct pipeline p = make_pipeline(".", "quant", types, 3, NULL, 0);
    union resource buffers[] = {
        {.buffer = make_buffer(bytes, &rows)},
        {.buffer = make_buffer(count * 512, &levels)},
        {.buffer = make_buffer(count * 4, &stats)}
    };
    VkDescriptorSet set = make_set(p, types, buffers, 3);
    if (fread(rows, 264, count, in) != count) return 1;
    fclose(in);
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

    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(c, &begin), "begin");
    vkCmdResetQueryPool(c, queries, 0, 2);
    vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, 0);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(c, count, 1, 1);
    vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 1);
    const VkMemoryBarrier host = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(c), "end");
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &c};
    double sum = 0;
    for (int i = -4; i < 40; i++) {
        check(vkQueueSubmit(queue, 1, &submit, fence), "submit");
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, 2000000000ull), "wait");
        check(vkResetFences(device, 1, &fence), "reset");
        uint64_t t[2];
        check(vkGetQueryPoolResults(device, queries, 0, 2, sizeof(t), t, 8,
              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "timestamps");
        if (i >= 0) sum += (t[1] - t[0]) * properties.limits.timestampPeriod / 1e6;
    }
    fprintf(stderr, "%u chunks, %.3f ms per dispatch\n", count, sum / 40);
    FILE *out = fopen("levels.bin", "wb");
    if (!out) return 1;
    for (uint32_t i = 0; i < count; i++) {
        if (fwrite((char *)levels + 512*i, 512, 1, out) != 1 ||
            fwrite((char *)stats + 4*i, 4, 1, out) != 1) return 1;
    }
    return fclose(out) != 0;
}
