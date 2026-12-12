// encode W H INPUT.nv12 QUALITY OUT.mjpeg [optimize]
// Encodes every NV12 frame as a 4:2:0 JPEG through the libjpeg raw-data API, the
// same way tools/diagnostics/jpegli/benchmark.cpp does, and concatenates them
// (FFmpeg reads the result as MJPEG). Built twice: with USE_JPEGLI (jpegli defaults,
// including adaptive quantization) and against libjpeg-turbo. Prints bytes per frame.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef USE_JPEGLI
#include "lib/jpegli/encode.h"
#define JPEG_CALL(name) jpegli_##name
#else
#include <jpeglib.h>
#define JPEG_CALL(name) jpeg_##name
#endif

int main(int argc, char** argv)
{
    if (argc < 6)
        return 2;
    const int width = std::atoi(argv[1]), height = std::atoi(argv[2]), quality = std::atoi(argv[4]);
    const bool optimize = argc > 6 && !std::strcmp(argv[6], "optimize");
    const size_t luma_size = size_t(width) * height, chroma_size = luma_size / 4;
    FILE* input = std::fopen(argv[3], "rb"), *output = std::fopen(argv[5], "wb");
    if (!input || !output)
        return 1;
    std::vector<unsigned char> nv12(luma_size + 2 * chroma_size), cb(chroma_size), cr(chroma_size);
    jpeg_compress_struct encoder{};
    jpeg_error_mgr errors{};
    encoder.err = JPEG_CALL(std_error)(&errors);
    JPEG_CALL(create_compress)(&encoder);
    unsigned long long total = 0;
    int frames = 0;
    while (std::fread(nv12.data(), 1, nv12.size(), input) == nv12.size()) {
        const unsigned char* uv = nv12.data() + luma_size;
        for (size_t i = 0; i < chroma_size; ++i) {
            cb[i] = uv[2 * i];
            cr[i] = uv[2 * i + 1];
        }
        unsigned char* jpeg = nullptr;
        unsigned long bytes = 0;
        JPEG_CALL(mem_dest)(&encoder, &jpeg, &bytes);
        encoder.image_width = width;
        encoder.image_height = height;
        encoder.input_components = 3;
        encoder.in_color_space = JCS_YCbCr;
        JPEG_CALL(set_defaults)(&encoder);
        JPEG_CALL(set_quality)(&encoder, quality, TRUE);
        encoder.raw_data_in = TRUE;
        encoder.optimize_coding = optimize;
#ifdef USE_JPEGLI
        jpegli_set_progressive_level(&encoder, 0);  // baseline, like the live stream
#else
        encoder.dct_method = JDCT_ISLOW;
#endif
        JPEG_CALL(start_compress)(&encoder, TRUE);
        for (int row = 0; row < height; row += 16) {
            JSAMPROW y_rows[16], cb_rows[8], cr_rows[8];
            for (int i = 0; i < 16; ++i)
                y_rows[i] = nv12.data() + size_t(std::min(row + i, height - 1)) * width;
            for (int i = 0; i < 8; ++i) {
                const size_t offset = size_t(std::min(row / 2 + i, height / 2 - 1)) * (width / 2);
                cb_rows[i] = cb.data() + offset;
                cr_rows[i] = cr.data() + offset;
            }
            JSAMPARRAY planes[] = {y_rows, cb_rows, cr_rows};
            if (JPEG_CALL(write_raw_data)(&encoder, planes, 16) != 16)
                return 1;
        }
        JPEG_CALL(finish_compress)(&encoder);
        if (std::fwrite(jpeg, 1, bytes, output) != bytes)
            return 1;
        total += bytes;
        ++frames;
        std::free(jpeg);
    }
    JPEG_CALL(destroy_compress)(&encoder);
    std::fclose(input);
    if (std::fclose(output) || !frames)
        return 1;
    std::printf("%llu\n", total / frames);
}
