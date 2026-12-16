// Two independent output buffers allow CPU packing of N while Vulkan runs N+1.
struct slot {
    VkBuffer input, output;
    VkDeviceMemory mem;
    void *pixels, *levels;
    VkDescriptorSet set;
    VkCommandBuffer cmd;
    VkFence fence;
    VkQueryPool query;
    double start;
};
static struct slot frames[2];
#ifdef EMBED_SHADERS
#define SHADERS NULL
#else
#define SHADERS "."
#endif
enum { DWT_DISPATCHES = DEPTH * PLANES, DWT_QUERIES = DWT_DISPATCHES + 2 };
static int profile_dwt;
static struct pipeline pipe_dwt;
static void setup(int wave)
{
    open_device(false);
    const int types[] = {BUFFER, BUFFER, BUFFER};
    pipe_dwt = make_pipeline(SHADERS, wave == 97 ? "dwt97" : "dwt53", types, 3, NULL, 0);
    VkCommandPool pool;
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    check(vkCreateCommandPool(device, &pi, NULL, &pool), "pool");
    VkCommandBufferAllocateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                      .commandPool = pool,
                                      .commandBufferCount = 1};
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                .queryCount = profile_dwt ? DWT_QUERIES : 2};
    for (int i = 0; i < 2; i++) {
        struct slot *s = frames + i;
        s->input = make_buffer(raw_bytes, &s->pixels);
        s->output = make_output(samples, &s->levels, &s->mem);
        union resource res[] = {
            {.buffer = s->input}, {.buffer = make_buffer(scratch * 2, NULL)}, {.buffer = s->output}};
        s->set = make_set(pipe_dwt, types, res, 3);
        check(vkAllocateCommandBuffers(device, &ci, &s->cmd), "cmd");
        check(vkCreateFence(device, &fi, NULL, &s->fence), "fence");
        check(vkCreateQueryPool(device, &qi, NULL, &s->query), "queries");
    }
}
// With input NULL the caller has already filled s->pixels.
static void submit(struct slot *s, const uint8_t *input)
{
    s->start = now_ms();
    if (input)
        pad(input, s->pixels);
    VkCommandBuffer c = s->cmd;
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(c, &bi), "begin");
    vkCmdResetQueryPool(c, s->query, 0, profile_dwt ? DWT_QUERIES : 2);
    vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s->query, 0);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_dwt.pipeline);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_dwt.layout, 0, 1, &s->set, 0, NULL);
    // The last blocks in a band can include padding. Keep it deterministic.
    VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                         .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                         .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
    for (int l = 0; l < DEPTH; l++) {
        if (l)
            vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
        for (int p = 0; p < 3; p++) {
            struct params a = param[l][p];
            vkCmdPushConstants(c, pipe_dwt.layout, stages, 0, sizeof(a), &a);
            vkCmdDispatch(c, (a.w + 31) / 32, (a.h + 31) / 32, 1);
            if (profile_dwt)
                vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, s->query, 1 + l * PLANES + p);
        }
    }
    b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b,
                         0, NULL, 0, NULL);
    vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->query, profile_dwt ? DWT_QUERIES - 1 : 1);
    check(vkEndCommandBuffer(c), "end");
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    check(vkQueueSubmit(queue, 1, &si, s->fence), "submit");
}
static double finish(struct slot *s, double *dispatch_ms)
{
    check(vkWaitForFences(device, 1, &s->fence, VK_TRUE, 5000000000ull), "wait");
    check(vkResetFences(device, 1, &s->fence), "reset");
    uint64_t t[DWT_QUERIES];
    const unsigned count = profile_dwt ? DWT_QUERIES : 2;
    check(vkGetQueryPoolResults(device, s->query, 0, count, sizeof(t), t, sizeof(t[0]),
                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
          "time");
    invalidate(&s->mem, 1);
    const double ms_per_tick = properties.limits.timestampPeriod / 1e6;
    if (profile_dwt && dispatch_ms)
        for (int i = 0; i < DWT_DISPATCHES; i++)
            dispatch_ms[i] = (t[i + 1] - t[i]) * ms_per_tick;
    return (t[count - 1] - t[0]) * ms_per_tick;
}
