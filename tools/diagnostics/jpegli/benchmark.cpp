#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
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
    constexpr int width = 1920, height = 1080;
    constexpr size_t luma_size = width * height, chroma_size = luma_size / 4;
    constexpr int warmup_frames = 4, measured_frames = 60;
    if (argc != 4)
        return 2;
    const int quality = std::atoi(argv[2]);
    if (quality < 1 || quality > 100)
        return 2;
    FILE* input = std::fopen(argv[1], "rb");
    FILE* output = std::fopen(argv[3], "wb");
    if (!input || !output)
        return 1;

    std::vector<unsigned char> nv12(luma_size + 2 * chroma_size);
    std::vector<unsigned char> cb(chroma_size), cr(chroma_size);
    std::vector<double> times;
    unsigned long long total_bytes = 0;
    jpeg_compress_struct encoder{};
    jpeg_error_mgr errors{};
    encoder.err = JPEG_CALL(std_error)(&errors);
    JPEG_CALL(create_compress)(&encoder);
    for (int frame = -warmup_frames; frame < measured_frames; ++frame) {
        if (frame == 0)
            std::rewind(input);
        if (std::fread(nv12.data(), 1, nv12.size(), input) != nv12.size()) {
            std::rewind(input);
            if (std::fread(nv12.data(), 1, nv12.size(), input) != nv12.size())
                return 1;
        }
        const auto start = std::chrono::steady_clock::now();
        const auto* uv = nv12.data() + luma_size;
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
        encoder.optimize_coding = FALSE;
        encoder.dct_method = JDCT_IFAST;
#ifdef USE_JPEGLI
        jpegli_set_progressive_level(&encoder, 0);
#endif
        JPEG_CALL(start_compress)(&encoder, TRUE);
        for (int row = 0; row < height; row += 16) {
            JSAMPROW y_rows[16], cb_rows[8], cr_rows[8];
            for (int i = 0; i < 16; ++i)
                y_rows[i] = nv12.data() + std::min(row + i, height - 1) * width;
            for (int i = 0; i < 8; ++i) {
                const int offset = std::min(row / 2 + i, height / 2 - 1) * (width / 2);
                cb_rows[i] = cb.data() + offset;
                cr_rows[i] = cr.data() + offset;
            }
            JSAMPARRAY planes[] = {y_rows, cb_rows, cr_rows};
            if (JPEG_CALL(write_raw_data)(&encoder, planes, 16) != 16)
                return 1;
        }
        JPEG_CALL(finish_compress)(&encoder);
        const auto elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        if (frame >= 0) {
            total_bytes += bytes;
            times.push_back(elapsed);
            if (std::fwrite(jpeg, 1, bytes, output) != bytes)
                return 1;
        }
        std::free(jpeg);
    }
    JPEG_CALL(destroy_compress)(&encoder);
    std::fclose(input);
    if (std::fclose(output) != 0)
        return 1;
    double total_ms = 0;
    for (const double t : times)
        total_ms += t;
    std::sort(times.begin(), times.end());
    std::printf("quality=%d frames=%d avg=%.2fms p95=%.2fms fps=%.2f avg_bytes=%.0f Mbps_at_60=%.2f\n",
                quality, measured_frames, total_ms / measured_frames,
                times[(measured_frames * 95 + 99) / 100 - 1],
                1000 * measured_frames / total_ms, double(total_bytes) / measured_frames,
                double(total_bytes) * 480 / measured_frames / 1e6);
}
