#pragma once

#include <jxl/decode.h>
#include <jxl/encode.h>

struct jxl_atlas {
    uint8_t *bytes;
    size_t size;
};

static inline uint8_t atlas_channel(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static inline void atlas_to_rgb(const struct tile_part *part, int width, int height, uint8_t *rgb)
{
    for (int y = 0; y < height; ++y) {
        const uint8_t *luma = part->planes[0] + (size_t)y * part->strides[0];
        const uint8_t *u = part->planes[1] + (size_t)(y / 2) * part->strides[1];
        const uint8_t *v = part->planes[2] + (size_t)(y / 2) * part->strides[2];
        for (int x = 0; x < width; ++x) {
            const int l = 298 * (luma[x] - 16);
            const int cb = u[x / 2] - 128, cr = v[x / 2] - 128;
            *rgb++ = atlas_channel((l + 459 * cr + 128) >> 8);
            *rgb++ = atlas_channel((l - 55 * cb - 136 * cr + 128) >> 8);
            *rgb++ = atlas_channel((l + 541 * cb + 128) >> 8);
        }
    }
}

static inline void atlas_from_rgb(const uint8_t *rgb, int width, int height, uint8_t *yuv)
{
    const size_t luma = (size_t)width * height;
    uint8_t *u = yuv + luma, *v = u + luma / 4;
    for (int y = 0; y < height; y += 2)
        for (int x = 0; x < width; x += 2) {
            int r = 0, g = 0, b = 0;
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const size_t pixel = (size_t)(y + dy) * width + x + dx;
                    const uint8_t *p = rgb + 3 * pixel;
                    yuv[pixel] = atlas_channel(16 + ((47 * p[0] + 157 * p[1] + 16 * p[2] + 128) >> 8));
                    r += p[0];
                    g += p[1];
                    b += p[2];
                }
            *u++ = atlas_channel(128 + ((-26 * r - 87 * g + 112 * b + 512) >> 10));
            *v++ = atlas_channel(128 + ((112 * r - 102 * g - 10 * b + 512) >> 10));
        }
}

static inline bool jxl_encode_atlas(const struct tile_part *part, int tile, int effort,
                                    uint8_t *rgb, struct jxl_atlas *atlas)
{
    const int width = part->columns * tile, height = part->rows * tile;
    atlas_to_rgb(part, width, height, rgb);
    JxlEncoder *enc = JxlEncoderCreate(NULL);
    if (!enc)
        return false;
    const JxlPixelFormat layout = {3, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = (uint32_t)width;
    info.ysize = (uint32_t)height;
    info.bits_per_sample = 8;
    info.num_color_channels = 3;
    JxlColorEncoding color;
    JxlColorEncodingSetToSRGB(&color, JXL_FALSE);
    JxlEncoderFrameSettings *settings = JxlEncoderFrameSettingsCreate(enc, NULL);
    const size_t rgb_size = (size_t)width * height * 3;
    bool ok = settings &&
        JxlEncoderSetBasicInfo(enc, &info) == JXL_ENC_SUCCESS &&
        JxlEncoderSetColorEncoding(enc, &color) == JXL_ENC_SUCCESS &&
        JxlEncoderFrameSettingsSetOption(settings, JXL_ENC_FRAME_SETTING_EFFORT, effort) == JXL_ENC_SUCCESS &&
        JxlEncoderSetFrameDistance(settings, JxlEncoderDistanceFromQuality((float)part->quality)) == JXL_ENC_SUCCESS &&
        JxlEncoderAddImageFrame(settings, &layout, rgb, rgb_size) == JXL_ENC_SUCCESS;
    if (ok) {
        JxlEncoderCloseInput(enc);
        size_t capacity = rgb_size;
        atlas->bytes = malloc(capacity);
        if (atlas->bytes) {
            uint8_t *next = atlas->bytes;
            size_t available = capacity;
            JxlEncoderStatus status;
            while ((status = JxlEncoderProcessOutput(enc, &next, &available)) == JXL_ENC_NEED_MORE_OUTPUT) {
                const size_t used = capacity - available;
                if (capacity > SIZE_MAX / 2)
                    break;
                uint8_t *grown = realloc(atlas->bytes, capacity * 2);
                if (!grown)
                    break;
                atlas->bytes = grown;
                capacity *= 2;
                next = grown + used;
                available = capacity - used;
            }
            ok = status == JXL_ENC_SUCCESS;
            atlas->size = capacity - available;
        } else {
            ok = false;
        }
    }
    JxlEncoderDestroy(enc);
    if (!ok)
        free(atlas->bytes);
    return ok;
}

static inline bool jxl_decode_atlas(const struct tile_encoder *e, struct tile_decoder *dec,
                                    const struct tile_part *part, const struct jxl_atlas *atlas,
                                    uint8_t *rgb, uint8_t *yuv)
{
    const int width = part->columns * e->p.tile, height = part->rows * e->p.tile;
    const size_t luma = (size_t)width * height;
    const JxlPixelFormat layout = {3, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    JxlDecoder *decoder = JxlDecoderCreate(NULL);
    if (!decoder)
        return false;
    bool ok = JxlDecoderSubscribeEvents(decoder, JXL_DEC_FULL_IMAGE) == JXL_DEC_SUCCESS &&
              JxlDecoderSetInput(decoder, atlas->bytes, atlas->size) == JXL_DEC_SUCCESS;
    JxlDecoderCloseInput(decoder);
    ok = ok && JxlDecoderProcessInput(decoder) == JXL_DEC_NEED_IMAGE_OUT_BUFFER &&
         JxlDecoderSetImageOutBuffer(decoder, &layout, rgb, luma * 3) == JXL_DEC_SUCCESS &&
         JxlDecoderProcessInput(decoder) == JXL_DEC_FULL_IMAGE;
    JxlDecoderDestroy(decoder);
    if (!ok)
        return false;
    atlas_from_rgb(rgb, width, height, yuv);
    const uint8_t *planes[] = { yuv, yuv + luma, yuv + luma + luma / 4 };
    const int strides[] = { width, width / 2, width / 2 };
    tile_atlas_compose(e, dec, part, planes, strides);
    return true;
}
