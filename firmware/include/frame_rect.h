#ifndef TROFEO_FRAME_RECT_H
#define TROFEO_FRAME_RECT_H

#include <stdint.h>

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} frame_rect_t;

/* Validate paired pixels and return the tightly packed byte count. */
uint32_t frame_rect_bytes(const frame_rect_t *rect);

/* Scatter a word-aligned slice of the packed rectangle into the native stride. */
void frame_rect_copy(uint32_t *dest, const frame_rect_t *rect, uint32_t offset,
                     const uint32_t *source, uint32_t length);

#endif
