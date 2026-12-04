#ifndef TROFEO_JPEG_H
#define TROFEO_JPEG_H

#include <stdint.h>

/* Decode a baseline YCbCr JPEG of exact dimensions expected_w x expected_h into packed VYUY.
 * dest must be 8-byte aligned.
 * Returns 0 on success, -1 for an unsupported header/dimensions, or -2 on hardware failure.
 */
int jpeg_decode_region(const uint8_t *data, uint32_t size, uint32_t expected_w, uint32_t expected_h,
                       uint32_t dest, uint32_t *hw_status,
                       uint32_t *decode_start, uint32_t *decode_end);

/* Decode a native-size baseline YCbCr JPEG into packed VYUY.
 * Returns 0 on success, -1 for an unsupported header, or -2 on hardware failure.
 */
int jpeg_decode_frame(const uint8_t *data, uint32_t size, uint32_t dest, uint32_t *hw_status,
                      uint32_t *decode_start, uint32_t *decode_end);

#endif
