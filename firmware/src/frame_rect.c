#include "display.h"
#include "frame_rect.h"

uint32_t frame_rect_bytes(const frame_rect_t *rect) {
    if (rect->x >= DISP_FB_WIDTH || rect->y >= DISP_FB_HEIGHT ||
        !rect->width || !rect->height ||
        ((rect->x | rect->width) & 1u) ||
        rect->width > DISP_FB_WIDTH - rect->x ||
        rect->height > DISP_FB_HEIGHT - rect->y) {
        return 0u;
    }
    return rect->width * rect->height * 2u;
}

void frame_rect_copy(uint32_t *dest, const frame_rect_t *rect, uint32_t offset,
                     const uint32_t *source, uint32_t length) {
    uint32_t row_words = rect->width / 2u;
    uint32_t word = offset / 4u;
    uint32_t row = word / row_words;
    uint32_t column = word % row_words;
    uint32_t remaining = length / 4u;
    while (remaining) {
        uint32_t part = row_words - column;
        if (part > remaining) {
            part = remaining;
        }
        uint32_t *out = dest + (rect->y + row) * (DISP_FB_WIDTH / 2u) + rect->x / 2u + column;
        for (uint32_t i = 0u; i < part; ++i) {
            out[i] = source[i];
        }
        source += part;
        remaining -= part;
        ++row;
        column = 0u;
    }
}
