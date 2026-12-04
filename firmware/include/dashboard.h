#ifndef TROFEO_DASHBOARD_H
#define TROFEO_DASHBOARD_H

#include <stdint.h>

#define DASH_MAX_CARDS       4u
#define DASH_CHART_SAMPLES   64u
#define DASH_MAX_BATCH_ITEMS 8u

#define DASH_UPD_TITLE       0x01u
#define DASH_UPD_VALUE       0x02u
#define DASH_UPD_PROGRESS    0x04u
#define DASH_UPD_SAMPLE      0x08u
#define DASH_UPD_STATUS      0x10u
#define DASH_UPD_ACCENT      0x20u

#define DASH_LAYOUT_NONE     0u
#define DASH_LAYOUT_4CARD    1u
#define DASH_LAYOUT_2WIDE2   2u

typedef struct __attribute__((packed)) {
    uint8_t  widget_id;
    uint8_t  update_mask;
    uint8_t  status;
    uint8_t  accent;
    uint16_t progress_pm;
    uint16_t chart_sample;
    char     title[16];
    char     value[24];
} tdof_widget_item_t;

_Static_assert(sizeof(tdof_widget_item_t) == 48u, "widget item must be 48 bytes");

void dashboard_init(void);
void dashboard_invalidate_all_buffers(void);
void dashboard_invalidate_buffer(uint32_t fb_idx);
uint32_t dashboard_active_layout(void);

/* Select built-in layout (0=disable, 1=4-card, 2=2-wide+2-compact). Returns 0 on OK. */
int dashboard_select_layout(uint32_t layout_id);

/* Apply a batch of widget updates; returns number of updated cards or -1 on bad arg. */
int dashboard_apply_items(const tdof_widget_item_t *items, uint32_t count);

/* Render all dirty regions for target buffer fb_idx (VYUY). Returns number of cards drawn. */
uint32_t dashboard_render_buffer(uint32_t fb_idx, uint32_t fb_addr);

#endif /* TROFEO_DASHBOARD_H */
