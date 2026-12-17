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
static int drop_fine_diagonal;
static struct pipeline pipe_dwt, pipe_raw, pipe_interior;
struct dwt_dispatch {
    struct params plane;
    _Alignas(8) int tile_offset[2]; // Matches the GLSL push constant ivec2.
};
static void setup(int wave)
{
    const char *diagonal = getenv("PYRO_FINE_DIAGONAL");
    drop_fine_diagonal = wave == WAVE_HAAR_53 && diagonal && !strcmp(diagonal, "0");
    const char *mode = getenv("PYRO_DWT");
    const bool interior = mode && !strcmp(mode, "interior");
    const bool raw = interior || (mode && !strcmp(mode, "raw"));
    if (mode && ((!raw && strcmp(mode, "baseline")) || (raw && wave != WAVE_53))) {
        fprintf(stderr, "PYRO_DWT must be baseline, raw, or interior (the latter two require 5/3).\n");
        exit(1);
    }
    const char *profile = getenv("PYRO_PROFILE_DWT");
    profile_dwt = profile && atoi(profile);
    open_device(false);
    const int types[] = {BUFFER, BUFFER, BUFFER};
    pipe_dwt = make_pipeline(SHADERS, wave == 97 ? "dwt97" : "dwt53", types, 3, NULL, 0);
    if (wave == WAVE_HAAR_53)
        pipe_raw = make_pipeline(SHADERS, "dwt-haar", types, 3, NULL, 0);
    else if (raw)
        pipe_raw = make_pipeline(SHADERS, "dwt53-raw", types, 3, NULL, 0);
    if (interior)
        pipe_interior = make_pipeline(SHADERS, "dwt53-interior", types, 3, NULL, 0);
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

static void dispatch_raw_region(VkCommandBuffer c, struct params plane, int x, int y, int cols, int rows)
{
    const struct dwt_dispatch args = {.plane = plane, .tile_offset = {x, y}};
    vkCmdPushConstants(c, pipe_dwt.layout, shader_stages, 0, sizeof(args), &args);
    vkCmdDispatch(c, cols, rows, 1);
}

static void dispatch_raw_plane(VkCommandBuffer c, struct params plane, int cols, int rows)
{
    // A group starting at x,y reads [x-4,x+35] × [y-4,y+35].
    const int right = (plane.w - 4) / 32, bottom = (plane.h - 4) / 32;
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_raw.pipeline);
    if (!pipe_interior.pipeline || right <= 1 || bottom <= 1) {
        dispatch_raw_region(c, plane, 0, 0, cols, rows);
        return;
    }
    dispatch_raw_region(c, plane, 0, 0, cols, 1);
    dispatch_raw_region(c, plane, 0, bottom, cols, rows - bottom);
    dispatch_raw_region(c, plane, 0, 1, 1, bottom - 1);
    dispatch_raw_region(c, plane, right, 1, cols - right, bottom - 1);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_interior.pipeline);
    dispatch_raw_region(c, plane, 1, 1, right - 1, bottom - 1);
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
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_dwt.layout, 0, 1, &s->set, 0, NULL);
    // The last blocks in a band can include padding. Keep it deterministic.
    VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                         .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                         .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
    for (int l = 0; l < DEPTH; l++) {
        if (l)
            vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
        const bool first_pass = l == 0 && pipe_raw.pipeline;
        if (!first_pass && (l == 0 || (l == 1 && pipe_raw.pipeline)))
            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_dwt.pipeline);
        for (int p = 0; p < PLANES; p++) {
            struct params plane = param[l][p];
            // Quantize HH to zero. Leave LL and the directional bands intact.
            if (l == 0 && drop_fine_diagonal)
                plane.hh = 0;
            const int cols = (plane.w + 31) / 32, rows = (plane.h + 31) / 32;
            if (first_pass) {
                dispatch_raw_plane(c, plane, cols, rows);
            } else {
                vkCmdPushConstants(c, pipe_dwt.layout, shader_stages, 0, sizeof(plane), &plane);
                vkCmdDispatch(c, cols, rows, 1);
            }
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
