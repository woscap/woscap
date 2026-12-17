// GPU stage timings for an MPEG-2 style encoder on saved 1080p NV12 frames.
// gpu-bench INPUT.nv12 SHADER_DIR [--frames N] [--q QSCALE] [--dmabuf] [--linear]
//           [--coarse N] [--middle N] [--no-half] [--check] [--work MASK] [--probe]
//           [--mode dct8|compute4|fragment4] [--qp QP] [--no-afbc]
// --mode selects 8x8 compute (default), or the 4x4 transform in block4.glsl.
// --linear and --work apply to dct8 only; compute4 always uses a linear reference.
// --no-afbc disables compression of the fragment4 reference, for comparison.
// --work switches off parts of encode.comp to time them; its output is then wrong.
// --probe reports raw GPU rates and exits.
// --dmabuf imports the input from /dev/dma_heap/system instead of copying it.
// --linear writes the reference as a buffer aliased by a linear image.
// QSCALE is at least 9, so an intra DC level fits in 8 bits.
// --check reads each reconstruction back and reports PSNR (slow).
// The program exits if one frame takes more than two seconds.
#define _GNU_SOURCE
#include "vk-common.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { STAGE_INPUT, STAGE_PYRAMID, STAGE_MOTION, STAGE_LUMA, STAGE_LUMA_RECON, STAGE_CHROMA,
       STAGE_CHROMA_RECON, STAGES };
static const char *const stage_names[STAGES] = {"input", "pyramid", "motion", "luma", "luma rebuild", "chroma",
                                                 "chroma rebuild"};

static int compare(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void report(const char *name, double *samples, int count)
{
    double sum = 0;
    for (int i = 0; i < count; ++i)
        sum += samples[i];
    qsort(samples, (size_t)count, sizeof(double), compare);
    printf("%-14s mean %6.2f  p50 %6.2f  p95 %6.2f  max %6.2f ms\n", name, sum / count, samples[(count - 1) / 2],
           samples[(count - 1) * 95 / 100], samples[count - 1]);
}

static int golomb(unsigned v)
{
    int n = 0;
    for (++v; v > 1; v >>= 1)
        ++n;
    return 2 * n + 1;
}

// Rough size of a block: Golomb codes for each run and level, in zigzag order.
static int block_bits(const int8_t *levels)
{
    static const uint8_t zigzag[64] = {0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,
        21,28,35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63};
    int bits = 2, run = 0;
    for (int i = 0; i < 64; ++i) {
        const int v = levels[zigzag[i]];
        if (!v) {
            ++run;
            continue;
        }
        bits += golomb((unsigned)run) + golomb((unsigned)abs(v) - 1) + 1;
        run = 0;
    }
    return bits;
}

static int block4_bits(const int8_t *levels)
{
    // Levels are stored by horizontal, then vertical frequency.
    static const uint8_t zigzag[16] = {0, 4, 1, 2, 5, 8, 12, 9, 6, 3, 7, 10, 13, 14, 11, 15};
    int bits = 2, run = 0;
    for (int i = 0; i < 16; ++i) {
        const int v = levels[zigzag[i]];
        if (!v) {
            ++run;
            continue;
        }
        bits += golomb((unsigned)run) + golomb((unsigned)abs(v) - 1) + 1;
        run = 0;
    }
    return bits;
}

int main(int argc, char **argv)
{
    int frames = 60, q = 10, coarse = 4, middle = 2, half = 1, work = 63, qp = 24;
    enum { DCT8, COMPUTE4, FRAGMENT4 } mode = DCT8;
    bool dmabuf = false, linear = false, verify = false, probe = false, afbc = true;
    if (argc < 3)
        return 2;
    for (int i = 3; i < argc; ++i) {
        const char *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(argv[i], "--frames")) { frames = atoi(v); ++i; }
        else if (!strcmp(argv[i], "--q")) { q = atoi(v); ++i; }
        else if (!strcmp(argv[i], "--coarse")) { coarse = atoi(v); ++i; }
        else if (!strcmp(argv[i], "--middle")) { middle = atoi(v); ++i; }
        else if (!strcmp(argv[i], "--work")) { work = atoi(v); ++i; }
        else if (!strcmp(argv[i], "--qp")) { qp = atoi(v); ++i; }
        else if (!strcmp(argv[i], "--no-afbc")) afbc = false;
        else if (!strcmp(argv[i], "--mode")) {
            if (!strcmp(v, "compute4")) mode = COMPUTE4;
            else if (!strcmp(v, "fragment4")) mode = FRAGMENT4;
            else if (strcmp(v, "dct8")) return 2;
            ++i;
        }
        else if (!strcmp(argv[i], "--probe")) probe = true;
        else if (!strcmp(argv[i], "--no-half")) half = 0;
        else if (!strcmp(argv[i], "--dmabuf")) dmabuf = true;
        else if (!strcmp(argv[i], "--linear")) linear = true;
        else if (!strcmp(argv[i], "--check")) verify = true;
        else return 2;
    }
    if (frames < 3 || frames > 2000 || q < 9 || q > 112 || qp < 20 || qp > 51 || coarse < 0 || coarse > 8 || middle < 0 || middle > 4)
        return 2;
    if (mode != DCT8)
        linear = mode == COMPUTE4;
    const int input_fd = open(argv[1], O_RDONLY);
    struct stat info;
    if (input_fd < 0 || fstat(input_fd, &info) || info.st_size < FRAME)
        return 1;
    const int count = (int)(info.st_size / FRAME);
    const uint8_t *input = mmap(NULL, (size_t)count * FRAME, PROT_READ, MAP_PRIVATE | MAP_POPULATE, input_fd, 0);
    if (input == MAP_FAILED)
        return 1;

    open_device(dmabuf);
    printf("device=%s timestamp=%.3fns %s %s coarse=%d middle=%d half=%d q=%d\n", properties.deviceName,
           properties.limits.timestampPeriod, dmabuf ? "dmabuf" : "copy", linear ? "linear-ref" : "image-ref",
           coarse, middle, half, q);

    const VkFormat R8 = VK_FORMAT_R8_UNORM, RG8 = VK_FORMAT_R8G8_UNORM;
    const VkImageUsageFlags both = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    int plane_fd[2] = {-1, -1};
    uint8_t *plane_map[2] = {NULL, NULL};
    void *staging_map = NULL;
    VkBuffer staging = VK_NULL_HANDLE;
    struct image luma, chroma;
    if (dmabuf) {
        luma = import_plane(W, H, R8, &plane_fd[0], &plane_map[0]);
        chroma = import_plane(W / 2, H / 2, RG8, &plane_fd[1], &plane_map[1]);
    } else {
        staging = make_buffer(FRAME, &staging_map);
        luma = make_image(W, H, R8, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false);
        chroma = make_image(W / 2, H / 2, RG8, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false);
    }
    const VkImageUsageFlags ref_usage = linear ? VK_IMAGE_USAGE_SAMPLED_BIT | (verify ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0)
                                               : both | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    struct image quarter[2], eighth[2], sixteenth[2], ref_luma[2], ref_chroma[2];
    for (int i = 0; i < 2; ++i) {
        quarter[i] = make_image(W / 4, H / 4, R8, both, false);
        eighth[i] = make_image(W / 8, H / 8, R8, both, false);
        sixteenth[i] = make_image(W / 16, PH / 16, R8, both, false);
        if (mode == FRAGMENT4) {
            ref_luma[i] = make_target(W, PH, R8, false, afbc, verify);
            ref_chroma[i] = make_target(W / 2, PH / 2, RG8, false, afbc, false);
        } else {
            ref_luma[i] = make_image(W, PH, R8, ref_usage, linear);
            ref_chroma[i] = mode == COMPUTE4 ? make_image(W / 2, PH / 2, RG8, ref_usage, true)
                                             : make_image(W / 2, PH, R8, ref_usage, linear);
        }
    }
    const VkFormat LEVELS = VK_FORMAT_R32G32B32A32_UINT;
    struct image level_targets[3] = {0};
    if (mode == FRAGMENT4) {
        level_targets[0] = make_target(W / 4, PH / 4, LEVELS, true, false, false);
        level_targets[1] = make_target(W / 8, PH / 8, LEVELS, true, false, false);
        level_targets[2] = make_target(W / 8, PH / 8, LEVELS, true, false, false);
        printf("reference compression: luma=%s chroma=%s\n", compression(ref_luma[0].image), compression(ref_chroma[0].image));
    }
    const struct image dummy_image = make_image(8, 8, R8, both, false);
    const VkBuffer dummy_buffer = make_buffer(64, NULL);
    void *vectors_map, *levels_map, *coded_map, *readback_map = NULL;
    const VkBuffer vectors = make_buffer(MACROBLOCKS * 4, &vectors_map);
    const VkBuffer levels = make_buffer(BLOCKS * 64, &levels_map);
    const VkBuffer coded = make_buffer(BLOCKS * 4, &coded_map);
    const VkBuffer readback = verify ? make_buffer(W * PH, &readback_map) : VK_NULL_HANDLE;

    const int pyramid_types[] = {SAMPLED, IMAGE, IMAGE, IMAGE};
    const int motion_types[] = {SAMPLED, SAMPLED, SAMPLED, SAMPLED, SAMPLED, SAMPLED, BUFFER};
    const int encode_types[] = {SAMPLED, SAMPLED, IMAGE, BUFFER, BUFFER, BUFFER, BUFFER};
    const int32_t motion_constants[] = {coarse, middle, half};
    const int32_t luma_constants[] = {0, linear, work}, chroma_constants[] = {1, linear, work};
    const double compile = now_ms();
    const struct pipeline pyramid = make_pipeline(argv[2], "pyramid", pyramid_types, 4, NULL, 0);
    const struct pipeline motion = make_pipeline(argv[2], "motion", motion_types, 7, motion_constants, 3);
    const int compute4_types[] = {SAMPLED, SAMPLED, BUFFER, BUFFER, BUFFER};
    const int levels_types[] = {SAMPLED, SAMPLED, BUFFER};
    const int rebuild_types[] = {SAMPLED, SAMPLED, BUFFER, SAMPLED, SAMPLED};
    const VkExtent2D luma_blocks = {W / 4, PH / 4}, chroma_blocks = {W / 8, PH / 8};
    const VkExtent2D luma_size = {W, PH}, chroma_size = {W / 2, PH / 2};
    struct pipeline pipelines[STAGES] = {[STAGE_PYRAMID] = pyramid, [STAGE_MOTION] = motion};
    if (mode == DCT8) {
        pipelines[STAGE_LUMA] = make_pipeline(argv[2], "encode", encode_types, 7, luma_constants, 3);
        pipelines[STAGE_CHROMA] = make_pipeline(argv[2], "encode", encode_types, 7, chroma_constants, 3);
    } else if (mode == COMPUTE4) {
        pipelines[STAGE_LUMA] = make_pipeline(argv[2], "compute4-luma", compute4_types, 5, NULL, 0);
        pipelines[STAGE_CHROMA] = make_pipeline(argv[2], "compute4-chroma", compute4_types, 5, NULL, 0);
    } else {
        pipelines[STAGE_LUMA] = make_draw(argv[2], "levels4-luma", levels_types, 3, LEVELS, 1, luma_blocks);
        pipelines[STAGE_LUMA_RECON] = make_draw(argv[2], "rebuild4-luma", rebuild_types, 5, R8, 1, luma_size);
        pipelines[STAGE_CHROMA] = make_draw(argv[2], "levels4-chroma", levels_types, 3, LEVELS, 2, chroma_blocks);
        pipelines[STAGE_CHROMA_RECON] = make_draw(argv[2], "rebuild4-chroma", rebuild_types, 5, RG8, 1, chroma_size);
    }
    printf("pipelines compiled in %.0f ms\n", now_ms() - compile);
    VkDescriptorSet sets[2][STAGES] = {0};
    for (int i = 0; i < 2; ++i) {
        const int p = !i;
        sets[i][STAGE_PYRAMID] = make_set(pyramid, pyramid_types, (union resource[]){{.view = luma.view},
            {.view = quarter[i].view}, {.view = eighth[i].view}, {.view = sixteenth[i].view}}, 4);
        sets[i][STAGE_MOTION] = make_set(motion, motion_types, (union resource[]){{.view = eighth[i].view},
            {.view = eighth[p].view}, {.view = quarter[i].view}, {.view = quarter[p].view}, {.view = luma.view},
            {.view = ref_luma[p].view}, {.buffer = vectors}}, 7);
        for (int k = 0; k < 2; ++k) {
            const int stage = k ? STAGE_CHROMA : STAGE_LUMA;
            const VkImageView source_view = k ? chroma.view : luma.view;
            const struct image *ref = k ? ref_chroma : ref_luma;
            if (mode == DCT8)
                sets[i][stage] = make_set(pipelines[stage], encode_types, (union resource[]){{.view = source_view},
                    {.view = ref[p].view}, {.view = linear ? dummy_image.view : ref[i].view},
                    {.buffer = linear ? ref[i].alias : dummy_buffer}, {.buffer = vectors}, {.buffer = levels}, {.buffer = coded}}, 7);
            else if (mode == COMPUTE4)
                sets[i][stage] = make_set(pipelines[stage], compute4_types, (union resource[]){{.view = source_view},
                    {.view = ref[p].view}, {.buffer = vectors}, {.buffer = ref[i].alias}, {.buffer = levels}}, 5);
            else {
                const union resource all[] = {{.view = source_view}, {.view = ref[p].view}, {.buffer = vectors},
                    {.view = level_targets[k].view}, {.view = level_targets[k ? 2 : 0].view}};
                sets[i][stage] = make_set(pipelines[stage], levels_types, all, 3);
                sets[i][stage + 1] = make_set(pipelines[stage + 1], rebuild_types, all, 5);
            }
        }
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
        .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = STAGES + 1};
    check(vkCreateQueryPool(device, &query_info, NULL, &queries), "vkCreateQueryPool");
    VkFence fence;
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    check(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");

    if (probe) {
        PFN_vkGetPhysicalDeviceProperties2 properties2 =
            (PFN_vkGetPhysicalDeviceProperties2)get(instance, "vkGetPhysicalDeviceProperties2");
        VkPhysicalDeviceShaderCorePropertiesARM core = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CORE_PROPERTIES_ARM};
        VkPhysicalDeviceSubgroupProperties subgroup = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, .pNext = &core};
        VkPhysicalDeviceProperties2 all = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &subgroup};
        if (properties2)
            properties2(gpu, &all);
        printf("per clock: fma=%u texel=%u pixel=%u subgroup=%u\n", core.fmaRate, core.texelRate, core.pixelRate,
               subgroup.subgroupSize);
        const char *const names[] = {"FP32 FMA", "FP16 FMA", "bilinear sample", "gather", "R8 image store",
                                     "16-byte buffer store", "empty invocation"};
        const double operations[] = {256, 256, 8, 8, 1, 2.0 * 1440 / 1920 / 16, 1};
        const int types[] = {SAMPLED, IMAGE, BUFFER};
        for (int32_t kind = 0; kind < 7; ++kind) {
            if (linear && kind == 4)
                continue;
            const struct pipeline p = make_pipeline(argv[2], "probe", types, 3, &kind, 1);
            const VkDescriptorSet set = make_set(p, types, (union resource[]){{.view = ref_luma[0].view},
                {.view = linear ? dummy_image.view : ref_luma[1].view}, {.buffer = levels}}, 3);
            double best = 1e9;
            for (int n = 0; n < 10; ++n) {
                const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                check(vkBeginCommandBuffer(c, &begin), "vkBeginCommandBuffer");
                vkCmdResetQueryPool(c, queries, 0, 2);
                to_general(c, ref_luma[0].image, VK_IMAGE_LAYOUT_UNDEFINED);
                to_general(c, linear ? dummy_image.image : ref_luma[1].image, VK_IMAGE_LAYOUT_UNDEFINED);
                barrier(c);
                vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 0);
                const int32_t push[3] = {0, 50, 0};
                vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
                vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &set, 0, NULL);
                vkCmdPushConstants(c, p.layout, shader_stages, 0, sizeof(push), push);
                vkCmdDispatch(c, W / 8, PH / 8, 1);
                barrier(c);
                vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 1);
                check(vkEndCommandBuffer(c), "vkEndCommandBuffer");
                const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
                check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
                check(vkWaitForFences(device, 1, &fence, VK_TRUE, 2000000000ull), "GPU probe");
                check(vkResetFences(device, 1, &fence), "vkResetFences");
                uint64_t t[2];
                check(vkGetQueryPoolResults(device, queries, 0, 2, sizeof(t), t, 8,
                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "vkGetQueryPoolResults");
                const double ms = (double)(t[1] - t[0]) * properties.limits.timestampPeriod / 1e6;
                if (ms < best)
                    best = ms;
            }
            printf("%-22s %7.2f ms  %8.2f G/s\n", names[kind], best, operations[kind] * W * PH / best / 1e6);
        }
        return 0;
    }

    double *samples[STAGES + 3];
    for (int i = 0; i < STAGES + 3; ++i)
        samples[i] = calloc((size_t)frames, sizeof(double));
    double psnr = 0, bits = 0, intra = 0, coded_blocks = 0;
    const uint32_t groups[STAGES][2] = {[STAGE_PYRAMID] = {30, 17}, [STAGE_MOTION] = {30, 17},
        [STAGE_LUMA] = {mode == COMPUTE4 ? 120 : 60, mode == COMPUTE4 ? 68 : 34},
        [STAGE_CHROMA] = {mode == COMPUTE4 ? 60 : 30, 34}};
    // H.264 quantizer factors for positions (even, even), (odd, odd) and mixed.
    static const int forward4[6][3] = {{13107, 5243, 8066}, {11916, 4660, 7490}, {10082, 4194, 6554},
                                       {9362, 3647, 5825}, {8192, 3355, 5243}, {7282, 2893, 4559}};
    static const int inverse4[6][3] = {{10, 16, 13}, {11, 18, 14}, {13, 20, 16}, {14, 23, 18}, {16, 25, 20}, {18, 29, 23}};
    struct { int32_t force_intra, q, pitch, base; float scale[4]; int32_t dequant[4]; } constants = {0};
    for (int i = 0; i < 3; ++i) {
        constants.scale[i] = (float)forward4[qp % 6][i] / (float)(1 << (15 + qp / 6));
        constants.dequant[i] = inverse4[qp % 6][i] << (qp / 6);
    }
    for (int n = 0; n < frames; ++n) {
        const int parity = n & 1, k = (n / count) % 2 ? count - 1 - n % count : n % count;
        const uint8_t *source = input + (size_t)k * FRAME;
        const double start = now_ms();
        if (dmabuf) {
            for (int i = 0; i < 2; ++i) {
                struct buffer_sync sync = {SYNC_WRITE | SYNC_START};
                ioctl(plane_fd[i], BUFFER_SYNC, &sync);
                memcpy(plane_map[i], source + (i ? W * H : 0), i ? W * H / 2 : W * H);
                sync.flags = SYNC_WRITE | SYNC_END;
                ioctl(plane_fd[i], BUFFER_SYNC, &sync);
            }
        } else {
            memcpy(staging_map, source, FRAME);
        }
        const double uploaded = now_ms();
        const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(vkBeginCommandBuffer(c, &begin), "vkBeginCommandBuffer");
        vkCmdResetQueryPool(c, queries, 0, STAGES + 1);
        if (!n) {
            to_general(c, luma.image, dmabuf ? VK_IMAGE_LAYOUT_PREINITIALIZED : VK_IMAGE_LAYOUT_UNDEFINED);
            to_general(c, chroma.image, dmabuf ? VK_IMAGE_LAYOUT_PREINITIALIZED : VK_IMAGE_LAYOUT_UNDEFINED);
            to_general(c, dummy_image.image, VK_IMAGE_LAYOUT_UNDEFINED);
            for (int i = 0; i < 2; ++i) {
                to_general(c, quarter[i].image, VK_IMAGE_LAYOUT_UNDEFINED);
                to_general(c, eighth[i].image, VK_IMAGE_LAYOUT_UNDEFINED);
                to_general(c, sixteenth[i].image, VK_IMAGE_LAYOUT_UNDEFINED);
                to_general(c, ref_luma[i].image, VK_IMAGE_LAYOUT_UNDEFINED);
                to_general(c, ref_chroma[i].image, VK_IMAGE_LAYOUT_UNDEFINED);
            }
            for (int i = 0; i < 3 && mode == FRAGMENT4; ++i)
                to_general(c, level_targets[i].image, VK_IMAGE_LAYOUT_UNDEFINED);
        }
        vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 0);
        if (!dmabuf) {
            const VkBufferImageCopy y = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
            const VkBufferImageCopy uv = {.bufferOffset = W * H, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .imageExtent = {W / 2, H / 2, 1}};
            vkCmdCopyBufferToImage(c, staging, luma.image, VK_IMAGE_LAYOUT_GENERAL, 1, &y);
            vkCmdCopyBufferToImage(c, staging, chroma.image, VK_IMAGE_LAYOUT_GENERAL, 1, &uv);
        }
        barrier(c);
        vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 1);
        for (int stage = STAGE_PYRAMID; stage < STAGES; ++stage) {
            const struct pipeline *p = &pipelines[stage];
            const bool is_chroma = stage >= STAGE_CHROMA;
            if (p->pipeline) {
                const bool graphics = mode == FRAGMENT4 && stage >= STAGE_LUMA;
                const VkPipelineBindPoint point = graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE;
                constants.force_intra = n == 0;
                constants.q = stage == STAGE_MOTION ? 0 : q;  // 0: motion search penalties for QP 24
                constants.pitch = is_chroma ? ref_chroma[0].pitch : ref_luma[0].pitch;
                constants.base = is_chroma ? W * PH / 16 : 0;
                vkCmdBindPipeline(c, point, p->pipeline);
                vkCmdBindDescriptorSets(c, point, p->layout, 0, 1, &sets[parity][stage], 0, NULL);
                vkCmdPushConstants(c, p->layout, shader_stages, 0, sizeof(constants), &constants);
                if (!graphics)
                    vkCmdDispatch(c, groups[stage][0], groups[stage][1], 1);
                else if (stage == STAGE_LUMA)
                    draw(c, &level_targets[0], 1, luma_blocks);
                else if (stage == STAGE_CHROMA)
                    draw(c, &level_targets[1], 2, chroma_blocks);
                else
                    draw(c, is_chroma ? &ref_chroma[parity] : &ref_luma[parity], 1, is_chroma ? chroma_size : luma_size);
            }
            barrier(c);
            vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, (uint32_t)stage + 1);
        }
        if (verify) {
            const VkBufferImageCopy y = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, PH, 1}};
            vkCmdCopyImageToBuffer(c, ref_luma[parity].image, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &y);
            barrier(c);
        }
        check(vkEndCommandBuffer(c), "vkEndCommandBuffer");
        const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c};
        check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, 2000000000ull), "GPU frame");
        const double done = now_ms();
        check(vkResetFences(device, 1, &fence), "vkResetFences");
        uint64_t stamps[STAGES + 1];
        check(vkGetQueryPoolResults(device, queries, 0, STAGES + 1, sizeof(stamps), stamps, 8,
              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "vkGetQueryPoolResults");
        for (int i = 0; i < STAGES; ++i)
            samples[i][n] = (double)(stamps[i + 1] - stamps[i]) * properties.limits.timestampPeriod / 1e6;
        samples[STAGES][n] = (double)(stamps[STAGES] - stamps[0]) * properties.limits.timestampPeriod / 1e6;
        samples[STAGES + 1][n] = uploaded - start;
        samples[STAGES + 2][n] = done - uploaded;
        if (verify && n) {
            const uint32_t *flags = coded_map;
            const int32_t *mv = vectors_map;
            for (int b = 0; b < BLOCKS * 4 && mode != DCT8; ++b) {
                const int8_t *block = (const int8_t *)levels_map + (size_t)b * 16;
                if (mode == FRAGMENT4) {
                    const int luma_count = W * PH / 16, at = b < luma_count ? b : (b - luma_count) / 2;
                    const struct image *t = &level_targets[b < luma_count ? 0 : 1 + (b & 1)];
                    const int across = b < luma_count ? W / 4 : W / 8;
                    block = (const int8_t *)t->mapped + (size_t)(at / across) * (size_t)t->pitch + (size_t)(at % across) * 16;
                }
                static const int8_t empty[16];
                if (memcmp(block, empty, 16)) {
                    bits += block4_bits(block);
                    coded_blocks += 0.25;
                }
            }
            for (int b = 0; b < BLOCKS && mode == DCT8; ++b)
                if (flags[b]) {
                    bits += block_bits((const int8_t *)levels_map + (size_t)b * 64);
                    ++coded_blocks;
                }
            for (int b = 0; b < MACROBLOCKS; ++b) {
                intra += mv[b] == 0x7fff7fff;
                const int px = b % 120 ? mv[b - 1] : 0;
                bits += 2 + (mv[b] == px ? 1 : golomb((unsigned)abs((int16_t)mv[b] - (int16_t)px) * 2) +
                             golomb((unsigned)abs((mv[b] >> 16) - (px >> 16)) * 2));
            }
            double error = 0;
            for (int i = 0; i < W * H; ++i) {
                const int d = ((const uint8_t *)readback_map)[i] - source[i];
                error += d * d;
            }
            psnr += 10 * log10(255.0 * 255 * W * H / (error + 1e-9));
        }
    }
    vkDeviceWaitIdle(device);
    // The first picture is intra and includes driver warm-up.
    for (int i = 0; i < STAGES; ++i)
        if (i == STAGE_INPUT || pipelines[i].pipeline)
            report(stage_names[i], samples[i] + 2, frames - 2);
    report("GPU total", samples[STAGES] + 2, frames - 2);
    report("CPU upload", samples[STAGES + 1] + 2, frames - 2);
    report("submit to done", samples[STAGES + 2] + 2, frames - 2);
    if (verify)
        printf("quality: psnr_y=%.2f rough_mbps60=%.1f intra_mb=%.1f%% coded_blocks=%.1f%%\n", psnr / (frames - 1),
               bits * 60 / (frames - 1) / 1e6, 100 * intra / (frames - 1) / MACROBLOCKS,
               100 * coded_blocks / (frames - 1) / BLOCKS);
    return 0;
}
