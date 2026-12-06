#include "proto.h"
#include "dashboard.h"
#include "display.h"
#include "frame_rect.h"
#include "gp328xxa_regs.h"
#include "jpeg.h"
#include "profile.h"
#include "pwm_bl.h"
#include "settings.h"
#include "spiflash.h"
#include "uart.h"
#include "usbd.h"
#include "standby.h"

#define DIAG_CHUNK 16384u
#define JPEG_CHROMA_DIAG_ADDR 0x001FC000u
#define JPEG_CHROMA_DIAG_BYTES 0x00003000u

static uint8_t USB_DMA_BUFFER g_cmd_buf[512];
static uint8_t USB_DMA_BUFFER g_reply_buf[64];
static uint8_t USB_DMA_BUFFER g_diag_buf[PROFILE_PACKET];

static uint32_t g_brightness = DISP_BOOT_BRIGHTNESS; /* replaced from settings in proto_run_loop */
static uint32_t g_target_fps = 30u;
static uint32_t g_display_flags = 0u;
static uint32_t g_idle_timeout_ms = TDOF_DEFAULT_IDLE_TIMEOUT_MS;
static uint32_t g_frames_rx = 0u;
static uint32_t g_jpeg_presented = 0u;
static uint32_t g_queued_idx = UINT32_MAX;
static uint16_t g_queued_flags = 0u;
static uint32_t g_queued_fmt = DISP_FMT_VYUY;
static int g_queued_is_jpeg = 0;
static uint32_t g_queued_arrived;
static uint32_t g_queued_ready;
static profile_frame_t g_queued_profile;
static uint32_t g_rect_idx;
static uint32_t g_rect_target;
static uint32_t g_rect_generation;
static int g_rect_complete;
static int g_showing_host_frame = 0;
static int g_hold_current_frame = 0;
static uint32_t g_stream_idle_vsyncs = 0u;
static int g_standby_active = 1; /* standby status page on scanout: it may animate */

static uint32_t idle_timeout_vsync_limit(uint32_t timeout_ms) {
    if (timeout_ms == 0u) {
        return 0u;
    }
    uint32_t ticks = (timeout_ms / 1000u) * display_refresh_hz() +
                     (((timeout_ms % 1000u) * display_refresh_hz() + 999u) / 1000u);
    return (ticks == 0u) ? 1u : ticks;
}

static void reset_stream_idle_timer(void) {
    (void)display_poll_vsync();
    g_stream_idle_vsyncs = 0u;
}

static void mark_host_frame(uint16_t flags) {
    g_showing_host_frame = 1;
    g_hold_current_frame = (flags & TDOF_FRAME_FLAG_HOLD) != 0u;
    g_stream_idle_vsyncs = 0u;
}

static void record_frame(profile_frame_t *frame, uint16_t status, uint32_t arrived, uint32_t ready) {
    uint32_t now = profile_now();
    frame->status = status;
    frame->elapsed[PROFILE_PRESENT] = status == TDOF_STATUS_OK ? now - ready : 0u;
    frame->elapsed[PROFILE_TOTAL] = now - arrived;
    profile_record(frame);
}

static void activate_queued_frame(void) {
    uint32_t idx = g_queued_idx;
    uint16_t flags = g_queued_flags;
    uint32_t fmt = g_queued_fmt;
    int is_jpeg = g_queued_is_jpeg;
    g_queued_idx = UINT32_MAX;
    g_queued_flags = 0u;
    (void)display_activate_buffer(idx, fmt);
    mark_host_frame(flags);
    if (is_jpeg) {
        g_jpeg_presented++;
    }
    record_frame(&g_queued_profile, TDOF_STATUS_OK, g_queued_arrived, g_queued_ready);
}

static void poll_queued_frame(void) {
    if (display_poll_vsync() && g_queued_idx < DISP_FB_COUNT) {
        activate_queued_frame();
    }
}

static int finish_queued_frame(void) {
    uint32_t start = profile_now();
    while (g_queued_idx < DISP_FB_COUNT &&
           (uint32_t)(profile_now() - start) < PROFILE_TICK_HZ / 10u) {
        poll_queued_frame();
    }
    if (g_queued_idx >= DISP_FB_COUNT) {
        return 0;
    }
    display_set_queued_idx(UINT32_MAX);
    g_queued_idx = UINT32_MAX;
    g_queued_flags = 0u;
    record_frame(&g_queued_profile, TDOF_STATUS_JPEG_ERR, g_queued_arrived, g_queued_ready);
    return -1;
}

static void copy_str(char *dst, const char *src, uint32_t max_len) {
    uint32_t i = 0u;
    for (; i + 1u < max_len && src[i] != '\0'; ++i) {
        dst[i] = src[i];
    }
    for (; i < max_len; ++i) {
        dst[i] = '\0';
    }
}

static uint32_t sum_bytes(const uint8_t *buf, uint32_t len) {
    uint32_t s = 0u;
    for (uint32_t i = 0; i < len; ++i) {
        s += buf[i];
    }
    return s;
}

static int send_reply(
    uint16_t cmd, uint16_t status, uint32_t seq,
    uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3
) {
    tdof_reply_t *rep = (tdof_reply_t *)g_reply_buf;
    for (uint32_t i = 0; i < sizeof(g_reply_buf); ++i) {
        g_reply_buf[i] = 0u;
    }
    rep->magic = TDOF_REPLY_MAGIC;
    rep->cmd = cmd;
    rep->status = status;
    rep->seq = seq;
    rep->val0 = v0;
    rep->val1 = v1;
    rep->val2 = v2;
    rep->val3 = v3;
    copy_str(rep->fw_ver, FW_VERSION_STR, sizeof(rep->fw_ver));
    rep->capabilities = TDOF_CAP_FRAME_JPEG | TDOF_CAP_READ_MEM | TDOF_CAP_STATS |
                        TDOF_CAP_RECT_RAW | TDOF_CAP_RECT_JPEG | TDOF_CAP_TRIPLE_BUF |
                        TDOF_CAP_DASHBOARD | TDOF_CAP_USB_FS | TDOF_CAP_CONFIG | TDOF_CAP_API_V1;
    rep->usb_in_failures = usbd_in_failure_count();
    rep->usb_reattaches = usbd_reattach_count();
    return usbd_bulk_in_send(g_reply_buf, sizeof(g_reply_buf), 2000u);
}

static int in_range(uint32_t addr, uint32_t length, uint32_t base, uint32_t limit) {
    return length <= limit && addr >= base && addr - base <= limit - length;
}

static void read_memory(const tdof_cmd_t *cmd) {
    uint32_t addr = cmd->arg0;
    uint32_t length = cmd->arg1;
    int memory = length && length <= DISP_FB_BYTES && !(length & 511u) && !(addr & 3u) &&
         (in_range(addr, length, DISP_FB0_ADDR, DISP_FB_BYTES) ||
          in_range(addr, length, DISP_FB1_ADDR, DISP_FB_BYTES) ||
          in_range(addr, length, DISP_FB2_ADDR, DISP_FB_BYTES) ||
          in_range(addr, length, JPEG_CHROMA_DIAG_ADDR, JPEG_CHROMA_DIAG_BYTES));
    int register_read = (addr == PPU_TFT_BASE + 0x1e0u && length == 4u) ||
                        (addr == PPU_TFT_BASE + 0x1f8u && length == 8u);
    if (cmd->payload_len || (!memory && !register_read)) {
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, addr, length, 0u, 0u);
        return;
    }
    /* A queued frame may have been acknowledged just before this request. */
    (void)finish_queued_frame();
    uint32_t padded = memory ? length : PROFILE_PACKET;
    if (send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, length, padded, addr, 0u) != 0) {
        return;
    }
    if (register_read) {
        uint32_t *words = (uint32_t *)(void *)g_diag_buf;
        for (uint32_t i = 0u; i < PROFILE_PACKET / 4u; ++i) {
            words[i] = i < length / 4u ? REG32(addr + i * 4u) : 0u;
        }
        (void)usbd_bulk_in_send(g_diag_buf, PROFILE_PACKET, 2000u);
        return;
    }
    while (length) {
        uint32_t chunk = length > DIAG_CHUNK ? DIAG_CHUNK : length;
        if (usbd_bulk_in_send((const void *)(uintptr_t)addr, chunk, 2000u) != 0) {
            return;
        }
        addr += chunk;
        length -= chunk;
        (void)display_poll_vsync();
    }
}

static void send_stats(const tdof_cmd_t *cmd) {
    if (cmd->payload_len || (cmd->flags & ~TDOF_STATS_FLAG_RESET)) {
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, 0u, 0u, 0u, 0u);
        return;
    }
    (void)finish_queued_frame();
    uint32_t length = profile_prepare_stats(display_vsync_count(), arm_control(), g_diag_buf);
    if (send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, PROFILE_PACKET + length, 0u, 0u, 0u) != 0 ||
        usbd_bulk_in_send(g_diag_buf, PROFILE_PACKET, 2000u) != 0) {
        return;
    }
    for (uint32_t offset = 0u; offset < length; offset += PROFILE_PACKET) {
        profile_read_samples(offset, g_diag_buf);
        if (usbd_bulk_in_send(g_diag_buf, PROFILE_PACKET, 2000u) != 0) {
            return;
        }
    }
    if (cmd->flags & TDOF_STATS_FLAG_RESET) {
        profile_reset();
    }
}

static int receive_rect(const frame_rect_t *rect, uint32_t dest, uint32_t bytes, uint32_t wire,
                        int apply) {
    if (apply && rect->x == 0u && rect->width == DISP_FB_WIDTH && (bytes & 511u) == 0u) {
        uint32_t row_dest = dest + rect->y * DISP_FB_WIDTH * 2u;
        return usbd_bulk_out_recv((void *)(uintptr_t)row_dest, wire, 5000u, poll_queued_frame);
    }
    uint32_t *staging = (uint32_t *)(uintptr_t)DDR_RECT_SCRATCH_ADDR;
    for (uint32_t offset = 0u; offset < wire;) {
        uint32_t chunk = wire - offset > DIAG_CHUNK ? DIAG_CHUNK : wire - offset;
        if (usbd_bulk_out_recv(staging, chunk, 5000u, poll_queued_frame) != 0) {
            return -1;
        }
        if (apply) {
            uint32_t pixels = bytes - offset < chunk ? bytes - offset : chunk;
            frame_rect_copy((uint32_t *)(uintptr_t)dest, rect, offset, staging, pixels);
        }
        offset += chunk;
    }
    return 0;
}

static void handle_rect_raw(const tdof_cmd_t *cmd) {
    uint32_t arrived = profile_now();
    profile_frame_t trace = {.seq = cmd->seq, .cmd = cmd->cmd, .status = 0u,
                             .elapsed = {0u, 0u, 0u, 0u, 0u, 0u}};
    frame_rect_t rect = {
        .x = cmd->arg0 & 0xffffu, .y = cmd->arg0 >> 16,
        .width = cmd->arg1 & 0xffffu, .height = cmd->arg1 >> 16,
    };
    uint32_t bytes = frame_rect_bytes(&rect);
    uint32_t wire = cmd->payload_len;
    if (!wire || wire > DISP_FB_BYTES || (wire & 511u)) {
        record_frame(&trace, TDOF_STATUS_BAD_ARG, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, wire, 0u, 0u, 0u);
        return;
    }
    poll_queued_frame();
    uint32_t generation = display_scanout_generation();
    int begin = (cmd->flags & TDOF_RECT_FLAG_BEGIN) != 0u;
    int valid = bytes && ((bytes + 511u) & ~511u) == wire && cmd->arg2 == generation &&
                !(cmd->flags & ~TDOF_RECT_FLAG_BEGIN) &&
                (begin || (g_rect_target && g_rect_generation == generation));
    if (valid && begin) {
        g_rect_complete = display_back_buffer_age(DISP_FMT_VYUY) != 0u;
        g_rect_target = display_acquire_back_buffer(&g_rect_idx);
        g_rect_generation = generation;
    }
    if (receive_rect(&rect, g_rect_target, bytes, wire, valid) != 0) {
        g_rect_target = 0u;
        trace.elapsed[PROFILE_USB] = profile_now() - arrived;
        record_frame(&trace, TDOF_STATUS_DMA_ERR, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_DMA_ERR, cmd->seq, 0u, 0u, 0u, 0u);
    } else if (!valid) {
        record_frame(&trace, TDOF_STATUS_BAD_ARG, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, generation, 0u, 0u, 0u);
    } else {
        if (bytes == DISP_FB_BYTES) {
            g_rect_complete = 1;
        }
        uint32_t done = profile_now();
        trace.elapsed[PROFILE_USB] = done - arrived;
        record_frame(&trace, TDOF_STATUS_OK, arrived, done);
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, bytes, 0u, generation, g_rect_target);
    }
}

static void handle_rect_jpeg(const tdof_cmd_t *cmd) {
    uint32_t arrived = profile_now();
    profile_frame_t trace = {.seq = cmd->seq, .cmd = cmd->cmd, .status = 0u,
                             .elapsed = {0u, 0u, 0u, 0u, 0u, 0u}};
    frame_rect_t rect = {
        .x = cmd->arg0 & 0xffffu, .y = cmd->arg0 >> 16,
        .width = cmd->arg1 & 0xffffu, .height = cmd->arg1 >> 16,
    };
    uint32_t bytes = frame_rect_bytes(&rect);
    uint32_t wire = cmd->payload_len;
    uint32_t size = cmd->arg3;
    if (!wire || wire > TDOF_JPEG_MAX_BYTES || (wire & 511u)) {
        record_frame(&trace, TDOF_STATUS_BAD_ARG, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, wire, TDOF_JPEG_MAX_BYTES, 0u, 0u);
        return;
    }
    uint8_t *data = (uint8_t *)(uintptr_t)DDR_JPEG_ADDR;
    if (usbd_bulk_out_recv(data, wire, 5000u, poll_queued_frame) != 0) {
        trace.elapsed[PROFILE_USB] = profile_now() - arrived;
        record_frame(&trace, TDOF_STATUS_DMA_ERR, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_DMA_ERR, cmd->seq, 0u, 0u, 0u, 0u);
        return;
    }
    uint32_t received = profile_now();
    trace.elapsed[PROFILE_USB] = received - arrived;
    poll_queued_frame();
    uint32_t generation = display_scanout_generation();
    int begin = (cmd->flags & TDOF_RECT_FLAG_BEGIN) != 0u;
    int direct = (rect.x == 0u && rect.width == DISP_FB_WIDTH);
    int valid = bytes && size > wire - 512u && size <= wire && cmd->arg2 == generation &&
                !(cmd->flags & ~TDOF_RECT_FLAG_BEGIN) &&
                (direct || bytes <= DDR_RECT_SCRATCH_BYTES) &&
                (begin || (g_rect_target && g_rect_generation == generation));
    if (!valid) {
        record_frame(&trace, TDOF_STATUS_BAD_ARG, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, generation, bytes, 0u, 0u);
        return;
    }
    if (begin) {
        g_rect_complete = display_back_buffer_age(DISP_FMT_VYUY) != 0u;
        g_rect_target = display_acquire_back_buffer(&g_rect_idx);
        g_rect_generation = generation;
    }
    uint32_t decode_dest = direct ? (g_rect_target + rect.y * DISP_FB_WIDTH * 2u)
                                  : DDR_RECT_SCRATCH_ADDR;
    uint32_t hw_status = 0u;
    uint32_t decode_start = received, decode_end = received;
    int rc = jpeg_decode_region(data, size, rect.width, rect.height, decode_dest,
                                &hw_status, &decode_start, &decode_end);
    trace.elapsed[PROFILE_PREPARE] = decode_start - received;
    trace.elapsed[PROFILE_DECODE] = decode_end - decode_start;
    if (rc != 0) {
        uint16_t status = rc == -1 ? TDOF_STATUS_BAD_ARG : TDOF_STATUS_JPEG_ERR;
        record_frame(&trace, status, arrived, 0u);
        send_reply(cmd->cmd, status, cmd->seq, hw_status, 0u, 0u, 0u);
        return;
    }
    if (!direct) {
        frame_rect_copy((uint32_t *)(uintptr_t)g_rect_target, &rect, 0u,
                        (const uint32_t *)(uintptr_t)DDR_RECT_SCRATCH_ADDR, bytes);
    }
    if (bytes == DISP_FB_BYTES) {
        g_rect_complete = 1;
    }
    uint32_t done = profile_now();
    trace.elapsed[PROFILE_FINALIZE] = done - decode_end;
    record_frame(&trace, TDOF_STATUS_OK, arrived, done);
    send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, bytes, 0u, generation, g_rect_target);
}

static void handle_present(const tdof_cmd_t *cmd) {
    uint32_t arrived = profile_now();
    profile_frame_t trace = {.seq = cmd->seq, .cmd = cmd->cmd, .status = 0u,
                             .elapsed = {0u, 0u, 0u, 0u, 0u, 0u}};
    uint32_t allowed = TDOF_PRESENT_FLAG_QUERY | TDOF_FRAME_FLAG_VSYNC | TDOF_FRAME_FLAG_HOLD;
    if (cmd->payload_len || (cmd->flags & ~allowed)) {
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, 0u, 0u, 0u, 0u);
        return;
    }
    if (cmd->flags & TDOF_PRESENT_FLAG_QUERY) {
        (void)finish_queued_frame();
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, display_front_buffer_addr(),
                   display_back_buffer_age(DISP_FMT_VYUY), display_scanout_generation(),
                   display_buffer_addr(display_back_buffer_idx()));
        return;
    }
    poll_queued_frame();
    uint32_t generation = display_scanout_generation();
    if (!g_rect_target || !g_rect_complete || cmd->arg0 != generation ||
        g_rect_generation != generation) {
        record_frame(&trace, TDOF_STATUS_BAD_ARG, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, generation, 0u, 0u, 0u);
        return;
    }
    uint32_t idx = g_rect_idx;
    uint32_t committed_addr = g_rect_target;
    g_rect_target = 0u;
    if (finish_queued_frame() != 0) {
        record_frame(&trace, TDOF_STATUS_JPEG_ERR, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_JPEG_ERR, cmd->seq, generation, 0u, 0u, 0u);
        return;
    }
    display_mark_buffer_presented(idx, DISP_FMT_VYUY);
    g_frames_rx++;
    uint32_t ready = profile_now();
    trace.elapsed[PROFILE_PREPARE] = ready - arrived;
    if (cmd->flags & TDOF_FRAME_FLAG_VSYNC) {
        (void)display_poll_vsync();
        display_set_queued_idx(idx);
        g_queued_idx = idx;
        g_queued_flags = cmd->flags;
        g_queued_fmt = DISP_FMT_VYUY;
        g_queued_is_jpeg = 0;
        g_queued_arrived = arrived;
        g_queued_ready = ready;
        g_queued_profile = trace;
    } else {
        (void)display_activate_buffer(idx, DISP_FMT_VYUY);
        mark_host_frame(cmd->flags);
        record_frame(&trace, TDOF_STATUS_OK, arrived, ready);
    }
    send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, committed_addr,
               display_back_buffer_age(DISP_FMT_VYUY), display_scanout_generation(),
               display_buffer_addr(display_back_buffer_idx()));
}

static void render_and_present_dashboard(const tdof_cmd_t *cmd, uint32_t arrived, uint32_t val0_override,
                                         int use_drawn_as_val0) {
    profile_frame_t trace = {.seq = cmd->seq, .cmd = cmd->cmd, .status = 0u,
                             .elapsed = {0u, 0u, 0u, 0u, 0u, 0u}};
    poll_queued_frame();
    uint32_t back_idx = 0u;
    uint32_t back_addr = display_acquire_back_buffer(&back_idx);
    uint32_t render_start = profile_now();
    uint32_t drawn = dashboard_render_buffer(back_idx, back_addr);
    uint32_t render_end = profile_now();
    uint32_t render_ticks = render_end - render_start;
    trace.elapsed[PROFILE_PREPARE] = render_ticks;

    if (finish_queued_frame() != 0) {
        record_frame(&trace, TDOF_STATUS_JPEG_ERR, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_JPEG_ERR, cmd->seq, 0u, 0u, 0u, 0u);
        return;
    }
    display_mark_buffer_presented(back_idx, DISP_FMT_VYUY);
    g_frames_rx++;
    uint32_t ready = profile_now();
    if (cmd->flags & TDOF_FRAME_FLAG_VSYNC) {
        (void)display_poll_vsync();
        display_set_queued_idx(back_idx);
        g_queued_idx = back_idx;
        g_queued_flags = cmd->flags;
        g_queued_fmt = DISP_FMT_VYUY;
        g_queued_is_jpeg = 0;
        g_queued_arrived = arrived;
        g_queued_ready = ready;
        g_queued_profile = trace;
    } else {
        (void)display_activate_buffer(back_idx, DISP_FMT_VYUY);
        mark_host_frame(cmd->flags);
        record_frame(&trace, TDOF_STATUS_OK, arrived, ready);
    }
    send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq,
               use_drawn_as_val0 ? drawn : val0_override,
               back_addr, display_scanout_generation(), render_ticks);
}

static void handle_layout_select(const tdof_cmd_t *cmd) {
    uint32_t arrived = profile_now();
    uint32_t allowed = TDOF_FRAME_FLAG_VSYNC | TDOF_FRAME_FLAG_HOLD;
    if (cmd->payload_len || (cmd->flags & ~allowed) || dashboard_select_layout(cmd->arg0) != 0) {
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, cmd->arg0, 0u, 0u, 0u);
        return;
    }
    g_rect_target = 0u;
    if (cmd->arg0 == DASH_LAYOUT_NONE) {
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, 0u, display_front_buffer_addr(),
                   display_scanout_generation(), 0u);
        return;
    }
    render_and_present_dashboard(cmd, arrived, cmd->arg0, 0);
}

static void handle_widget_data(const tdof_cmd_t *cmd) {
    uint32_t arrived = profile_now();
    uint32_t allowed = TDOF_FRAME_FLAG_VSYNC | TDOF_FRAME_FLAG_HOLD;
    if (cmd->payload_len || (cmd->flags & ~allowed) ||
        dashboard_active_layout() == DASH_LAYOUT_NONE ||
        cmd->arg0 == 0u || cmd->arg0 > DASH_MAX_BATCH_ITEMS) {
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, cmd->arg0, dashboard_active_layout(), 0u, 0u);
        return;
    }
    const tdof_widget_item_t *items = (const tdof_widget_item_t *)(const void *)cmd->inline_data;
    if (dashboard_apply_items(items, cmd->arg0) < 0) {
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, cmd->arg0, 0u, 0u, 0u);
        return;
    }
    g_rect_target = 0u;
    render_and_present_dashboard(cmd, arrived, 0u, 1);
}

static int do_self_ota(uint32_t raw_len, uint32_t expected_sum) {
    if (raw_len == 0u || raw_len > DDR_OTA_MAX_BYTES || (raw_len & 511u) != 0u) {
        return TDOF_STATUS_BAD_ARG;
    }
    const uint8_t *src = (const uint8_t *)(uintptr_t)DDR_OTA_ADDR;
    uint32_t actual_sum = sum_bytes(src, raw_len);
    if (actual_sum != expected_sum) {
        uart1_puts("[OTA] Checksum mismatch!\n");
        return TDOF_STATUS_CHECKSUM_ERR;
    }

    uint32_t sectors_4k = (raw_len + 4095u) >> 12;
    for (uint32_t s = 0; s < sectors_4k; ++s) {
        if (spiflash_erase_4k(FLASH_APP1_ADDR + s * 4096u) != 0) {
            return TDOF_STATUS_FLASH_ERR;
        }
    }
    if (spiflash_program(FLASH_APP1_ADDR, src, raw_len) != 0) {
        return TDOF_STATUS_FLASH_ERR;
    }

    /* Verify written image against DDR */
    uint8_t vbuf[256];
    for (uint32_t off = 0; off < raw_len; off += 256u) {
        uint32_t chunk = (raw_len - off < 256u) ? (raw_len - off) : 256u;
        if (spiflash_read(FLASH_APP1_ADDR + off, vbuf, chunk) != 0) {
            return TDOF_STATUS_FLASH_ERR;
        }
        for (uint32_t k = 0; k < chunk; ++k) {
            if (vbuf[k] != src[off + k]) {
                return TDOF_STATUS_FLASH_ERR;
            }
        }
    }

    (void)boot_ab_clear_state();
    if (boot_ab_set_custom_active(raw_len >> 9) != 0) {
        return TDOF_STATUS_FLASH_ERR;
    }
    return TDOF_STATUS_OK;
}

static void handle_jpeg(const tdof_cmd_t *cmd) {
    uint32_t arrived = profile_now();
    profile_frame_t trace = {.seq = cmd->seq, .cmd = cmd->cmd, .status = 0u,
                             .elapsed = {0u, 0u, 0u, 0u, 0u, 0u}};
    uint32_t len = cmd->payload_len;
    uint32_t size = cmd->arg0;
    if (len == 0u || len > TDOF_JPEG_MAX_BYTES || (len & 511u) != 0u) {
        record_frame(&trace, TDOF_STATUS_BAD_ARG, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, len, TDOF_JPEG_MAX_BYTES, 0u, 0u);
        return;
    }
    /* Triple buffering: receive and decode the next JPEG into the free 3rd buffer
     * while the previous frame waits for VSYNC.
     */
    uint8_t *data = (uint8_t *)(uintptr_t)DDR_JPEG_ADDR;
    if (usbd_bulk_out_recv(data, len, 5000u, poll_queued_frame) != 0) {
        trace.elapsed[PROFILE_USB] = profile_now() - arrived;
        record_frame(&trace, TDOF_STATUS_DMA_ERR, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_DMA_ERR, cmd->seq, 2u, 0u, 0u, 0u);
        return;
    }
    uint32_t received = profile_now();
    trace.elapsed[PROFILE_USB] = received - arrived;
    if (size <= len - 512u || size > len) {
        record_frame(&trace, TDOF_STATUS_BAD_ARG, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, size, len, 0u, 0u);
        return;
    }
    poll_queued_frame();
    uint32_t back_idx = 0u;
    uint32_t back = display_acquire_back_buffer(&back_idx);
    uint32_t hw_status = 0u;
    uint32_t decode_start = received, decode_end = received;
    int rc = jpeg_decode_frame(data, size, back, &hw_status, &decode_start, &decode_end);
    trace.elapsed[PROFILE_PREPARE] = decode_start - received;
    trace.elapsed[PROFILE_DECODE] = decode_end - decode_start;
    if (rc != 0) {
        uint16_t status = rc == -1 ? TDOF_STATUS_BAD_ARG : TDOF_STATUS_JPEG_ERR;
        record_frame(&trace, status, arrived, 0u);
        send_reply(cmd->cmd, status, cmd->seq, hw_status, 0u, 0u, 0u);
        return;
    }
    uint32_t checksum = (cmd->flags & TDOF_FRAME_FLAG_CHECKSUM) ? sum_bytes(data, len) : 0u;
    if (finish_queued_frame() != 0) {
        record_frame(&trace, TDOF_STATUS_JPEG_ERR, arrived, 0u);
        send_reply(cmd->cmd, TDOF_STATUS_JPEG_ERR, cmd->seq, 0u, 0u, 0u, 0u);
        return;
    }
    display_mark_buffer_presented(back_idx, DISP_FMT_VYUY);
    g_frames_rx++;
    /* Discard any VSYNC that happened before this buffer was ready. */
    (void)display_poll_vsync();
    uint32_t ready = profile_now();
    trace.elapsed[PROFILE_FINALIZE] = ready - decode_end;
    if (cmd->flags & TDOF_FRAME_FLAG_VSYNC) {
        display_set_queued_idx(back_idx);
        g_queued_idx = back_idx;
        g_queued_flags = cmd->flags;
        g_queued_fmt = DISP_FMT_VYUY;
        g_queued_is_jpeg = 1;
        g_queued_arrived = arrived;
        g_queued_ready = ready;
        g_queued_profile = trace;
    } else {
        (void)display_activate_buffer(back_idx, DISP_FMT_VYUY);
        mark_host_frame(cmd->flags);
        g_jpeg_presented++;
        record_frame(&trace, TDOF_STATUS_OK, arrived, ready);
    }
    send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, len, checksum, g_frames_rx, back);
}

static uint32_t boot_state_bits(const boot_ab_info_t *ab) {
    return (ab->confirmed ? TDOF_BOOT_CONFIRMED : 0u) |
           (ab->trusted ? TDOF_BOOT_TRUSTED : 0u) |
           (ab->soft_rescue ? TDOF_BOOT_SOFT_RESCUED : 0u);
}

static void handle_get_config(const tdof_cmd_t *cmd, const boot_ab_info_t *ab) {
    const settings_t *saved = settings_get();
    /* val0 = active refresh mode | saved mode << 8 | active Hz << 16
     * val1 = current brightness | saved boot brightness << 16
     * val2 = current idle timeout (ms), val3 = boot-state bits | Bulk IN packet limit << 16
     */
    send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq,
               display_refresh_mode() | ((uint32_t)saved->refresh_mode << 8) |
                   (display_refresh_hz() << 16),
               g_brightness | ((uint32_t)saved->boot_brightness << 16),
               g_idle_timeout_ms, boot_state_bits(ab) | (usbd_in_packet_limit() << 16));
}

static void handle_set_config(const tdof_cmd_t *cmd) {
    uint32_t key = cmd->arg0;
    uint32_t value = cmd->arg1;
    int persist = (cmd->flags & TDOF_CONFIG_FLAG_PERSIST) != 0u;
    /* A volatile change only affects this boot, so the configured (boot) values stay as saved.
     * The refresh rate only applies at boot, so it must be persisted.
     */
    if (key == SETTINGS_KEY_IN_PACKET) {
        int ok = !cmd->payload_len && !persist && usbd_set_in_packet_limit(value) == 0;
        send_reply(cmd->cmd, ok ? TDOF_STATUS_OK : TDOF_STATUS_BAD_ARG, cmd->seq, key, value, 0u, 0u);
        return;
    }
    settings_t saved = *settings_get();
    int bad = cmd->payload_len || (cmd->flags & ~TDOF_CONFIG_FLAG_PERSIST) ||
              (!persist && key == SETTINGS_KEY_REFRESH_MODE) || settings_set(key, value) != 0;
    if (!persist) {
        settings_restore(&saved);
    }
    if (bad) {
        send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, key, value, 0u, 0u);
        return;
    }
    uint32_t reboot_needed = 0u;
    if (key == SETTINGS_KEY_BOOT_BRIGHTNESS) {
        g_brightness = value;
        backlight_set(value);
    } else if (key == SETTINGS_KEY_IDLE_TIMEOUT_MS) {
        g_idle_timeout_ms = value;
        g_hold_current_frame = 0;
        reset_stream_idle_timer();
    } else if (key == SETTINGS_KEY_REFRESH_MODE) {
        reboot_needed = value != display_refresh_mode();
    }
    if (persist && settings_save() != 0) {
        send_reply(cmd->cmd, TDOF_STATUS_FLASH_ERR, cmd->seq, key, value, reboot_needed, 0u);
        return;
    }
    send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, key, value, reboot_needed, 0u);
}

static int command_draws(uint16_t cmd) {
    switch (cmd) {
    case TDOF_CMD_BULK_BENCH:
    case TDOF_CMD_FRAME_RAW:
    case TDOF_CMD_FRAME_JPEG:
    case TDOF_CMD_TEST_PATTERN:
    case TDOF_CMD_FILL:
    case TDOF_CMD_RECT_RAW:
    case TDOF_CMD_PRESENT:
    case TDOF_CMD_RECT_JPEG:
    case TDOF_CMD_WIDGET_DATA:
    case TDOF_CMD_LAYOUT_SELECT:
    case TDOF_CMD_SELF_OTA:
        return 1;
    default:
        return 0;
    }
}

static void handle_command(const tdof_cmd_t *cmd, boot_ab_info_t *ab) {
    if (cmd->magic != TDOF_CMD_MAGIC) {
        send_reply(cmd->cmd, TDOF_STATUS_BAD_MAGIC, cmd->seq, cmd->magic, 0u, 0u, 0u);
        return;
    }
    if (command_draws(cmd->cmd)) {
        g_standby_active = 0; /* host content owns the buffers now */
        g_stream_idle_vsyncs = 0u;
    }
    switch (cmd->cmd) {
    case TDOF_CMD_PING:
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, cmd->arg0 ^ 0xA5A55A5Au, ab->seq,
                   g_frames_rx, g_jpeg_presented);
        break;

    case TDOF_CMD_INFO:
        /* val0 = (width<<16)|height, val1 = (brightness<<16)|target_fps,
         * val2 = (boot_seq<<16)|confirmed, val3 = the native frame size in bytes
         */
        send_reply(
            cmd->cmd, TDOF_STATUS_OK, cmd->seq,
            (1920u << 16) | 462u,
            (g_brightness << 16) | (g_target_fps & 0xFFFFu),
            ((ab->seq & 0xFFFFu) << 16) | (uint32_t)ab->confirmed,
            DISP_FB_BYTES
        );
        break;

    case TDOF_CMD_GET_CONFIG:
        handle_get_config(cmd, ab);
        break;

    case TDOF_CMD_SET_CONFIG:
        handle_set_config(cmd);
        break;

    case TDOF_CMD_SET_BRIGHTNESS:
        if (cmd->arg0 > 100u) {
            send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, cmd->arg0, 0u, 0u, 0u);
            break;
        }
        g_brightness = cmd->arg0;
        backlight_set(g_brightness);
        if (g_showing_host_frame) {
            reset_stream_idle_timer();
        }
        uart1_puts("[PROTO] PWM7 brightness=");
        uart1_put_u32(g_brightness);
        uart1_puts("%\n");
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, g_brightness, 0u, 0u, 0u);
        break;

    case TDOF_CMD_SET_DISPLAY_CFG:
        if ((cmd->flags & TDOF_CFG_FLAG_SET_IDLE_TIMEOUT) != 0u) {
            if (cmd->arg2 > TDOF_MAX_IDLE_TIMEOUT_MS) {
                send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, cmd->arg2, TDOF_MAX_IDLE_TIMEOUT_MS, 0u, 0u);
                break;
            }
            g_idle_timeout_ms = cmd->arg2;
            g_hold_current_frame = 0;
            reset_stream_idle_timer();
        }
        if ((cmd->flags & TDOF_CFG_FLAG_IDLE_ONLY) == 0u) {
            g_target_fps = (cmd->arg0 == 0u || cmd->arg0 > 120u) ? 30u : cmd->arg0;
            g_display_flags = cmd->arg1;
        }
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, g_target_fps, g_display_flags, g_idle_timeout_ms, 0u);
        break;

    case TDOF_CMD_FRAME_JPEG:
        g_rect_target = 0u;
        dashboard_invalidate_all_buffers();
        handle_jpeg(cmd);
        break;

    case TDOF_CMD_READ_MEM:
        read_memory(cmd);
        break;

    case TDOF_CMD_STATS:
        send_stats(cmd);
        break;

    case TDOF_CMD_RECT_RAW:
        dashboard_invalidate_all_buffers();
        handle_rect_raw(cmd);
        break;

    case TDOF_CMD_IN_TEST: {
        /* Pattern byte i = (i * 7 + arg1) & 0xFF, staged in uncached scratch DDR. */
        uint32_t len = cmd->arg0;
        if (cmd->payload_len || len == 0u || len > DIAG_CHUNK) {
            send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, len, DIAG_CHUNK, 0u, 0u);
            break;
        }
        uint8_t *buf = (uint8_t *)(uintptr_t)DDR_RECT_SCRATCH_ADDR;
        for (uint32_t i = 0; i < len; ++i) {
            buf[i] = (uint8_t)(i * 7u + cmd->arg1);
        }
        g_rect_target = 0u;
        if (send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, len, 0u, 0u, 0u) == 0) {
            int rc = usbd_bulk_in_send(buf, len, 2000u);
            if (rc != 0) {
                uart1_puts("[PROTO] IN_TEST send failed\n");
            }
        }
        break;
    }

    case TDOF_CMD_PRESENT:
        handle_present(cmd);
        break;

    case TDOF_CMD_RECT_JPEG:
        dashboard_invalidate_all_buffers();
        handle_rect_jpeg(cmd);
        break;

    case TDOF_CMD_WIDGET_DATA:
        handle_widget_data(cmd);
        break;

    case TDOF_CMD_LAYOUT_SELECT:
        handle_layout_select(cmd);
        break;

    case TDOF_CMD_BULK_BENCH:
    case TDOF_CMD_FRAME_RAW: {
        g_rect_target = 0u;
        dashboard_invalidate_all_buffers();
        uint32_t arrived = profile_now();
        profile_frame_t trace = {.seq = cmd->seq, .cmd = cmd->cmd, .status = 0u,
                                 .elapsed = {0u, 0u, 0u, 0u, 0u, 0u}};
        uint32_t len = cmd->payload_len;
        uint32_t max_len = DISP_FB_BYTES;
        if (len == 0u || len > max_len || (len & 511u) != 0u ||
            (cmd->cmd == TDOF_CMD_FRAME_RAW && len != DISP_FB_BYTES)) {
            record_frame(&trace, TDOF_STATUS_BAD_ARG, arrived, 0u);
            send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, len, max_len, 0u, 0u);
            break;
        }
        /* The newer raw frame supersedes an outstanding queued frame if VSYNC has stalled. */
        (void)finish_queued_frame();
        uint32_t back_idx = 0u;
        uint32_t dst_addr = display_acquire_back_buffer(&back_idx);
        if (usbd_bulk_out_recv((void *)(uintptr_t)dst_addr, len, 5000u, poll_queued_frame) != 0) {
            trace.elapsed[PROFILE_USB] = profile_now() - arrived;
            record_frame(&trace, TDOF_STATUS_DMA_ERR, arrived, 0u);
            send_reply(cmd->cmd, TDOF_STATUS_DMA_ERR, cmd->seq, 2u, 0u, 0u, 0u);
            break;
        }
        uint32_t received = profile_now();
        trace.elapsed[PROFILE_USB] = received - arrived;
        g_frames_rx++;
        uint32_t csum = 0u;
        if ((cmd->flags & TDOF_FRAME_FLAG_CHECKSUM) != 0u) {
            csum = sum_bytes((const uint8_t *)(uintptr_t)dst_addr, len);
        }
        uint32_t ready = profile_now();
        trace.elapsed[PROFILE_FINALIZE] = ready - received;
        if (cmd->cmd == TDOF_CMD_FRAME_RAW) {
            /* Zero-copy buffer flip directly onto MIPI DSI scanout! */
            dst_addr = display_commit_buffer(back_idx, (cmd->flags & TDOF_FRAME_FLAG_VSYNC) != 0u,
                                             g_display_flags & 0xFu);
            mark_host_frame(cmd->flags);
            (void)display_poll_vsync();
        }
        record_frame(&trace, TDOF_STATUS_OK, arrived, ready);
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, len, csum, g_frames_rx, dst_addr);
        break;
    }

    case TDOF_CMD_TEST_PATTERN:
    case TDOF_CMD_FILL: {
        g_rect_target = 0u;
        dashboard_invalidate_all_buffers();
        if (cmd->cmd == TDOF_CMD_FILL && cmd->arg0 > 0xFFFFu) {
            send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, cmd->arg0, 0u, 0u, 0u);
            break;
        }
        int wait_vsync = (cmd->flags & TDOF_FRAME_FLAG_VSYNC) != 0u;
        (void)finish_queued_frame();
        uint32_t arrived = profile_now();
        uint32_t shown;
        if (cmd->cmd == TDOF_CMD_FILL) {
            uint32_t back_idx = 0u;
            uint32_t back = display_acquire_back_buffer(&back_idx);
            display_fill(back, (uint16_t)cmd->arg0);
            uint32_t ready = profile_now();
            shown = display_commit_buffer(back_idx, wait_vsync, DISP_FMT_RGB565);
            profile_frame_t trace = {.seq = cmd->seq, .cmd = cmd->cmd, .status = 0u,
                                     .elapsed = {0u, ready - arrived, 0u, 0u, 0u, 0u}};
            record_frame(&trace, TDOF_STATUS_OK, arrived, ready);
        } else {
            shown = display_present_test_pattern(cmd->arg0, wait_vsync);
        }
        /* A test frame stays while the host is connected and gives way to the
         * standby page after the host leaves, like a HOLD frame. */
        mark_host_frame(TDOF_FRAME_FLAG_HOLD);
        reset_stream_idle_timer();
        g_frames_rx++;
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, cmd->arg0, g_frames_rx, shown, 0u);
        break;
    }

    case TDOF_CMD_CONFIRM_BOOT:
        if (boot_ab_confirm_healthy(ab) == 0) {
            uart1_puts("[PROTO] Boot confirmed healthy (persistent App1).\n");
            send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, ab->seq, 1u, 0u, 0u);
        } else {
            send_reply(cmd->cmd, TDOF_STATUS_FLASH_ERR, cmd->seq, ab->seq, 0u, 0u, 0u);
        }
        break;

    case TDOF_CMD_REBOOT_STOCK:
        uart1_puts("[PROTO] CMD_REBOOT_STOCK received! Replying OK then switching to Stock App0...\n");
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, 0u, 0u, 0u, 0u);
        delay_ms(80u);
        usbd_disconnect();
        delay_ms(40u);
        boot_ab_switch_to_stock(); /* Does not return */
        break;

    case TDOF_CMD_REBOOT:
        /* A trusted image that answers USB is healthy; confirm so the restart is not
         * counted as a failed boot. A fresh image must be confirmed by the host first.
         */
        if (!ab->confirmed && !ab->trusted) {
            /* Restarting would count as a failed boot and fall back to stock. */
            send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, 0u, 0u, 0u, 0u);
            break;
        }
        if (!ab->confirmed) {
            (void)boot_ab_confirm_healthy(ab);
        }
        send_reply(cmd->cmd, TDOF_STATUS_OK, cmd->seq, ab->confirmed, 0u, 0u, 0u);
        uart1_puts("[PROTO] CMD_REBOOT -> restarting App1\n");
        delay_ms(80u);
        usbd_disconnect();
        delay_ms(40u);
        soc_watchdog_reboot();
        break;

    case TDOF_CMD_SELF_OTA: {
        g_rect_target = 0u;
        uint32_t raw_len = cmd->payload_len;
        uint32_t expected_sum = cmd->arg0;
        if (raw_len == 0u || raw_len > DDR_OTA_MAX_BYTES || (raw_len & 511u) != 0u) {
            send_reply(cmd->cmd, TDOF_STATUS_BAD_ARG, cmd->seq, raw_len, 0u, 0u, 0u);
            break;
        }
        (void)finish_queued_frame();
        if (display_front_buffer_addr() == DISP_FB2_ADDR) {
            (void)display_activate_buffer(0u, DISP_FMT_RGB565);
            delay_ms(25u);
        }
        if (usbd_bulk_out_recv((void *)(uintptr_t)DDR_OTA_ADDR, raw_len, 10000u, poll_queued_frame) != 0) {
            send_reply(cmd->cmd, TDOF_STATUS_DMA_ERR, cmd->seq, 0u, 0u, 0u, 0u);
            break;
        }
        int ota_rc = do_self_ota(raw_len, expected_sum);
        send_reply(cmd->cmd, (uint16_t)ota_rc, cmd->seq, raw_len, expected_sum, 0u, 0u);
        if (ota_rc == TDOF_STATUS_OK) {
            uart1_puts("[PROTO] Self-OTA OK! Rebooting into new App1...\n");
            delay_ms(80u);
            usbd_disconnect();
            delay_ms(40u);
            soc_watchdog_reboot();
        }
        break;
    }

    default:
        send_reply(cmd->cmd, TDOF_STATUS_BAD_CMD, cmd->seq, cmd->cmd, 0u, 0u, 0u);
        break;
    }
}

void proto_run_loop(boot_ab_info_t *ab, uint32_t idle_rescue_ms, uint32_t auto_confirm_ms) {
    int armed_cmd = 0;
    uint32_t loop_start = profile_now();
    uint32_t last_host = loop_start;
    const uint32_t rescue_limit = (uint32_t)(((uint64_t)idle_rescue_ms * PROFILE_TICK_HZ) / 1000u);
    const uint32_t confirm_after = (uint32_t)(((uint64_t)auto_confirm_ms * PROFILE_TICK_HZ) / 1000u);
    const uint32_t reenum_limit = (uint32_t)(((uint64_t)TDOF_USB_REENUM_MS * PROFILE_TICK_HZ) / 1000u);
    int recovering = 0;
    uint32_t recover_resets = 0u;
    uint32_t recover_start = 0u;
    /* A host-requested init variant is a trial: if the host has not configured the
     * device within TDOF_USB_TRIAL_MS, go back to the previous variant (0.15). */
    const uint32_t trial_limit = (uint32_t)(((uint64_t)TDOF_USB_TRIAL_MS * PROFILE_TICK_HZ) / 1000u);
    int trial = 0;
    uint32_t trial_prev = 0u;
    uint32_t trial_start = 0u;
#ifndef TDOF_USB_DIAG
    /* Enumeration watchdog (1.2), see TDOF_USB_ENUM_* in proto.h. */
    const uint32_t nosetup_limit = (uint32_t)(((uint64_t)TDOF_USB_ENUM_NOSETUP_MS * PROFILE_TICK_HZ) / 1000u);
    uint32_t enum_resets = usbd_bus_reset_count();
    uint32_t enum_setups = usbd_setup_count();
    uint32_t enum_reset_t = 0u;
    int enum_watch = 0;
    uint32_t enum_unconf_resets = 0u;
    uint32_t enum_kicks = 0u;
#endif
    g_brightness = settings_get()->boot_brightness;
    g_idle_timeout_ms = settings_get()->idle_timeout_ms;
    standby_reset();

    for (;;) {
        int cfg = usbd_poll();
        usbd_diag_drain();

        if (cfg && !armed_cmd) {
            if (usbd_bulk_out_start(g_cmd_buf, sizeof(g_cmd_buf)) == 0) {
                armed_cmd = 1;
                uart1_puts("[PROTO] EP9 Bulk OUT armed (512B cmd ready)\n");
            }
        } else if (!cfg) {
            armed_cmd = 0;
        }

        if (armed_cmd && usbd_bulk_out_done()) {
            armed_cmd = 0;
            const tdof_cmd_t *cmd = (const tdof_cmd_t *)g_cmd_buf;
            handle_command(cmd, ab);
            if (cmd->magic == TDOF_CMD_MAGIC) {
                last_host = profile_now();
            }
            /* Immediately re-arm for next command */
            if (usbd_is_configured() && usbd_bulk_out_start(g_cmd_buf, sizeof(g_cmd_buf)) == 0) {
                armed_cmd = 1;
            }
        }

        /* USB recovery. A Bulk IN the host gave up on can leave the link wedged (seen on
         * Windows and macOS: later replies fail and Bulk OUT stops). Re-attach so both
         * sides start clean; if the host does not re-enumerate (no bus reset) a confirmed
         * image reboots as a last resort. Since 0.14 the host can also ask for this over
         * EP0 (vendor request 0x54), e.g. when Bulk OUT is dead but EP0 still answers.
         */
        uint32_t reattach_req = usbd_take_reattach_request();
        int in_failed = usbd_take_in_failure();
        if (reattach_req || in_failed) {
            if (reattach_req) {
                /* Let the EP0 status stage finish before dropping off the bus. */
                uint32_t t0 = profile_now();
                while ((uint32_t)(profile_now() - t0) < PROFILE_TICK_HZ / 50u) {
                    (void)usbd_poll();
                }
                uint32_t want = reattach_req & 0xFFu;
                if (want != 0xFFu && want != usbd_init_variant()) {
                    uint32_t prev = usbd_init_variant();
                    if (usbd_set_init_variant(want) == 0) {
                        trial = 1;
                        trial_prev = prev;
                        trial_start = profile_now();
                    }
                }
                uart1_puts("[PROTO] Host asked for USB re-attach\n");
            } else {
                uart1_puts("[PROTO] Bulk IN failed -> USB re-attach\n");
            }
            usbd_reattach(TDOF_USB_REATTACH_OFF_MS);
            armed_cmd = 0;
            recovering = 1;
            recover_resets = usbd_bus_reset_count();
            recover_start = profile_now();
        }
        if (trial) {
            if (usbd_is_configured()) {
                trial = 0;
            } else if ((uint32_t)(profile_now() - trial_start) >= trial_limit) {
                trial = 0;
                uart1_puts("[PROTO] USB init variant not configured -> reverting\n");
                (void)usbd_set_init_variant(trial_prev);
                usbd_reattach(TDOF_USB_REATTACH_OFF_MS);
                armed_cmd = 0;
                recovering = 1;
                recover_resets = usbd_bus_reset_count();
                recover_start = profile_now();
            }
        }
#ifndef TDOF_USB_DIAG
        if (usbd_is_configured()) {
            enum_watch = 0;
            enum_unconf_resets = 0u;
            enum_kicks = 0u;
            enum_resets = usbd_bus_reset_count();
        } else if (!trial) {
            uint32_t now = profile_now();
            uint32_t resets = usbd_bus_reset_count();
            if (resets != enum_resets) {
                enum_unconf_resets += resets - enum_resets;
                enum_resets = resets;
                enum_setups = usbd_setup_count();
                enum_reset_t = now;
                enum_watch = 1;
            }
            const char *why = (const char *)0;
            if (enum_watch && usbd_setup_count() == enum_setups &&
                (uint32_t)(now - enum_reset_t) >= nosetup_limit) {
                why = "no SETUP after bus reset";
            } else if (enum_unconf_resets >= TDOF_USB_ENUM_MAX_RESETS) {
                why = "bus resets without configuration";
            }
            if (why) {
                enum_watch = 0;
                enum_unconf_resets = 0u;
                enum_kicks++;
                uart1_puts("[PROTO] USB enumeration stuck (");
                uart1_puts(why);
                if (enum_kicks > TDOF_USB_ENUM_MAX_KICKS && ab->confirmed) {
                    uart1_puts(") -> watchdog reboot\n");
                    usbd_disconnect();
                    delay_ms(40u);
                    soc_watchdog_reboot();
                }
                uart1_puts(") -> USB re-attach\n");
                usbd_reattach(TDOF_USB_REATTACH_OFF_MS);
                armed_cmd = 0;
                enum_resets = usbd_bus_reset_count();
            }
        }
#endif
        if (recovering) {
            if (usbd_bus_reset_count() != recover_resets) {
                recovering = 0;
                uart1_puts("[PROTO] Host re-enumerated after re-attach\n");
            } else if (profile_now() - recover_start >= reenum_limit) {
                recovering = 0;
                if (ab->confirmed) {
                    uart1_puts("[PROTO] No re-enumeration -> watchdog reboot\n");
                    usbd_disconnect();
                    delay_ms(40u);
                    soc_watchdog_reboot();
                }
            }
        }

        /* Return to the standby page after the host stops streaming (VSYNC-timed debounce).
         * Commands that touched the buffers without showing a frame (bench, PRESENT
         * query, a cancelled transfer) also hand the screen back after the default
         * timeout, so the status page never stays frozen. */
        if (display_poll_vsync()) {
            uint32_t idle_limit = 0u;
            if (g_queued_idx < DISP_FB_COUNT) {
                activate_queued_frame();
            } else if (g_showing_host_frame && g_idle_timeout_ms > 0u && (!g_hold_current_frame || !cfg)) {
                idle_limit = idle_timeout_vsync_limit(g_idle_timeout_ms);
            } else if (!g_showing_host_frame && !g_standby_active) {
                idle_limit = idle_timeout_vsync_limit(TDOF_DEFAULT_IDLE_TIMEOUT_MS);
            } else {
                g_stream_idle_vsyncs = 0u;
                if (g_standby_active && !g_showing_host_frame) {
                    uint32_t state = STANDBY_WAITING, countdown = 0u;
                    if (rescue_limit && !ab->confirmed && !ab->trusted) {
                        uint32_t idle = profile_now() - last_host;
                        uint32_t left = idle < rescue_limit ? rescue_limit - idle : 0u;
                        state = STANDBY_CONFIRM;
                        countdown = (left + PROFILE_TICK_HZ - 1u) / PROFILE_TICK_HZ;
                    } else if (cfg) {
                        state = usbd_is_high_speed() ? STANDBY_USB_HS : STANDBY_USB_FS;
                    }
                    standby_set_status(state, countdown);
                    standby_tick(); /* right after VSYNC, so the small redraw lands before scanout */
                }
            }
            if (idle_limit && ++g_stream_idle_vsyncs >= idle_limit) {
                g_rect_target = 0u;
                dashboard_invalidate_all_buffers();
                uart1_puts("[PROTO] Stream idle timeout -> returning to standby screen.\n");
                standby_reset();
                (void)display_present_idle_screen(1);
                g_standby_active = 1;
                g_showing_host_frame = 0;
                g_hold_current_frame = 0;
                g_stream_idle_vsyncs = 0u;
            }
        }

        /* Trusted image: running this long without a hang counts as a healthy boot. */
        if (ab->trusted && !ab->confirmed && profile_now() - loop_start >= confirm_after) {
            if (boot_ab_confirm_healthy(ab) == 0) {
                uart1_puts("[PROTO] Trusted image auto-confirmed.\n");
            } else {
                loop_start = profile_now(); /* retry later */
            }
        }

        /* Bring-up auto-rescue: if host hasn't confirmed boot or talked within timeout, return to Stock App0 */
        if (rescue_limit && !ab->confirmed && profile_now() - last_host >= rescue_limit) {
            uart1_puts("[PROTO] Idle rescue timeout reached (unconfirmed boot) -> returning to Stock App0!\n");
            usbd_disconnect();
            delay_ms(40u);
            boot_ab_switch_to_stock();
        }
    }
}
