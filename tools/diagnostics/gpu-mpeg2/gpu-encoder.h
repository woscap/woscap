// H.264 encoder core shared by gpu-h264.c (offline) and gpu-shared.c (live).
// One thread calls encoder_begin, encoder_load and encoder_submit for pictures
// 0, 1, 2...; another calls encoder_finish in the same order. SLOTS pictures can
// be in flight: the CPU codes one while the GPU works on the next, and a third waits,
// so one slow picture does not cost a capture.
#pragma once
#include "vk-common.h"
#include "cavlc.h"
#include <pthread.h>
#include <semaphore.h>

// SLICES must match SLICES in smooth.comp and h264.glsl. Six slices on three threads
// share the CPU coding evenly; four left one thread with half the picture.
enum { SLICES = 6, SLOTS = 3, INPUT = 0, PYRAMID, WIDE, COARSE, MOTION, SMOOTH, SMOOTH2, LUMA, CHROMA, INTRA16, END,
       LEVELS = BLOCKS * 64 + MACROBLOCKS * 32, ACCESS_UNIT = 6 << 20,
       // Motion search areas: wide.comp covers 64x64 pixels, coarse.comp 32x32.
       WIDE_W = MB_W / 4, WIDE_H = (MB_H + 3) / 4, COARSE_W = MB_W / 2, COARSE_H = (MB_H + 1) / 2 };
// Levels are stored in 8 bits. At low QP the shaders limit larger ones to 127, which
// the next picture corrects.
enum { MIN_QP = 12, MAX_QP = 42 };

#define GPU_BUSY_MS 15.3
#define GPU_EASY_MS 14.3

struct slot {
    struct image luma, chroma;
    int fd[2];
    uint8_t *planes[2];
    VkBuffer staging, vectors, levels, masks, readback;
    void *staging_map, *vectors_map, *levels_map, *masks_map, *readback_map;
    VkDeviceMemory output[4];  // vectors, levels, masks, readback
    VkDescriptorSet sets[2][END];  // by reference: pictures alternate between two
    VkCommandBuffer commands;
    VkQueryPool queries;
    VkFence fence;
    sem_t ready, empty;
    int qp;
};

struct encoded {
    const uint8_t *data;       // valid until the next encoder_finish
    size_t size;
    int qp, saving;
    const uint8_t *recon;      // 1920x1088 luma, then 960x544 Cb and Cr, or NULL
    double gpu_ms[END + 1];    // by stage, then total
    double gpu_done_ms, coded_ms;
};

// Optional live destination. Each worker owns a disjoint output range.
// The sender can read a range as soon as its bit is published.
struct slice_batch {
    uint8_t *data;
    size_t sizes[SLICES];
    unsigned ready;
    sem_t available;
};

static struct {
    struct slot slots[SLOTS];
    struct image quarter[2], eighth[2], sixteenth[2], ref_luma[2], ref_chroma[2];
    struct pipeline pipelines[END];
    // Cheaper versions of smooth.comp, used when the GPU falls behind: saving 1 skips
    // its refinement (about 0.1 dB), 2 also half of its candidates (0.2 dB more).
    struct pipeline cheap_smooth[2];
    int saving, forced_saving;
    double gpu_average, budget_scale;
    bool copy, recon;
    bool stage_times;  // timestamp every stage, not only the whole picture
    int threads;
    // Slices are handed to the finishing thread and its helpers through a counter.
    struct picture current;
    struct slice_state *states;
    uint8_t *slice_out[SLICES], *access_unit;
    size_t slice_size[SLICES];
    struct slice_batch *batch;
    int next_slice;
    sem_t start, done;
} enc;

// Specialization constants, in shader order. Change them with --search NAME=VALUE.
static struct { const char *name; int32_t value; } settings[] = {
#define WIDE_OPTIONS 0, 3
    {"wide.x", 14}, {"wide.y", 6}, {"wide.cost", 1},
#define COARSE_OPTIONS 3, 2
    {"range", 3}, {"wide.range", 3},
#define SEARCH_OPTIONS 5, 6
    {"one", 1}, {"neighbours", 0}, {"two", 1}, {"half", 1}, {"half_pixels", 2}, {"centred", 1},
#define SMOOTH_OPTIONS 11, 8
    {"s1.bits", 1}, {"s1.refine", 1}, {"s1.final", 0}, {"s1.intra_bits", 0}, {"s1.passes", 8}, {"s1.half", 1}, {"s1.gathers", 2}, {"s1.candidates", 8},
#define SMOOTH2_OPTIONS 19, 8
    // Lower values of s2.bits let vectors follow coding noise, so still texture flickers.
    {"s2.bits", 6}, {"s2.refine", 1}, {"s2.final", 1}, {"s2.intra_bits", 12}, {"s2.passes", 8}, {"s2.half", 1}, {"s2.gathers", 2}, {"s2.candidates", 8},
#define CODE_OPTIONS 27, 2
    {"decimate", 1}, {"passes", 8},
#define SMOOTH_ONCE 29
    {"once", 1},  // skip the first smooth.comp pass
};

static int32_t *option(const char *name)
{
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i)
        if (!strcmp(settings[i].name, name))
            return &settings[i].value;
    fprintf(stderr, "Unknown encoder setting %s\n", name);
    exit(2);
}

static void set_option(const char *name, int value) { *option(name) = value; }

static void set_half(int on)
{
    set_option("half", on);
    set_option("s1.half", on);
    set_option("s2.half", on);
}

static struct pipeline make_tuned(const char *directory, const char *shader, const int *types, uint32_t count, int first, int options)
{
    int32_t values[8];
    for (int i = 0; i < options; ++i)
        values[i] = settings[first + i].value;
    return make_pipeline(directory, shader, types, count, values, (uint32_t)options);
}

static void code_slices(void)
{
    struct slice_batch *batch = enc.batch;
    for (int i; (i = __atomic_fetch_add(&enc.next_slice, 1, __ATOMIC_ACQ_REL)) < SLICES;) {
        uint8_t *out = batch ? batch->data + i * (ACCESS_UNIT / SLICES) : enc.slice_out[i];
        size_t size = write_slice(&enc.current, i * MB_H / SLICES, (i + 1) * MB_H / SLICES, &enc.states[i], out);
        enc.slice_size[i] = size;
        if (batch) {
            batch->sizes[i] = size;
            __atomic_fetch_or(&batch->ready, 1u << i, __ATOMIC_RELEASE);
            sem_post(&batch->available);
        }
    }
}

static void *slice_helper(void *unused)
{
    (void)unused;
    for (;;) {
        while (sem_wait(&enc.start)) {}
        code_slices();
        sem_post(&enc.done);
    }
    return NULL;
}

// copy uploads through a staging buffer instead of a dma-buf. recon reads back
// reference pictures. directory holds the shaders; NULL uses built-in ones.
static void encoder_open(const char *directory, int threads, bool copy, bool recon, int fps)
{
    // The measured busy/easy limits are for a 60 Hz input.
    enc.budget_scale = 60.0 / fps;
    enc.copy = copy;
    enc.recon = recon;
    enc.threads = threads;
    open_device(!copy);
    const VkFormat R8 = VK_FORMAT_R8_UNORM, RG8 = VK_FORMAT_R8G8_UNORM;
    const VkImageUsageFlags both = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    const VkImageUsageFlags from_copy = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkImageUsageFlags ref_usage = VK_IMAGE_USAGE_SAMPLED_BIT | (recon ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    for (int i = 0; i < 2; ++i) {
        enc.quarter[i] = make_image(W / 4, H / 4, R8, both, false);
        enc.eighth[i] = make_image(W / 8, H / 8, R8, both, false);
        enc.sixteenth[i] = make_image(W / 16, PH / 16, R8, both, false);
        enc.ref_luma[i] = make_image(W, PH, R8, ref_usage, true);
        enc.ref_chroma[i] = make_image(W / 2, PH, R8, ref_usage, true);
    }
    for (int i = 0; i < SLOTS; ++i) {
        struct slot *s = &enc.slots[i];
        if (copy) {
            s->staging = make_buffer(FRAME, &s->staging_map);
            s->luma = make_image(W, H, R8, from_copy, false);
            s->chroma = make_image(W / 2, H / 2, RG8, from_copy, false);
        } else {
            s->luma = import_plane(W, H, R8, &s->fd[0], &s->planes[0]);
            s->chroma = import_plane(W / 2, H / 2, RG8, &s->fd[1], &s->planes[1]);
        }
        // The CPU reads these. Uncached memory made entropy coding eight times slower.
        s->vectors = make_output(MACROBLOCKS * 4, &s->vectors_map, &s->output[0]);
        s->levels = make_output(LEVELS, &s->levels_map, &s->output[1]);
        s->masks = make_output(MACROBLOCKS * 6, &s->masks_map, &s->output[2]);
        if (recon)
            s->readback = make_output(W * PH * 3 / 2, &s->readback_map, &s->output[3]);
        sem_init(&s->ready, 0, 0);
        sem_init(&s->empty, 0, 1);
    }
    const int pyramid_types[] = {SAMPLED, IMAGE, IMAGE, IMAGE};
    const int wide_types[] = {SAMPLED, SAMPLED, BUFFER};
    const int coarse_types[] = {SAMPLED, SAMPLED, BUFFER, BUFFER};
    const int motion_types[] = {SAMPLED, SAMPLED, SAMPLED, SAMPLED, BUFFER, BUFFER};
    const int smooth_types[] = {SAMPLED, SAMPLED, BUFFER, BUFFER};
    const int intra_types[] = {SAMPLED, SAMPLED, BUFFER, BUFFER, BUFFER, BUFFER, BUFFER};
    const int code_types[] = {SAMPLED, SAMPLED, BUFFER, BUFFER, BUFFER, BUFFER};
    enc.pipelines[PYRAMID] = make_pipeline(directory, "pyramid", pyramid_types, 4, NULL, 0);
    enc.pipelines[WIDE] = make_tuned(directory, "wide", wide_types, 3, WIDE_OPTIONS);
    enc.pipelines[COARSE] = make_tuned(directory, "coarse", coarse_types, 4, COARSE_OPTIONS);
    enc.pipelines[MOTION] = make_tuned(directory, "search", motion_types, 6, SEARCH_OPTIONS);
    enc.pipelines[SMOOTH] = make_tuned(directory, "smooth", smooth_types, 4, SMOOTH_OPTIONS);
    enc.pipelines[SMOOTH2] = make_tuned(directory, "smooth", smooth_types, 4, SMOOTH2_OPTIONS);
    const int refine = *option("s2.refine"), candidates = *option("s2.candidates");
    set_option("s2.refine", 0);
    enc.cheap_smooth[0] = make_tuned(directory, "smooth", smooth_types, 4, SMOOTH2_OPTIONS);
    set_option("s2.candidates", 4);
    enc.cheap_smooth[1] = make_tuned(directory, "smooth", smooth_types, 4, SMOOTH2_OPTIONS);
    set_option("s2.refine", refine);
    set_option("s2.candidates", candidates);
    enc.pipelines[LUMA] = make_tuned(directory, "h264-luma", code_types, 6, CODE_OPTIONS);
    enc.pipelines[CHROMA] = make_tuned(directory, "h264-chroma", code_types, 6, CODE_OPTIONS);
    enc.pipelines[INTRA16] = make_tuned(directory, "h264-intra", intra_types, 7, CODE_OPTIONS);
    void *unused;
    const VkBuffer coarse = make_buffer(COARSE_W * COARSE_H * 4, &unused), found = make_buffer(MACROBLOCKS * 4, &unused);
    const VkBuffer better = make_buffer(MACROBLOCKS * 4, &unused), wide = make_buffer(WIDE_W * WIDE_H * 4, &unused);
    VkCommandPool pool;
    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "vkCreateCommandPool");
    for (int k = 0; k < SLOTS; ++k) {
        struct slot *s = &enc.slots[k];
        for (int i = 0; i < 2; ++i) {  // i is the picture being made, p the one before
            const int p = !i;
            VkDescriptorSet *sets = s->sets[i];
            sets[PYRAMID] = make_set(enc.pipelines[PYRAMID], pyramid_types, (union resource[]){{.view = s->luma.view},
                {.view = enc.quarter[i].view}, {.view = enc.eighth[i].view}, {.view = enc.sixteenth[i].view}}, 4);
            sets[WIDE] = make_set(enc.pipelines[WIDE], wide_types, (union resource[]){{.view = enc.sixteenth[i].view},
                {.view = enc.sixteenth[p].view}, {.buffer = wide}}, 3);
            sets[COARSE] = make_set(enc.pipelines[COARSE], coarse_types, (union resource[]){{.view = enc.eighth[i].view},
                {.view = enc.eighth[p].view}, {.buffer = coarse}, {.buffer = wide}}, 4);
            sets[MOTION] = make_set(enc.pipelines[MOTION], motion_types, (union resource[]){{.view = enc.quarter[i].view},
                {.view = enc.quarter[p].view}, {.view = s->luma.view}, {.view = enc.ref_luma[p].view}, {.buffer = coarse},
                {.buffer = found}}, 6);
            sets[SMOOTH] = make_set(enc.pipelines[SMOOTH], smooth_types, (union resource[]){{.view = s->luma.view},
                {.view = enc.ref_luma[p].view}, {.buffer = found}, {.buffer = better}}, 4);
            sets[SMOOTH2] = make_set(enc.pipelines[SMOOTH2], smooth_types, (union resource[]){{.view = s->luma.view},
                {.view = enc.ref_luma[p].view}, {.buffer = settings[SMOOTH_ONCE].value ? found : better},
                {.buffer = s->vectors}}, 4);
            sets[LUMA] = make_set(enc.pipelines[LUMA], code_types, (union resource[]){{.view = s->luma.view},
                {.view = enc.ref_luma[p].view}, {.buffer = s->vectors}, {.buffer = enc.ref_luma[i].alias},
                {.buffer = s->levels}, {.buffer = s->masks}}, 6);
            sets[CHROMA] = make_set(enc.pipelines[CHROMA], code_types, (union resource[]){{.view = s->chroma.view},
                {.view = enc.ref_chroma[p].view}, {.buffer = s->vectors}, {.buffer = enc.ref_chroma[i].alias},
                {.buffer = s->levels}, {.buffer = s->masks}}, 6);
            sets[INTRA16] = make_set(enc.pipelines[INTRA16], intra_types, (union resource[]){{.view = s->luma.view},
                {.view = s->chroma.view}, {.buffer = s->vectors}, {.buffer = enc.ref_luma[i].alias}, {.buffer = s->levels},
                {.buffer = s->masks}, {.buffer = enc.ref_chroma[i].alias}}, 7);
        }
        const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        check(vkAllocateCommandBuffers(device, &commands, &s->commands), "vkAllocateCommandBuffers");
        const VkQueryPoolCreateInfo queries = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = END + 1};
        check(vkCreateQueryPool(device, &queries, NULL, &s->queries), "vkCreateQueryPool");
        const VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(vkCreateFence(device, &fence, NULL, &s->fence), "vkCreateFence");
    }
    enc.states = calloc(SLICES, sizeof(*enc.states));
    enc.access_unit = malloc(ACCESS_UNIT);
    for (int i = 0; i < SLICES; ++i)
        enc.slice_out[i] = malloc(ACCESS_UNIT / SLICES);
    sem_init(&enc.start, 0, 0);
    sem_init(&enc.done, 0, 0);
    for (int i = 1; i < threads; ++i) {
        pthread_t thread;
        pthread_create(&thread, NULL, slice_helper, NULL);
    }
}

// Waits until picture n has somewhere to go.
static void encoder_begin(int n) { while (sem_wait(&enc.slots[n % SLOTS].empty)) {} }

static void encoder_load(int n, const uint8_t *nv12)
{
    struct slot *s = &enc.slots[n % SLOTS];
    if (enc.copy) {
        memcpy(s->staging_map, nv12, FRAME);
        return;
    }
    for (int i = 0; i < 2; ++i) {
        struct buffer_sync sync = {SYNC_WRITE | SYNC_START};
        ioctl(s->fd[i], BUFFER_SYNC, &sync);
        memcpy(s->planes[i], nv12 + (i ? W * H : 0), i ? W * H / 2 : W * H);
        sync.flags = SYNC_WRITE | SYNC_END;
        ioctl(s->fd[i], BUFFER_SYNC, &sync);
    }
}

// Between compute stages: Arm advises against ALL_COMMANDS barriers, which drain the
// whole pipeline. Shader writes become visible to the next dispatch's reads and writes.
static void compute_barrier(VkCommandBuffer c)
{
    const VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}

// After the last stage: the CPU reads vectors, levels and masks; recon copies the reference.
static void to_host(VkCommandBuffer c)
{
    const VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &b, 0, NULL, 0, NULL);
}

// refresh_row is a macroblock row to code without motion, or -1. Cycling from 0
// to MB_H - 1 removes decoding errors left by a lost picture.
static void encoder_submit(int n, int qp, int refresh_row)
{
    static const uint32_t groups[END][2] = {[PYRAMID] = {W / 64, (2 * MB_H + 7) / 8}, [WIDE] = {(WIDE_W + 3) / 4, (WIDE_H + 3) / 4},
                                            [COARSE] = {(COARSE_W + 3) / 4, (COARSE_H + 3) / 4},
                                            [MOTION] = {MB_W, MB_H}, [SMOOTH] = {MB_W, MB_H},
                                            [SMOOTH2] = {MB_W, MB_H}, [LUMA] = {MB_W, MB_H},
                                            [CHROMA] = {MB_W / 2, MB_H}, [INTRA16] = {0, MB_H}};
    static const int forward[6][3] = {{13107, 5243, 8066}, {11916, 4660, 7490}, {10082, 4194, 6554},
                                      {9362, 3647, 5825}, {8192, 3355, 5243}, {7282, 2893, 4559}};
    static const int inverse[6][3] = {{10, 16, 13}, {11, 18, 14}, {13, 20, 16}, {14, 23, 18}, {16, 25, 20}, {18, 29, 23}};
    static const uint8_t chroma_qp[] = {29, 30, 31, 32, 32, 33, 34, 34, 35, 35, 36, 36, 37};  // from QP 30
    struct slot *s = &enc.slots[n % SLOTS];
    s->qp = qp;
    const int saving = enc.forced_saving ? enc.forced_saving - 1 : __atomic_load_n(&enc.saving, __ATOMIC_RELAXED);
    VkCommandBuffer c = s->commands;
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(vkBeginCommandBuffer(c, &begin), "vkBeginCommandBuffer");
    vkCmdResetQueryPool(c, s->queries, 0, END + 1);
    for (int i = 0; i < SLOTS && !n; ++i) {
        const VkImageLayout initial = enc.copy ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_PREINITIALIZED;
        to_general(c, enc.slots[i].luma.image, initial);
        to_general(c, enc.slots[i].chroma.image, initial);
    }
    for (int i = 0; i < 2 && !n; ++i) {
        const VkImage fresh[] = {enc.quarter[i].image, enc.eighth[i].image, enc.sixteenth[i].image, enc.ref_luma[i].image,
                                 enc.ref_chroma[i].image};
        for (int k = 0; k < 5; ++k)
            to_general(c, fresh[k], VK_IMAGE_LAYOUT_UNDEFINED);
    }
    barrier(c);  // also orders this picture after the previous one
    vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->queries, 0);
    if (enc.copy) {
        const VkBufferImageCopy y = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
        const VkBufferImageCopy uv = {.bufferOffset = W * H, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {W / 2, H / 2, 1}};
        vkCmdCopyBufferToImage(c, s->staging, s->luma.image, VK_IMAGE_LAYOUT_GENERAL, 1, &y);
        vkCmdCopyBufferToImage(c, s->staging, s->chroma.image, VK_IMAGE_LAYOUT_GENERAL, 1, &uv);
        barrier(c);
    }
    if (enc.stage_times)
        vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->queries, 1);
    for (int stage = PYRAMID; stage < END; ++stage) {
        struct {
            int32_t first, q, pitch, base;
            struct { float scale[4]; int32_t dequant[4]; } plane[2];
        } constants = {.first = !n, .q = qp};
        for (int k = 0; k < 2; ++k) {
            const int plane_qp = (stage == CHROMA || k) && qp >= 30 ? chroma_qp[qp - 30] : qp;
            for (int i = 0; i < 3; ++i) {
                constants.plane[k].scale[i] = (float)forward[plane_qp % 6][i] / (float)(1 << (15 + plane_qp / 6));
                constants.plane[k].dequant[i] = inverse[plane_qp % 6][i] << (plane_qp / 6);
            }
        }
        constants.pitch = stage == CHROMA ? enc.ref_chroma[0].pitch : enc.ref_luma[0].pitch;
        constants.base = stage == CHROMA || stage == INTRA16 ? W * PH / 16 : stage >= MOTION && stage <= SMOOTH2 ? refresh_row + 1 : 0;
        const struct pipeline *used = stage == SMOOTH2 && saving > 0 ? &enc.cheap_smooth[saving - 1] : &enc.pipelines[stage];
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, used->pipeline);
        vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, enc.pipelines[stage].layout, 0, 1, &s->sets[n & 1][stage], 0, NULL);
        const int passes = *option("passes");
        // Macroblocks in intra pass 0 have no finished neighbours and never use it.
        const bool skip = stage == SMOOTH && settings[SMOOTH_ONCE].value;
        for (int k = stage == INTRA16 || skip ? 1 : 0; k < (stage == INTRA16 ? passes : 1); ++k) {
            if (stage == INTRA16) {
                constants.first = k;
                constants.q = enc.ref_chroma[0].pitch;
            }
            vkCmdPushConstants(c, enc.pipelines[stage].layout, shader_stages, 0, sizeof(constants), &constants);
            vkCmdDispatch(c, stage == INTRA16 ? (uint32_t)((MB_W + passes - 1) / passes) : groups[stage][0], groups[stage][1], 1);
            // Chroma does not depend on luma, and the last pass is followed by to_host.
            const bool last = stage == INTRA16 && k + 1 == passes;
            if (stage != LUMA && !last)
                compute_barrier(c);
        }
        if (enc.stage_times || stage + 1 == END)
            vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s->queries, (uint32_t)stage + 1);
    }
    to_host(c);
    if (enc.recon) {
        const VkBufferImageCopy y = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, PH, 1}};
        const VkBufferImageCopy uv = {.bufferOffset = W * PH, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {W / 2, PH, 1}};
        vkCmdCopyImageToBuffer(c, enc.ref_luma[n & 1].image, VK_IMAGE_LAYOUT_GENERAL, s->readback, 1, &y);
        vkCmdCopyImageToBuffer(c, enc.ref_chroma[n & 1].image, VK_IMAGE_LAYOUT_GENERAL, s->readback, 1, &uv);
        barrier(c);
    }
    check(vkEndCommandBuffer(c), "vkEndCommandBuffer");
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
    check(vkQueueSubmit(queue, 1, &submit, s->fence), "vkQueueSubmit");
    sem_post(&s->ready);
}

// Caller has consumed ready. Once the fence signals, capture may refill
// the input planes. The output buffers remain owned until CAVLC completes.
static double encoder_wait_gpu(int n)
{
    struct slot *s = &enc.slots[n % SLOTS];
    check(vkWaitForFences(device, 1, &s->fence, VK_TRUE, 2000000000ull), "GPU frame");
    return now_ms();
}

// With recon enabled call encoder_release after reading the reconstruction.
static struct encoded encoder_finish(int n, double gpu_done_ms)
{
    struct slot *s = &enc.slots[n % SLOTS];
    struct encoded e = {.data = enc.batch ? NULL : enc.access_unit, .gpu_done_ms = gpu_done_ms};
    check(vkResetFences(device, 1, &s->fence), "vkResetFences");
    uint64_t t[END + 1] = {0};
    const VkQueryResultFlags wait = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT;
    if (enc.stage_times) {
        check(vkGetQueryPoolResults(device, s->queries, 0, END + 1, sizeof(t), t, 8, wait), "vkGetQueryPoolResults");
        for (int i = 0; i < END; ++i)
            e.gpu_ms[i] = (double)(t[i + 1] - t[i]) * properties.limits.timestampPeriod / 1e6;
    } else {  // only the first and last were written
        check(vkGetQueryPoolResults(device, s->queries, 0, 1, 8, t, 8, wait), "vkGetQueryPoolResults");
        check(vkGetQueryPoolResults(device, s->queries, END, 1, 8, t + END, 8, wait), "vkGetQueryPoolResults");
    }
    e.gpu_ms[END] = (double)(t[END] - t[0]) * properties.limits.timestampPeriod / 1e6;
    // Each saving should be worth less than the gap between these limits, or the
    // level would alternate.
    enc.gpu_average += (e.gpu_ms[END] - enc.gpu_average) / 4;
    if (n % 4 == 3 && enc.saving < 2 && enc.gpu_average > GPU_BUSY_MS * enc.budget_scale)
        __atomic_store_n(&enc.saving, enc.saving + 1, __ATOMIC_RELAXED);
    else if (n % 32 == 31 && enc.saving > 0 && enc.gpu_average < GPU_EASY_MS * enc.budget_scale)
        __atomic_store_n(&enc.saving, enc.saving - 1, __ATOMIC_RELAXED);
    e.saving = enc.saving;
    invalidate(s->output, enc.recon ? 4 : 3);
    e.qp = s->qp;
    enc.current = (struct picture){s->vectors_map, s->masks_map, s->levels_map, n + 1, s->qp};
    __atomic_store_n(&enc.next_slice, 0, __ATOMIC_RELEASE);
    for (int i = 1; i < enc.threads; ++i)
        sem_post(&enc.start);
    code_slices();
    for (int i = 1; i < enc.threads; ++i)
        while (sem_wait(&enc.done)) {}
    for (int i = 0; i < SLICES; ++i) {
        if (!enc.batch)
            memcpy(enc.access_unit + e.size, enc.slice_out[i], enc.slice_size[i]);
        e.size += enc.slice_size[i];
    }
    e.coded_ms = now_ms();
    if (enc.recon)
        e.recon = s->readback_map;
    else
        sem_post(&s->empty);
    return e;
}

static inline void encoder_release(int n) { sem_post(&enc.slots[n % SLOTS].empty); }

// Raises QP as output runs ahead of the target. It reacts after the fact, so a
// scene cut can still produce one large picture.
struct rate_control { double target, debt; int floor; };

static struct rate_control rate_open(double mbps, int fps, int floor)
{
    struct rate_control r = {.target = mbps * 1e6 / 8 / fps, .floor = floor};
    r.debt = 8 * r.target;  // start coarse, since the first picture has no reference
    return r;
}

static inline int rate_qp(const struct rate_control *r)
{
    if (r->target <= 0)
        return r->floor;
    const int qp = r->floor + (int)(3 * __builtin_log2(1 + r->debt / r->target) + 0.5);
    return qp > MAX_QP ? MAX_QP : qp;
}

static inline void rate_update(struct rate_control *r, size_t size)
{
    r->debt += (double)size - r->target;
    if (r->debt < 0)
        r->debt = 0;
}

// Latency cap for live sending. The CPU entropy stage and the paced send both
// take time in proportion to a picture's size, so a busy scene at a high
// bitrate queues pictures and adds latency (on the B5 at 60 Mbps, 125 KB
// pictures took about 12 ms to code and 13 ms to send). This caps each picture
// at the size that the two stages handle within budget_ms, and predicts the
// QP for that size from recent pictures: size roughly halves every 6 QP.
struct latency_cap {
    double budget_ms, wire_ms_per_byte, entropy_ms_per_byte, complexity;
    bool known;
};

static inline struct latency_cap latency_open(double budget_ms, double wire_ms_per_byte)
{
    // About 0.09 ms per KB on the B5 with three CAVLC threads, until measured.
    return (struct latency_cap){.budget_ms = budget_ms, .wire_ms_per_byte = wire_ms_per_byte,
                                .entropy_ms_per_byte = 0.09 / 1024};
}

static inline double latency_bytes(const struct latency_cap *l)
{
    return l->budget_ms / (l->wire_ms_per_byte + l->entropy_ms_per_byte);
}

static inline void latency_update(struct latency_cap *l, size_t size, int qp, double entropy_ms)
{
    if (l->budget_ms <= 0 || size < 1024)
        return;
    // Small pictures are dominated by fixed costs, so measure on larger ones.
    if (size >= 16384 && entropy_ms > 0)
        l->entropy_ms_per_byte += 0.2 * (entropy_ms / (double)size - l->entropy_ms_per_byte);
    // Follow harder pictures at once and easier ones slowly: a QP chosen
    // from a few easy pictures made the next busy one several times too big.
    const double complexity = __builtin_log2((double)size) + qp / 6.0;
    const double weight = complexity > l->complexity ? 0.8 : 0.1;
    l->complexity = l->known ? l->complexity + weight * (complexity - l->complexity) : complexity;
    l->known = true;
}

// The lowest QP expected to keep the next picture within the cap.
static inline int latency_qp(const struct latency_cap *l)
{
    if (l->budget_ms <= 0 || !l->known)
        return MIN_QP;
    const double qp = 6 * (l->complexity - __builtin_log2(latency_bytes(l)));
    return qp >= MAX_QP ? MAX_QP : qp <= MIN_QP ? MIN_QP : (int)__builtin_ceil(qp);
}
