// libFuzzer harness for the desktop's TVT1/TVM1 tile container decoder,
// whole-frame JPEG path, deblocking and DQT scan
// (tools/diagnostics/jpeg-tiles/tile-decoder.h, deblock.h; used by
// apps/desktop/main.cpp Receiver::assemble_jpeg/apply_tiles).
// Input: repeated [u32be length][update bytes]; sequence numbers 1,2,3...
#include "tile-decoder.h"
#include "deblock.h"

static struct tile_decoder t;
static int initialised;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!initialised) {
        tile_decoder_init(&t);
        initialised = 1;
    }
    uint32_t sequence = 1;
    while (size >= 4) {
        size_t n = (size_t)data[0] << 24 | data[1] << 16 | data[2] << 8 | data[3];
        data += 4;
        size -= 4;
        if (n > size)
            n = size;
        // Mirror main.cpp: frames above 1920*1080*3/2 bytes are dropped by reassembly.
        if (n && n <= 1920 * 1080 * 3 / 2) {
            int luma, chroma;
            (void)deblock_steps_from_jpeg(data, n, &luma, &chroma);
            if (tile_decoder_is_container(data, n) || tile_decoder_is_motion(data, n)) {
                if (tile_decoder_stream_update(&t, data, n, sequence) && t.frame) {
                    // apply_tiles(): copy + optional deblock of the displayed frame.
                    size_t bytes = (size_t)t.width * t.height * 3 / 2;
                    uint8_t *copy = (uint8_t *)malloc(bytes);
                    if (copy) {
                        memcpy(copy, t.frame, bytes);
                        deblock_i420(copy, t.width, t.height, t.luma_steps, t.chroma_steps);
                        free(copy);
                    }
                }
            } else {
                (void)tile_decoder_full(&t, data, n);
            }
        }
        data += n;
        size -= n;
        ++sequence;
    }
    // Keep state across updates within one input only.
    tile_decoder_destroy(&t);
    tile_decoder_init(&t);
    return 0;
}
