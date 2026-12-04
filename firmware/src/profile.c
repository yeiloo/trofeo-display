#include "profile.h"
#include "gp328xxa_regs.h"

#define TIMER3_CONTROL REG32(TIMER_PWM_BASE + 0x60u)
#define TIMER3_PRELOAD REG32(TIMER_PWM_BASE + 0x68u)
#define TIMER3_COUNTER REG32(TIMER_PWM_BASE + 0x70u)

typedef struct {
    uint32_t count;
    uint32_t max;
    uint64_t total;
} profile_stage_t;

typedef struct {
    uint32_t magic;
    uint32_t tick_hz;
    uint32_t timestamp;
    uint32_t vsyncs;
    uint32_t frames;
    uint32_t errors;
    uint32_t samples;
    uint32_t cpu_control;
    profile_stage_t stages[PROFILE_STAGE_COUNT];
} profile_stats_t;

_Static_assert(sizeof(profile_frame_t) == 32u, "phase 2 trace record wire size");
_Static_assert(sizeof(profile_stats_t) == 128u, "phase 2 trace header wire size");

static uint16_t last_counter;
static uint32_t ticks;
static uint32_t next_frame;
static profile_stats_t stats;
static profile_frame_t samples[PROFILE_WINDOW];

void profile_clock_init(void) {
    /* Timer3 runs free as the delay and profiling clock. */
    TIMER3_PRELOAD = 0u;
    TIMER3_CONTROL = (TIMER3_CONTROL & 0xffff0000u) | 0x2061u;
    last_counter = (uint16_t)TIMER3_COUNTER;
}

uint32_t profile_now(void) {
    uint16_t current = (uint16_t)TIMER3_COUNTER;
    ticks += (uint16_t)(current - last_counter);
    last_counter = current;
    return ticks;
}

void profile_record(const profile_frame_t *frame) {
    samples[next_frame] = *frame;
    next_frame = (next_frame + 1u) % PROFILE_WINDOW;
    if (stats.samples < PROFILE_WINDOW) {
        stats.samples++;
    }
    stats.frames++;
    stats.errors += frame->status != 0u;
    for (unsigned i = 0; i < PROFILE_STAGE_COUNT; ++i) {
        uint32_t duration = frame->elapsed[i];
        if (duration) {
            profile_stage_t *stage = &stats.stages[i];
            stage->count++;
            stage->total += duration;
            if (duration > stage->max) {
                stage->max = duration;
            }
        }
    }
}

static void copy_packet(uint8_t *packet, const void *data, uint32_t size) {
    const uint8_t *source = data;
    for (uint32_t i = 0u; i < size; ++i) {
        packet[i] = source[i];
    }
    for (uint32_t i = size; i < PROFILE_PACKET; ++i) {
        packet[i] = 0u;
    }
}

uint32_t profile_prepare_stats(uint32_t vsyncs, uint32_t cpu_control, uint8_t *packet) {
    stats.magic = PROFILE_MAGIC;
    stats.tick_hz = PROFILE_TICK_HZ;
    stats.timestamp = profile_now();
    stats.vsyncs = vsyncs;
    stats.cpu_control = cpu_control;
    copy_packet(packet, &stats, sizeof(stats));
    return (stats.samples * sizeof(profile_frame_t) + PROFILE_PACKET - 1u) & ~(PROFILE_PACKET - 1u);
}

void profile_read_samples(uint32_t offset, uint8_t *packet) {
    uint32_t start = offset / sizeof(profile_frame_t);
    uint32_t oldest = (next_frame + PROFILE_WINDOW - stats.samples) % PROFILE_WINDOW;
    for (uint32_t i = 0; i < PROFILE_PACKET / sizeof(profile_frame_t); ++i) {
        profile_frame_t *out = (profile_frame_t *)(void *)packet + i;
        uint32_t index = start + i;
        if (index < stats.samples) {
            *out = samples[(oldest + index) % PROFILE_WINDOW];
        } else {
            for (uint32_t byte = 0u; byte < sizeof(*out); ++byte) {
                ((uint8_t *)out)[byte] = 0u;
            }
        }
    }
}

void profile_reset(void) {
    stats.frames = 0u;
    stats.errors = 0u;
    stats.samples = 0u;
    next_frame = 0u;
    for (unsigned i = 0; i < PROFILE_STAGE_COUNT; ++i) {
        stats.stages[i].count = 0u;
        stats.stages[i].max = 0u;
        stats.stages[i].total = 0u;
    }
}
