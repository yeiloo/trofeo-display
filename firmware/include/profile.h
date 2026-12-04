#ifndef TROFEO_PROFILE_H
#define TROFEO_PROFILE_H

#include <stdint.h>

#define PROFILE_TICK_HZ 667968u /* SYSCLK / 256, rounded down */
#define PROFILE_WINDOW 256u
#define PROFILE_PACKET 512u
#define PROFILE_MAGIC 0x31535254u /* "TRS1" */
#define USB_DMA_BUFFER __attribute__((section(".usb_dma"), aligned(64)))

enum profile_stage {
    PROFILE_USB, PROFILE_PREPARE, PROFILE_DECODE, PROFILE_FINALIZE,
    PROFILE_PRESENT, PROFILE_TOTAL, PROFILE_STAGE_COUNT
};

typedef struct {
    uint32_t seq;
    uint16_t cmd;
    uint16_t status;
    uint32_t elapsed[PROFILE_STAGE_COUNT];
} profile_frame_t;

void profile_clock_init(void);
uint32_t profile_now(void);
void profile_record(const profile_frame_t *frame);
uint32_t profile_prepare_stats(uint32_t vsyncs, uint32_t cpu_control, uint8_t *packet);
void profile_read_samples(uint32_t offset, uint8_t *packet);
void profile_reset(void);

#endif
