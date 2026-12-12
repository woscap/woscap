#pragma once

#include <webp/decode.h>
#include <webp/encode.h>

static inline bool webp_encode_atlas(const struct tile_part *part, int tile, int method,
                                     bool threads, WebPMemoryWriter *writer)
{
    WebPConfig config;
    WebPPicture picture;
    WebPMemoryWriterInit(writer);
    if (!WebPConfigInit(&config) || !WebPPictureInit(&picture))
        return false;
    config.quality = (float)part->quality;
    config.method = method;
    config.thread_level = threads;
    picture.width = part->columns * tile;
    picture.height = part->rows * tile;
    picture.colorspace = WEBP_YUV420;
    picture.y = part->planes[0];
    picture.u = part->planes[1];
    picture.v = part->planes[2];
    picture.y_stride = part->strides[0];
    picture.uv_stride = part->strides[1];
    picture.writer = WebPMemoryWrite;
    picture.custom_ptr = writer;
    const bool ok = WebPEncode(&config, &picture);
    WebPPictureFree(&picture);
    return ok;
}

static inline bool webp_decode_atlas(const struct tile_encoder *e, struct tile_decoder *dec,
                                     const struct tile_part *part, const WebPMemoryWriter *writer,
                                     uint8_t *scratch)
{
    const int tile = e->p.tile;
    const int width = part->columns * tile, height = part->rows * tile;
    const size_t luma = (size_t)width * height;
    uint8_t *u = scratch + luma, *v = u + luma / 4;
    if (!WebPDecodeYUVInto(writer->mem, writer->size, scratch, luma, width,
                           u, luma / 4, width / 2, v, luma / 4, width / 2))
        return false;
    const uint8_t *planes[] = { scratch, u, v };
    const int strides[] = { width, width / 2, width / 2 };
    tile_atlas_compose(e, dec, part, planes, strides);
    return true;
}
