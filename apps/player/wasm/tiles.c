// JPEG and TVT1/TVM1 tile decoding for the browser player, built to
// apps/player/web/tiles.wasm by build.sh in this directory.
//
// It wraps the desktop's decoder (tools/diagnostics/jpeg-tiles/tile-decoder.h)
// and deblocking filter (deblock.h), so the browser composes the same I420
// picture as the desktop: raw YCbCr planes, no chroma upsampling, no colour
// conversion. The page converts with the stream's matrix, as for H.264.
//
// One decoder per module instance. The caller writes an update into the
// buffer tiles_input() returns, then calls tiles_apply().

#include "tile-decoder.h"
#include "deblock.h"

static struct tile_decoder decoder;
static uint8_t *input, *output;
static size_t input_bytes, output_bytes;
// output holds a filtered copy of the current picture.
static bool output_current;

__attribute__((export_name("tiles_init"))) int tiles_init(void)
{
    tile_decoder_destroy(&decoder);
    output_current = false;
    return tile_decoder_init(&decoder);
}

// A buffer for an update of `size` bytes, or 0 if memory runs out.
__attribute__((export_name("tiles_input"))) uint8_t *tiles_input(size_t size)
{
    if (size > input_bytes) {
        free(input);
        input = malloc(size);
        input_bytes = input ? size : 0;
    }
    return input;
}

// Applies one update from the input buffer: a plain JPEG, a TVT1 tile update
// or a TVM1 shifted-copy update. `sequence` is the picture number, which TVM1
// checks against its reference. Returns 0 for a malformed update or one
// that does not follow its reference, 1 when it was applied but changed no
// pixels (a 30 fps game repeats every picture at 60 Hz), and 2 when it
// changed the picture.
__attribute__((export_name("tiles_apply"))) int tiles_apply(size_t size, uint32_t sequence)
{
    if (!input || size > input_bytes)
        return 0;
    const bool motion = tile_decoder_is_motion(input, size);
    const bool plain = !motion && !tile_decoder_is_container(input, size);
    const bool copies = motion && tile_get16(input + 12) != 0;
    const unsigned long tiles = decoder.tiles;
    const bool was_current = output_current;
    // A failed update may have applied some parts, so treat it as a change.
    output_current = false;
    if (!tile_decoder_stream_update(&decoder, input, size, sequence) || !decoder.frame)
        return 0;
    const bool changed = plain || copies || decoder.tiles != tiles;
    output_current = was_current && !changed;
    return changed ? 2 : 1;
}

// True once a complete picture has been composed since the last reset.
__attribute__((export_name("tiles_ready"))) int tiles_ready(void) { return decoder.have_frame; }
__attribute__((export_name("tiles_width"))) int tiles_width(void) { return decoder.width; }
__attribute__((export_name("tiles_height"))) int tiles_height(void) { return decoder.height; }
__attribute__((export_name("tiles_failures"))) unsigned long tiles_failures(void) { return decoder.failures; }

// Quantizer steps of the latest data in each 16x16 area, cells across by
// rows down, for deblocking: the page filters on the GPU with the same rules
// as deblock.h (renderer.js).
__attribute__((export_name("tiles_luma_steps"))) uint8_t *tiles_luma_steps(void) { return decoder.luma_steps; }
__attribute__((export_name("tiles_chroma_steps"))) uint8_t *tiles_chroma_steps(void) { return decoder.chroma_steps; }
__attribute__((export_name("tiles_cells"))) int tiles_cells(void) { return decoder.cells; }
__attribute__((export_name("tiles_cell_rows"))) int tiles_cell_rows(void) { return decoder.cell_rows; }

// The picture to draw: I420, width x height, planes back to back. With
// `deblock` set it is a copy filtered by deblock.h on the CPU, which the
// tests use as the reference for the GPU filter. The composed picture stays
// unfiltered, or later updates would compound the smoothing. Returns 0
// without a picture.
__attribute__((export_name("tiles_picture"))) uint8_t *tiles_picture(int deblock)
{
    if (!decoder.frame)
        return 0;
    if (!deblock)
        return decoder.frame;
    if (output_current)
        return output;
    const size_t bytes = (size_t)decoder.width * decoder.height * 3 / 2;
    if (bytes > output_bytes) {
        free(output);
        output = malloc(bytes);
        output_bytes = output ? bytes : 0;
        if (!output)
            return 0;
    }
    memcpy(output, decoder.frame, bytes);
    deblock_i420(output, decoder.width, decoder.height, decoder.luma_steps, decoder.chroma_steps);
    output_current = true;
    return output;
}
