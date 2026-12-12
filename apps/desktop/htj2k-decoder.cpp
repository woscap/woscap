#include "htj2k-decoder.hpp"

namespace {
constexpr unsigned width = 1920, height = 1080;
constexpr gsize luma = static_cast<gsize>(width) * height;
}

Htj2kDecoder::Htj2kDecoder()
{
    decoder_.enable_single_tile_reuse(true);
}

GstBuffer* Htj2kDecoder::decode(const guint8* data, gsize size)
{
    // Raw, complete, independent pictures only.
    if (size < 4 || GST_READ_UINT16_BE(data) != 0xff4f ||
        GST_READ_UINT16_BE(data + size - 2) != 0xffd9)
        return nullptr;

    GstBuffer* output = nullptr;
    GstMapInfo map{};
    bool mapped = false;
    try {
        decoder_.init(data, size, 0, 4);
        decoder_.parse();
        if (decoder_.get_num_component() != 3 || decoder_.get_mct() != 0)
            return nullptr;
        for (uint16_t c = 0; c < 3; ++c) {
            if (decoder_.get_component_width(c) != (c ? width / 2 : width) ||
                decoder_.get_component_height(c) != (c ? height / 2 : height) ||
                decoder_.get_component_depth(c) != 8 || decoder_.get_component_signedness(c))
                return nullptr;
        }

        output = gst_buffer_new_allocate(nullptr, luma * 3 / 2, nullptr);
        if (!output)
            return nullptr;
        mapped = gst_buffer_map(output, &map, GST_MAP_WRITE);
        if (mapped) {
            open_htj2k::PlanarOutputDesc planes[] = {
                {map.data, width, width, height, 1, 128, 255, 0, 0, false},
                {map.data + luma, width / 2, width / 2, height / 2, 2, 128, 255, 0, 0, false},
                {map.data + luma + luma / 4, width / 2, width / 2, height / 2, 2, 128, 255, 0, 0, false},
            };
            std::vector<uint32_t> widths, heights;
            std::vector<uint8_t> depths;
            std::vector<bool> signedness;
            decoder_.invoke_line_based_direct(planes, 3, widths, heights, depths, signedness);
            gst_buffer_unmap(output, &map);
            mapped = false;
            if (!decoder_.is_truncated())
                return output;
        }
    } catch (const std::exception&) {
        // The receive callback must survive malformed codestreams.
    }
    if (mapped)
        gst_buffer_unmap(output, &map);
    if (output)
        gst_buffer_unref(output);
    return nullptr;
}
