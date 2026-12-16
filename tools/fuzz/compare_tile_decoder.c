// Report accepted pictures from the same fixture records used by libFuzzer.
#include "tile-decoder.h"

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    FILE *input = fopen(argv[1], "rb");
    if (!input)
        return 2;
    if (fseek(input, 0, SEEK_END)) {
        fclose(input);
        return 2;
    }
    const long end = ftell(input);
    if (end < 0 || fseek(input, 0, SEEK_SET)) {
        fclose(input);
        return 2;
    }
    struct tile_decoder decoder;
    if (!tile_decoder_init(&decoder)) {
        fclose(input);
        return 2;
    }
    uint8_t header[4];
    uint8_t *update = malloc(1920 * 1080 * 3 / 2);
    int result = update ? 0 : 2;
    for (uint32_t sequence = 1; update && fread(header, 1, sizeof header, input) == sizeof header; ++sequence) {
        size_t size = tile_get32(header);
        const long offset = ftell(input);
        if (offset < 0) {
            result = 2;
            break;
        }
        const size_t remaining = (size_t)(end - offset);
        if (size > remaining)
            size = remaining;
        if (size > 1920 * 1080 * 3 / 2) {
            result = 2;
            break;
        }
        size = fread(update, 1, size, input);
        if (!size || !tile_decoder_stream_update(&decoder, update, size, sequence) || !decoder.frame) {
            puts("rejected");
            continue;
        }
        uint32_t hash = 2166136261u;
        size_t bytes = (size_t)decoder.width * decoder.height * 3 / 2;
        for (size_t i = 0; i < bytes; ++i)
            hash = (hash ^ decoder.frame[i]) * 16777619u;
        printf("%d %d %u\n", decoder.width, decoder.height, hash);
    }
    if (ferror(input))
        result = 2;
    free(update);
    tile_decoder_destroy(&decoder);
    fclose(input);
    return result;
}
