#include "jpeg.h"
#include "display.h"
#include "gp328xxa_regs.h"
#include "profile.h"

#include <stddef.h>

/* GP328xx hardware JPEG decoder registers. */
#define JPEG_REG(off)        REG32(JPEG_BASE + (off))
#define JPEG_OUTPUT_Y        JPEG_REG(0x2380u)
#define JPEG_OUTPUT_U        JPEG_REG(0x2384u)
#define JPEG_OUTPUT_V        JPEG_REG(0x2388u)
#define JPEG_INPUT_DMA       JPEG_REG(0x238cu)
#define JPEG_CONTROL         JPEG_REG(0x23c0u)
#define JPEG_INPUT_SIZE      JPEG_REG(0x23c4u)
#define JPEG_INPUT_ADDR      JPEG_REG(0x23ccu)
#define JPEG_OUTPUT_MODE     JPEG_REG(0x23d0u)
#define JPEG_OUTPUT_DMA      JPEG_REG(0x23d4u)
#define JPEG_OUTPUT_SIZE     JPEG_REG(0x23d8u)
#define JPEG_RESET           JPEG_REG(0x23dcu)
#define JPEG_IRQ_ENABLE      JPEG_REG(0x23e0u)
#define JPEG_IRQ_STATUS      JPEG_REG(0x23e4u)

#define JPEG_IRQ_DONE        0x02u
#define JPEG_IRQ_ERROR       0x20u
#define JPEG_IRQ_RESTART     0x40u
#define JPEG_PACKED_OUTPUT   0x04002000u
#define JPEG_START_DECODE    0x00001002u
#define JPEG_CHROMA_U_ADDR   0x001FC000u
#define JPEG_CHROMA_V_ADDR   0x001FD800u

typedef struct {
    const uint8_t *counts;
    unsigned count;
} huffman_table_t;

typedef struct {
    const uint8_t *quant[4];
    huffman_table_t dc[2];
    huffman_table_t ac[2];
    uint8_t quant_ids[3];
    uint32_t sampling;
} jpeg_header_t;

/* JPEG DQT wire order mapped to the accelerator's row-major coefficient RAM. */
static const uint8_t zigzag_to_natural[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

static unsigned be16(const uint8_t *p) {
    return ((unsigned)p[0] << 8) | p[1];
}

static int parse_quant(jpeg_header_t *h, const uint8_t *p, const uint8_t *end) {
    while (p < end) {
        unsigned id = *p++;
        if (id >= 4u || end - p < 64) return -1;
        for (unsigned i = 0; i < 64; ++i) {
            if (p[i] == 0) return -1;
        }
        h->quant[id] = p;
        p += 64;
    }
    return 0;
}

static int parse_huffman(jpeg_header_t *h, const uint8_t *p, const uint8_t *end) {
    while (p < end) {
        unsigned id = *p++;
        if ((id & ~0x11u) != 0 || end - p < 16) return -1;
        unsigned count = 0;
        unsigned code = 0;
        for (unsigned i = 0; i < 16; ++i) {
            code += p[i];
            if (code >= (2u << i)) return -1;
            code <<= 1;
            count += p[i];
        }
        int ac = (id & 0x10u) != 0;
        if (count == 0u || count > (ac ? 255u : 16u) ||
            (ptrdiff_t)(16u + count) > end - p) return -1;
        for (unsigned i = 0; i < count; ++i) {
            unsigned symbol = p[16u + i];
            unsigned bits = symbol & 0xfu;
            if (ac ? (bits > 10u || (bits == 0u && symbol != 0u && symbol != 0xf0u))
                   : symbol > 11u) return -1;
        }
        huffman_table_t *table = ac ? &h->ac[id & 1u] : &h->dc[id];
        table->counts = p;
        table->count = count;
        p += 16u + count;
    }
    return 0;
}

static int parse_frame(jpeg_header_t *h, const uint8_t *p, unsigned len,
                       uint32_t expected_w, uint32_t expected_h) {
    if (len != 15 || p[0] != 8 || p[5] != 3 ||
        be16(p + 1) != expected_h || be16(p + 3) != expected_w ||
        p[10] != 0x11u || p[13] != 0x11u) return -1;
    switch (p[7]) {
    case 0x11u:
        if ((expected_w & 7u) || (expected_h & 7u)) return -1;
        h->sampling = 0u;
        break;
    case 0x21u:
        if ((expected_w & 15u) || (expected_h & 7u)) return -1;
        h->sampling = 0x10u;
        break;
    case 0x22u:
        if ((expected_w & 15u) || (expected_h & 15u)) return -1;
        h->sampling = 0x20u;
        break;
    default: return -1;
    }
    for (unsigned i = 0; i < 3; ++i) {
        h->quant_ids[i] = p[8u + 3u * i];
        if (p[6u + 3u * i] != i + 1u || h->quant_ids[i] >= 4) return -1;
    }
    return h->quant_ids[1] == h->quant_ids[2] ? 0 : -1;
}

static int parse_scan(const jpeg_header_t *h, const uint8_t *p, unsigned len) {
    if (len != 10 || p[0] != 3 || p[7] != 0 || p[8] != 63 || p[9] != 0 ||
        p[4] != p[6]) return -1;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned table = p[2u + 2u * i];
        if (p[1u + 2u * i] != i + 1u || (table & ~0x11u) != 0 ||
            h->quant[h->quant_ids[i]] == NULL || h->dc[table >> 4].counts == NULL ||
            h->ac[table & 1u].counts == NULL) return -1;
    }
    return 0;
}

static const uint8_t *parse_header(jpeg_header_t *h, const uint8_t *p, const uint8_t *end,
                                   uint32_t expected_w, uint32_t expected_h,
                                   uint8_t *luma_tables, uint8_t *chroma_tables) {
    if (end - p < 4 || be16(p) != 0xffd8u || be16(end - 2) != 0xffd9u) return NULL;
    int saw_frame = 0;
    p += 2;
    while (end - p >= 4 && *p++ == 0xff) {
        while (p < end && *p == 0xff) ++p;
        if (end - p < 3) return NULL;
        unsigned marker = *p++;
        unsigned len = be16(p);
        if (len < 2 || (ptrdiff_t)len > end - p) return NULL;
        p += 2;
        len -= 2;
        switch (marker) {
        case 0xdb:
            if (parse_quant(h, p, p + len) != 0) return NULL;
            break;
        case 0xc4:
            if (parse_huffman(h, p, p + len) != 0) return NULL;
            break;
        case 0xc0:
            if (saw_frame || parse_frame(h, p, len, expected_w, expected_h) != 0) return NULL;
            saw_frame = 1;
            break;
        case 0xdd:
            if (len != 2 || be16(p) != 0) return NULL;
            break;
        case 0xda:
            if (!saw_frame || end - (p + len) <= 2 || parse_scan(h, p, len) != 0) return NULL;
            *luma_tables = p[2];
            *chroma_tables = p[4];
            return p + len;
        default:
            if ((marker < 0xe0 || marker > 0xef) && marker != 0xfe) return NULL;
        }
        p += len;
    }
    return NULL;
}

static void load_huffman(const huffman_table_t *table, uint32_t base, uint32_t symbols,
                         unsigned symbol_slots) {
    unsigned code = 0;
    unsigned consumed = 0;
    /* The accelerator wants the first canonical code and symbol index for each bit length. */
    for (unsigned i = 0; i < 16; ++i) {
        JPEG_REG(base + i * 4u) = code & 0xffffu;
        JPEG_REG(base + 0x40u + i * 4u) = consumed;
        code = (code + table->counts[i]) << 1;
        consumed += table->counts[i];
    }
    for (unsigned i = 0; i < symbol_slots; ++i) {
        JPEG_REG(symbols + i * 4u) = i < table->count ? table->counts[16u + i] : 0u;
    }
}

int jpeg_decode_region(const uint8_t *data, uint32_t size, uint32_t expected_w, uint32_t expected_h,
                       uint32_t dest, uint32_t *hw_status,
                       uint32_t *decode_start, uint32_t *decode_end) {
    if (!expected_w || !expected_h || expected_w > DISP_FB_WIDTH || expected_h > DISP_FB_HEIGHT ||
        (dest & 7u) != 0u) {
        return -1;
    }
    jpeg_header_t h;
    for (unsigned i = 0; i < 4u; ++i) h.quant[i] = NULL;
    for (unsigned i = 0; i < 2u; ++i) {
        h.dc[i].counts = NULL;
        h.ac[i].counts = NULL;
    }
    uint8_t luma_tables, chroma_tables;
    const uint8_t *end = data + size;
    const uint8_t *entropy = parse_header(&h, data, end, expected_w, expected_h,
                                          &luma_tables, &chroma_tables);
    if (entropy == NULL) return -1;

    sysctrl_clk_enable(0x1au, 1);
    JPEG_IRQ_ENABLE = 0;
    JPEG_CONTROL = 0;
    JPEG_OUTPUT_MODE = 0;
    JPEG_REG(0x1238u) = 0;
    JPEG_RESET = 3;
    JPEG_RESET = 0;
    JPEG_IRQ_STATUS = 0x17fu;
    JPEG_REG(0x1210u) = 1;
    JPEG_REG(0x1220u) = 0;
    JPEG_INPUT_DMA = 0;
    JPEG_OUTPUT_DMA = 0;

    for (unsigned i = 0; i < 64; ++i) {
        uint32_t off = zigzag_to_natural[i] * 4u;
        JPEG_REG(off) = h.quant[h.quant_ids[0]][i];
        JPEG_REG(0x100u + off) = h.quant[h.quant_ids[1]][i];
    }
    load_huffman(&h.dc[luma_tables >> 4], 0x3000u, 0x3080u, 16u);
    load_huffman(&h.dc[chroma_tables >> 4], 0x3100u, 0x3180u, 16u);
    load_huffman(&h.ac[luma_tables & 1u], 0x3200u, 0x4000u, 256u);
    load_huffman(&h.ac[chroma_tables & 1u], 0x3280u, 0x4400u, 256u);

    JPEG_REG(0x12c4u) = expected_w;
    JPEG_REG(0x12ccu) = expected_h;
    JPEG_OUTPUT_Y = dest;
    /* Provide separate in-bounds plane addresses even in packed mode. */
    JPEG_OUTPUT_U = JPEG_CHROMA_U_ADDR;
    JPEG_OUTPUT_V = JPEG_CHROMA_V_ADDR;
    JPEG_INPUT_ADDR = (uint32_t)(uintptr_t)entropy;
    JPEG_INPUT_SIZE = ((uint32_t)(end - entropy) + 7u) & ~7u;
    JPEG_OUTPUT_SIZE = expected_w * expected_h * 2u;
    JPEG_REG(0x23a0u) = 0;
    JPEG_IRQ_ENABLE = JPEG_IRQ_DONE;
    *decode_start = profile_now();
    JPEG_CONTROL = h.sampling | JPEG_PACKED_OUTPUT | JPEG_START_DECODE;

    uint32_t status = 0;
    uint32_t guard = 2000000u;
    do {
        status = JPEG_IRQ_STATUS;
    } while (!(status & (JPEG_IRQ_DONE | JPEG_IRQ_ERROR | JPEG_IRQ_RESTART)) && --guard &&
             profile_now() - *decode_start < PROFILE_TICK_HZ / 10u);
    *decode_end = profile_now();
    *hw_status = status;
    JPEG_IRQ_ENABLE = 0;
    JPEG_RESET = 0x10u;
    guard = 100000u;
    while ((JPEG_RESET & 0x10u) && --guard) {}
    JPEG_CONTROL = 0;
    JPEG_RESET = 3;
    JPEG_RESET = 0;
    return guard != 0 && (status & (JPEG_IRQ_DONE | JPEG_IRQ_ERROR | JPEG_IRQ_RESTART))
               == JPEG_IRQ_DONE ? 0 : -2;
}

int jpeg_decode_frame(const uint8_t *data, uint32_t size, uint32_t dest, uint32_t *hw_status,
                      uint32_t *decode_start, uint32_t *decode_end) {
    return jpeg_decode_region(data, size, DISP_FB_WIDTH, DISP_FB_HEIGHT, dest, hw_status,
                              decode_start, decode_end);
}
