#pragma once

#include <gst/gst.h>
#include "decoder.hpp"

class Htj2kDecoder {
public:
    Htj2kDecoder();
    GstBuffer* decode(const guint8* data, gsize size);

private:
    open_htj2k::openhtj2k_decoder decoder_;
};
