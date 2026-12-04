#include "usbd.h"
#include "profile.h"
#include "gp328xxa_regs.h"
#include "pwm_bl.h"
#include "uart.h"

/* Verified GP328xxA USBD 2.0 HS MMIO Registers (base 0xD1100000) */
#define UDC_REG(off)        REG32(USBD_BASE + (off))

#define UDC_EP1_DMA_CTRL    UDC_REG(0x000u)
#define UDC_EP1_DMA_ADDR    UDC_REG(0x004u)
#define UDC_EP9_DMA_CTRL    UDC_REG(0x010u)
#define UDC_EP9_DMA_ADDR    UDC_REG(0x014u)
#define UDC_PHY_CTRL        UDC_REG(0x020u)
#define UDC_PHY_DATA        UDC_REG(0x024u)
#define UDC_CTRL            UDC_REG(0x080u)
#define UDC_DMA_INT_EN      UDC_REG(0x084u)
#define UDC_DMA_INT_STAT    UDC_REG(0x088u)
#define UDC_EP1_CFG         UDC_REG(0x140u)
#define UDC_EP_CFG1         UDC_REG(0x150u)
#define UDC_EP1_DMA_MODE    UDC_REG(0x160u)
#define UDC_EP1_BULK_CTRL   UDC_REG(0x330u)
#define UDC_EP1_BULK_CFG    UDC_REG(0x334u)
#define UDC_EP0_BE          UDC_REG(0x340u)
#define UDC_EP0_SETUP_DATA  UDC_REG(0x348u)
#define UDC_EP0_CTRL        UDC_REG(0x34Cu)
#define UDC_EP0_COUNT       UDC_REG(0x350u)
#define UDC_EP0_DATA        UDC_REG(0x354u)
#define UDC_EP_MISC_EN      UDC_REG(0x358u)
#define UDC_EP1_FIFO_DATA   UDC_REG(0x370u)
#define UDC_EP1_FIFO_BE     UDC_REG(0x398u)
#define UDC_MISC            UDC_REG(0x3B0u)
#define UDC_SPEED           UDC_REG(0x3B4u)
#define UDC_LINE_STAT       UDC_REG(0x3B8u)
#define UDC_STALL           UDC_REG(0x3BCu)
#define UDC_CFG             UDC_REG(0x3C0u)
#define UDC_INT_STAT0       UDC_REG(0x400u)
#define UDC_INT_EN0         UDC_REG(0x404u)
#define UDC_INT_STAT1       UDC_REG(0x410u)
#define UDC_INT_EN1         UDC_REG(0x414u)
#define UDC_EP9_BULK_CTRL   UDC_REG(0x500u)
#define UDC_EP9_BULK_CFG    UDC_REG(0x504u)

#define R_SYS_USB_CTRL      REG32(SYSCTRL_BASE + 0x0008u)

#define MSFT_VENDOR_CODE    0x77u
#define USBD_VENDOR_DIAG    0x54u   /* 0.14: EP0 USB diagnostics / host-requested re-attach */
#define USBD_DIAG_MAGIC     0x44554454u /* "TDUD" */

#ifndef USBD_BULK_IN_DMA
#define USBD_BULK_IN_DMA 1
#endif

/* ---------------- USB 2.0 HS Descriptors (4-byte aligned for 32-bit EP0 FIFO reads) ---------------- */

static const uint8_t __attribute__((aligned(4))) desc_device[18] = {
    18, 0x01,                   /* bLength, DEVICE */
    0x00, 0x02,                 /* bcdUSB 2.00 */
    0x00, 0x00, 0x00,           /* Class/Sub/Proto per interface */
    64,                         /* bMaxPacketSize0 */
    (uint8_t)(USBD_OPEN_VID & 0xFFu), (uint8_t)(USBD_OPEN_VID >> 8),
    (uint8_t)(USBD_OPEN_PID & 0xFFu), (uint8_t)(USBD_OPEN_PID >> 8),
    0x10, 0x00,                 /* bcdDevice 0.10 (V0.10 HS+FS) */
    1, 2, 3,                    /* iManufacturer, iProduct, iSerialNumber */
    1                           /* bNumConfigurations */
};

static const uint8_t __attribute__((aligned(4))) desc_qualifier[10] = {
    10, 0x06,                   /* bLength, DEVICE_QUALIFIER */
    0x00, 0x02,                 /* bcdUSB 2.00 */
    0x00, 0x00, 0x00,
    64,                         /* bMaxPacketSize0 */
    1, 0
};

static uint8_t __attribute__((aligned(4))) desc_config_hs[32] = {
    /* Configuration Descriptor (9 B) */
    9, 0x02, 32, 0x00, 1, 1, 0, 0xA0, 250,
    /* Interface 0: Vendor Specific (0xFF), 2 Bulk EPs (9 B) */
    9, 0x04, 0, 0, 2, 0xFF, 0x00, 0x00, 0,
    /* EP1 Bulk IN (0x81, 512 B HS) (7 B) */
    7, 0x05, 0x81, 0x02, 0x00, 0x02, 0x00,
    /* EP9 Bulk OUT (0x09, 512 B HS) (7 B) */
    7, 0x05, 0x09, 0x02, 0x00, 0x02, 0x00,
};

static uint8_t __attribute__((aligned(4))) desc_config_fs[32] = {
    /* Configuration Descriptor (9 B) */
    9, 0x02, 32, 0x00, 1, 1, 0, 0xA0, 250,
    /* Interface 0: Vendor Specific (0xFF), 2 Bulk EPs (9 B) */
    9, 0x04, 0, 0, 2, 0xFF, 0x00, 0x00, 0,
    /* EP1 Bulk IN (0x81, 64 B FS) (7 B) */
    7, 0x05, 0x81, 0x02, 0x40, 0x00, 0x00,
    /* EP9 Bulk OUT (0x09, 64 B FS) (7 B) */
    7, 0x05, 0x09, 0x02, 0x40, 0x00, 0x00,
};

static const uint8_t __attribute__((aligned(4))) desc_str0[4] = {
    4, 0x03, 0x09, 0x04         /* en-US */
};

static const uint8_t __attribute__((aligned(4))) desc_str1[24] = {
    24, 0x03,
    'O',0,'p',0,'e',0,'n',0,'T',0,'r',0,'o',0,'f',0,'e',0,'o',0,' ',0
};

static const uint8_t __attribute__((aligned(4))) desc_str2[40] = {
    40, 0x03,
    'T',0,'r',0,'o',0,'f',0,'e',0,'o',0,' ',0,'O',0,'p',0,'e',0,'n',0,
    ' ',0,'D',0,'i',0,'s',0,'p',0,'l',0,'a',0,'y',0
};

static const uint8_t __attribute__((aligned(4))) desc_str3[26] = {
    26, 0x03,
    'T',0,'D',0,'O',0,'F',0,'2',0,'0',0,'2',0,'6',0,'0',0,'0',0,'0',0,'1',0
};

/* Microsoft OS String Descriptor (Index 0xEE) -> triggers Windows WinUSB query */
static const uint8_t __attribute__((aligned(4))) desc_msft_os_str[18] = {
    18, 0x03,
    'M',0,'S',0,'F',0,'T',0,'1',0,'0',0,'0',0,
    MSFT_VENDOR_CODE, 0x00
};

/* Microsoft Extended Compat ID OS Descriptor (wIndex = 4) -> binds WinUSB automatically */
static const uint8_t __attribute__((aligned(4))) desc_winusb_compat[40] = {
    40, 0x00, 0x00, 0x00,       /* dwLength = 40 */
    0x00, 0x01,                 /* bcdVersion = 1.00 */
    0x04, 0x00,                 /* wIndex = 4 (Extended Compat ID) */
    0x01,                       /* bCount = 1 function */
    0, 0, 0, 0, 0, 0, 0,        /* reserved (7 B) */
    0x00,                       /* bFirstInterfaceNumber = 0 */
    0x01,                       /* reserved */
    'W','I','N','U','S','B',0,0,/* compatibleID = "WINUSB\0\0" */
    0, 0, 0, 0, 0, 0, 0, 0,     /* subCompatibleID (8 B) */
    0, 0, 0, 0, 0, 0            /* reserved (6 B) */
};

/* ---------------- Internal State ---------------- */

static volatile int g_configured = 0;
static volatile int g_bulk_out_active = 0;
static volatile int g_bulk_out_complete = 0;

static const uint8_t *g_ep0_tx_ptr = (const uint8_t *)0;
static uint32_t g_ep0_tx_rem = 0u;
static uint8_t  g_ep0_need_zlp = 0u;

/* Bulk IN health (0.13): a packet the host never accepts leaves EP1 DMA/FIFO armed,
 * which then blocks later replies and Bulk OUT. The send path aborts it and flags the
 * failure so the protocol loop can re-attach the device.
 */
static volatile uint32_t g_in_failures;
static volatile uint32_t g_in_failure_pending;
static volatile uint32_t g_bus_resets;
static volatile uint32_t g_reattaches;
static uint32_t g_in_limit = 512u;

/* Link speed and init variants (0.14). See usbd_is_high_speed() and usbd.h. */
static volatile uint32_t g_init_variant;
static volatile uint32_t g_hs_latched;
static volatile uint32_t g_cfg_hs_served;
static volatile uint32_t g_cfg_fs_served;
static volatile uint32_t g_speed_mixed;
static volatile uint32_t g_fs_linestat;
static volatile uint32_t g_reattach_request;
static volatile uint32_t g_last_fs_reads;   /* Full-Speed reads in the last 256-sample decision */
static volatile uint32_t g_fs_latched;      /* decisions that came out Full-Speed */
static uint32_t __attribute__((aligned(4))) g_diag[16];

static void usbd_fill_diag(void) {
    g_diag[0] = USBD_DIAG_MAGIC;
    g_diag[1] = 2u | (g_init_variant << 8) | (g_hs_latched << 16) | ((uint32_t)g_configured << 24);
    g_diag[2] = g_bus_resets;
    g_diag[3] = g_cfg_hs_served;
    g_diag[4] = g_cfg_fs_served;
    g_diag[5] = g_speed_mixed;
    g_diag[6] = (g_fs_latched << 16) | (g_fs_linestat & 0xFFFFu);
    g_diag[7] = g_in_failures;
    g_diag[8] = g_reattaches;
    g_diag[9] = UDC_LINE_STAT;
    g_diag[10] = UDC_SPEED;
    g_diag[11] = UDC_CTRL;
    g_diag[12] = UDC_EP9_DMA_CTRL;
    g_diag[13] = UDC_EP9_BULK_CTRL;
    g_diag[14] = UDC_DMA_INT_STAT;
    g_diag[15] = (uint32_t)g_bulk_out_active | ((uint32_t)g_bulk_out_complete << 1) |
                 ((g_last_fs_reads & 0x1FFu) << 4) | (g_in_limit << 16);
}

static void ep0_stall(void) {
    UDC_STALL |= 1u;
}

static void ep0_status_out_arm(void) {
    /* Prepare EP0 for Status OUT (ZLP) after an IN data stage */
    UDC_EP0_CTRL |= 0x20u;
    UDC_EP0_CTRL &= ~1u;
    UDC_INT_STAT0 = 0x08u;
    UDC_INT_EN0 |= 0x08u;
    UDC_EP0_CTRL |= 0x100u;
}

static uint32_t ep0_send_chunk(const uint8_t *src, uint32_t len) {
    /* Write up to one 64-byte packet into the EP0 IN FIFO */
    if (len > 64u) {
        len = 64u;
    }
    UDC_EP0_CTRL |= 1u;
    UDC_EP0_COUNT = 0u;

    if (len > 0u) {
        uint32_t words = len >> 2;
        uint32_t rem = len & 3u;
        const uint8_t *p = src;
        for (uint32_t i = 0; i < words; ++i) {
            uint32_t w = (uint32_t)p[0] |
                         ((uint32_t)p[1] << 8) |
                         ((uint32_t)p[2] << 16) |
                         ((uint32_t)p[3] << 24);
            UDC_EP0_BE = 0x0Fu;
            UDC_EP0_DATA = w;
            p += 4;
        }
        if (rem > 0u) {
            uint32_t w = 0u;
            for (uint32_t i = 0; i < rem; ++i) {
                w |= ((uint32_t)p[i] << (i * 8u));
            }
            UDC_EP0_BE = (rem == 1u) ? 1u : (rem == 2u ? 3u : 7u);
            UDC_EP0_DATA = w;
        }
        UDC_EP0_COUNT = len;
    }

    UDC_INT_STAT0 = 0x10u;
    UDC_INT_EN0 |= 0x10u;
    UDC_EP0_CTRL |= 0x108u;
    return len;
}

static void ep0_start_in(const uint8_t *data, uint32_t data_len, uint32_t wLength) {
    uint32_t total = (data_len < wLength) ? data_len : wLength;
    g_ep0_need_zlp = (total < wLength && total > 0u && (total & 63u) == 0u) ? 1u : 0u;

    uint32_t sent = ep0_send_chunk(data, total);
    g_ep0_tx_ptr = data + sent;
    g_ep0_tx_rem = total - sent;
}

static void wait_bit_set(volatile uint32_t *reg, uint32_t mask) {
    uint32_t guard = 200000u;
    while (((*reg & mask) == 0u) && --guard) {
        __asm__ volatile("nop");
    }
}

static void wait_bit_clear(volatile uint32_t *reg, uint32_t mask) {
    uint32_t guard = 200000u;
    while (((*reg & mask) != 0u) && --guard) {
        __asm__ volatile("nop");
    }
}

static void usbd_reset_eps(void) {
    /* Reset bulk endpoints and DMA engines (with bounded spin guards) */
    UDC_EP1_BULK_CTRL |= 1u;
    UDC_EP1_BULK_CTRL &= 0xFFFFF0FFu;
    UDC_EP1_BULK_CTRL &= ~1u;
    UDC_EP1_DMA_CTRL = 0x08000000u;
    UDC_EP1_DMA_CTRL |= 0x20000000u;
    wait_bit_set(&UDC_EP1_DMA_CTRL, 0x40000000u);

    UDC_EP9_BULK_CTRL |= 1u;
    UDC_EP9_BULK_CTRL &= 0xFFFFF0FFu;
    UDC_EP9_BULK_CTRL &= ~1u;
    UDC_EP9_DMA_CTRL = 0x08000000u;
    UDC_EP9_DMA_CTRL |= 0x20000000u;
    wait_bit_set(&UDC_EP9_DMA_CTRL, 0x40000000u);

    UDC_INT_EN0 = 0x00070005u;
    g_configured = 0;
    g_bulk_out_active = 0;
    g_bulk_out_complete = 0;
    g_ep0_tx_ptr = (const uint8_t *)0;
    g_ep0_tx_rem = 0u;
    g_ep0_need_zlp = 0u;
}

static void usbd_handle_setup(void) {
    /* Read 8-byte SETUP packet from +0x348 in two 32-bit words */
    uint32_t w0 = UDC_EP0_SETUP_DATA;
    uint32_t w1 = UDC_EP0_SETUP_DATA;

    uint8_t  bmRequestType = (uint8_t)(w0 & 0xFFu);
    uint8_t  bRequest      = (uint8_t)((w0 >> 8) & 0xFFu);
    uint16_t wValue        = (uint16_t)((w0 >> 16) & 0xFFFFu);
    uint16_t wIndex        = (uint16_t)(w1 & 0xFFFFu);
    uint16_t wLength       = (uint16_t)((w1 >> 16) & 0xFFFFu);

    uint8_t req_type = (bmRequestType >> 5) & 3u;

    /* Standard Request (type == 0) */
    if (req_type == 0u) {
        if (bRequest == 0x06u) { /* GET_DESCRIPTOR */
            uint8_t desc_type = (uint8_t)(wValue >> 8);
            uint8_t desc_idx  = (uint8_t)(wValue & 0xFFu);

            if (desc_type == 0x01u) {
                ep0_start_in(desc_device, sizeof(desc_device), wLength);
                return;
            } else if (desc_type == 0x02u || desc_type == 0x07u) {
                int hs = usbd_is_high_speed();
                int want_hs = (desc_type == 0x02u) ? hs : !hs;
                uint8_t *cfg = want_hs ? desc_config_hs : desc_config_fs;
                if (desc_type == 0x02u) {
                    if (hs) {
                        g_cfg_hs_served++;
                    } else {
                        g_cfg_fs_served++;
                        g_fs_linestat = UDC_LINE_STAT;
                    }
                }
                cfg[1] = desc_type; /* 0x02=Config, 0x07=OtherSpeed */
                ep0_start_in(cfg, sizeof(desc_config_hs), wLength);
                return;
            } else if (desc_type == 0x06u) {
                ep0_start_in(desc_qualifier, sizeof(desc_qualifier), wLength);
                return;
            } else if (desc_type == 0x03u) {
                if (desc_idx == 0u) {
                    ep0_start_in(desc_str0, sizeof(desc_str0), wLength);
                    return;
                } else if (desc_idx == 1u) {
                    ep0_start_in(desc_str1, sizeof(desc_str1), wLength);
                    return;
                } else if (desc_idx == 2u) {
                    ep0_start_in(desc_str2, sizeof(desc_str2), wLength);
                    return;
                } else if (desc_idx == 3u) {
                    ep0_start_in(desc_str3, sizeof(desc_str3), wLength);
                    return;
                } else if (desc_idx == 0xEEu) {
                    ep0_start_in(desc_msft_os_str, sizeof(desc_msft_os_str), wLength);
                    return;
                }
            }
            ep0_stall();
            return;
        }
        /* Hardware automatically handles SET_ADDRESS (5) and SET_CONFIGURATION (9). */
        return;
    }

    /* Vendor Request (type == 2): Microsoft WinUSB OS Descriptor */
    if (req_type == 2u && bRequest == MSFT_VENDOR_CODE && (bmRequestType & 0x80u)) {
        if (wIndex == 0x0004u) {
            uart1_puts("[USBD] Serving WinUSB CompatID (wIndex=4)\n");
            ep0_start_in(desc_winusb_compat, sizeof(desc_winusb_compat), wLength);
            return;
        }
        ep0_stall();
        return;
    }

    /* Vendor IN 0x54 (0.14): 64-byte USB diagnostic block. wValue 1 also asks the
     * protocol loop to re-attach, with wIndex as the next init variant (0xFFFF keeps
     * it). Works while Bulk OUT is wedged, since EP0 is served by the controller poll.
     */
    if (req_type == 2u && bRequest == USBD_VENDOR_DIAG && (bmRequestType & 0x80u)) {
        usbd_fill_diag();
        if (wValue == 1u) {
            g_reattach_request = 0x100u | (wIndex & 0xFFu);
        }
        ep0_start_in((const uint8_t *)g_diag, sizeof(g_diag), wLength);
        return;
    }

    ep0_stall();
}

static void usbd_abort_in(void) {
    UDC_INT_EN0 &= ~(0x40u | 0x8000u);
    UDC_EP1_DMA_CTRL &= ~0x80000000u;          /* stop */
    UDC_EP1_DMA_CTRL |= 0x20000000u;           /* flush, as at init */
    wait_bit_set(&UDC_EP1_DMA_CTRL, 0x40000000u);
    UDC_EP1_DMA_CTRL = 0x08000000u;
    UDC_EP1_BULK_CTRL |= 1u;                   /* FIFO reset */
    UDC_EP1_BULK_CTRL &= 0xFFFFF0FFu;
    UDC_EP1_BULK_CTRL &= ~1u;
    UDC_INT_STAT0 = 0x40u | 0x8000u;
}

static int in_failed(int rc) {
    if (rc == -3) {
        usbd_abort_in();
        g_in_failures++;
        g_in_failure_pending = 1u;
    }
    return rc;
}

int usbd_take_in_failure(void) {
    if (g_in_failure_pending) {
        g_in_failure_pending = 0u;
        return 1;
    }
    return 0;
}

uint32_t usbd_in_failure_count(void) {
    return g_in_failures;
}

uint32_t usbd_bus_reset_count(void) {
    return g_bus_resets;
}

uint32_t usbd_reattach_count(void) {
    return g_reattaches;
}

uint32_t usbd_take_reattach_request(void) {
    uint32_t req = g_reattach_request;
    g_reattach_request = 0u;
    return req;
}

int usbd_set_init_variant(uint32_t variant) {
    if (variant > USBD_INIT_VARIANT_MAX) {
        return -1;
    }
    g_init_variant = variant;
    return 0;
}

uint32_t usbd_init_variant(void) {
    return g_init_variant;
}

void usbd_init(void) {
    /* Initialize GP328xxA USB 2.0 HS device controller */
    R_SYS_USB_CTRL &= ~0x0100u;
    R_SYS_USB_CTRL &= ~0x8200u;
    delay_ms(2u);

    /* Soft reset UDC */
    UDC_CTRL |= 0x00040000u;
    wait_bit_clear(&UDC_CTRL, 0x00040000u);

    /* Hold D+ disconnected during register config */
    UDC_CTRL |= 0x80000000u;

    /* Reset EP1 DMA */
    UDC_EP1_CFG |= 2u;
    UDC_EP1_CFG &= ~2u;
    UDC_EP1_DMA_CTRL &= ~0x80000000u;
    UDC_EP1_DMA_CTRL |= 0x20000000u;
    wait_bit_set(&UDC_EP1_DMA_CTRL, 0x40000000u);

    UDC_EP1_DMA_CTRL = 0x08000000u;
    UDC_MISC |= 0x04u;
    UDC_DMA_INT_EN = 0u;
    UDC_CFG = 0u;
    UDC_MISC |= 0x34u;
    {
        static const uint8_t speed_field[4] = {2u, 0u, 1u, 3u}; /* default 2 */
        uint32_t sel = (g_init_variant & USBD_INIT_SPEED_MASK) >> USBD_INIT_SPEED_SHIFT;
        UDC_SPEED = (UDC_SPEED & ~3u) | speed_field[sel];
    }

    UDC_EP0_CTRL = 0x20u;
    UDC_STALL = 0x3700u;
    UDC_EP0_COUNT = 0u;
    UDC_EP1_BULK_CTRL |= 4u;
    UDC_EP_MISC_EN |= 4u;

    /* Clear & configure interrupts (we poll status flags directly!) */
    UDC_DMA_INT_STAT = 0xFFFFFFFFu;
    UDC_DMA_INT_EN = 0x0F000000u;
    UDC_INT_STAT0 = 0xFFFFFFFFu;
    UDC_INT_EN0 = 0u;
    UDC_INT_EN0 = 0x00070005u;

    if (g_init_variant & USBD_INIT_CTRL_LOW_SET) {
        UDC_CTRL |= 0x0000FFFFu;       /* as the stock firmware */
    } else {
        UDC_CTRL &= 0xFFFF0000u;       /* 0.10-0.13 behaviour */
    }
    UDC_CFG |= 1u;
    UDC_EP1_CFG |= 1u;
    UDC_EP_CFG1 &= ~1u;
    UDC_EP1_DMA_MODE &= ~1u;

    UDC_INT_STAT1 = 0xFFFFFFFFu;
    UDC_INT_EN1 = 0x00000B27u;

    UDC_EP1_BULK_CTRL = 0u;
    UDC_EP1_BULK_CFG = 0u;
    UDC_MISC &= ~1u;

    /* Connect D+ pullup -> Host sees USB 2.0 HS attachment! */
    UDC_CTRL &= ~0x80000000u;

    /* Configure USB 2.0 PHY trim registers. Init variant bit 0 waits ~2 ms after
     * connecting and reads 0x024 back between the two writes.
     */
    if (g_init_variant & USBD_INIT_PHY_SETTLE) {
        delay_ms(2u);
    }
    UDC_PHY_DATA = 0x100u;
    UDC_PHY_CTRL = 5u;
    wait_bit_clear(&UDC_PHY_CTRL, 1u);
    if (g_init_variant & USBD_INIT_PHY_SETTLE) {
        (void)UDC_PHY_DATA;
    }
    UDC_PHY_DATA = 0x13Bu;
    UDC_PHY_CTRL = 7u;
    wait_bit_clear(&UDC_PHY_CTRL, 1u);

    g_configured = 0;
    g_bulk_out_active = 0;
    g_bulk_out_complete = 0;
    g_hs_latched = 0u;
    g_in_limit = 512u;
    uart1_puts("[USBD] Bare-metal USB 2.0 HS initialized (VID=0416 PID=540F WinUSB)\n");
}

void usbd_disconnect(void) {
    UDC_CTRL |= 0x80000000u;
    g_configured = 0;
}

void usbd_reattach(uint32_t off_ms) {
    usbd_abort_in();
    UDC_CTRL |= 0x80000000u; /* drop off the bus so the host forgets every endpoint state */
    g_configured = 0;
    g_bulk_out_active = 0;
    g_bulk_out_complete = 0;
    g_reattaches++;
    delay_ms(off_ms);
    usbd_init();
}

int usbd_is_configured(void) {
    return g_configured;
}

int usbd_is_high_speed(void) {
    /* UDC_REG(0x3B8) bit 2 == 0 -> High-Speed, 1 -> Full-Speed. The bit is not stable: with one read per
     * descriptor request (0.10-0.13) a High-Speed link got the full-speed descriptor in
     * about 1 of 4 enumerations (macOS, 2026-12-04), which wedges Windows ("64/512").
     * Decide once per bus reset by majority over 256 reads and keep the answer. 0.14
     * latched High-Speed on a single read, which could misjudge a Full-Speed link.
     */
    if (g_init_variant & USBD_INIT_LEGACY_SPEED) {
        return (UDC_LINE_STAT & 4u) == 0u;
    }
    if (g_hs_latched) {
        return g_hs_latched == 1u;
    }
    uint32_t fs_reads = 0u;
    for (uint32_t i = 0u; i < 256u; ++i) {
        if (UDC_LINE_STAT & 4u) {
            fs_reads++;
        }
    }
    if (fs_reads != 0u && fs_reads != 256u) {
        g_speed_mixed++;
    }
    g_last_fs_reads = fs_reads;
    if (fs_reads > 128u) {
        g_fs_latched++;
        g_hs_latched = 2u; /* decided: Full-Speed */
        return 0;
    }
    g_hs_latched = 1u;     /* decided: High-Speed */
    return 1;
}

uint32_t usbd_bulk_mps(void) {
    return usbd_is_high_speed() ? 512u : 64u;
}

int usbd_poll(void) {
    uint32_t st0 = UDC_INT_STAT0 & UDC_INT_EN0;
    if (st0 != 0u) {
        /* 1. Bus Reset (bit 0) */
        if (st0 & 0x00000001u) {
            UDC_INT_STAT0 = 0x00000001u;
            usbd_reset_eps();
            g_hs_latched = 0u;
            g_in_limit = 512u; /* a new session starts from the default (0.15) */
            g_bus_resets++;
            uart1_puts("[USBD] Bus Reset\n");
            return g_configured;
        }
        /* 2. Suspend (bit 16) */
        if (st0 & 0x00010000u) {
            UDC_INT_STAT0 = 0x00010000u;
        }
        /* 3. Resume (bit 17) */
        if (st0 & 0x00020000u) {
            UDC_INT_STAT0 = 0x00020000u;
        }
        /* 4. SET_CONFIGURATION completed by HW (bit 18 = 0x40000) */
        if (st0 & 0x00040000u) {
            UDC_INT_STAT0 = 0x00040000u;
            g_configured = 1;
            uart1_puts("[USBD] Host SET_CONFIGURATION OK!\n");
        }
        /* 5. EP0 SETUP received (bit 2 = 0x04) */
        if (st0 & 0x00000004u) {
            UDC_INT_STAT0 = 0x00000004u;
            if ((UDC_EP0_CTRL & 0x06u) != 0u) {
                usbd_handle_setup();
            }
        }
        /* 6. EP0 IN packet sent (bit 4 = 0x10) */
        if (st0 & 0x00000010u) {
            UDC_INT_EN0 &= ~0x00000010u;
            UDC_INT_STAT0 = 0x00000010u;
            UDC_EP0_CTRL &= ~0x100u;
            if ((UDC_EP0_CTRL & 0x10u) == 0u) {
                if (g_ep0_tx_rem > 0u) {
                    uint32_t sent = ep0_send_chunk(g_ep0_tx_ptr, g_ep0_tx_rem);
                    g_ep0_tx_ptr += sent;
                    g_ep0_tx_rem -= sent;
                } else if (g_ep0_need_zlp) {
                    g_ep0_need_zlp = 0u;
                    (void)ep0_send_chunk((const uint8_t *)0, 0u);
                } else {
                    g_ep0_tx_ptr = (const uint8_t *)0;
                    ep0_status_out_arm();
                }
            }
        }
        /* 7. EP0 OUT / Status OUT done (bit 3 = 0x08) */
        if (st0 & 0x00000008u) {
            UDC_INT_EN0 &= ~0x00000008u;
            UDC_INT_STAT0 = 0x00000008u;
            UDC_EP0_CTRL &= ~0x100u;
        }
    }

    /* Clear any INT_STAT1 events (SET_INTERFACE, ClearFeature, etc.) */
    uint32_t st1 = UDC_INT_STAT1 & UDC_INT_EN1;
    if (st1 != 0u) {
        UDC_INT_STAT1 = st1;
    }

    /* Check EP9 Bulk OUT DMA completion (DMA_INT_STAT bit 29 = 0x20000000) */
    if (g_bulk_out_active && (UDC_DMA_INT_STAT & 0x20000000u)) {
        UDC_DMA_INT_STAT = 0x20000000u;
        UDC_DMA_INT_EN &= ~0x20000000u;
        UDC_EP9_BULK_CTRL &= ~0x300u;
        g_bulk_out_active = 0;
        g_bulk_out_complete = 1;
    }

    return g_configured;
}

int usbd_bulk_out_start(void *buf, uint32_t len) {
    /* Start EP9 Bulk OUT DMA (4B-aligned buf, multiple of active MPS: 512B HS / 64B FS) */
    uint32_t mps = usbd_bulk_mps();
    if (!buf || len == 0u || ((uintptr_t)buf & 3u) != 0u || (len & (mps - 1u)) != 0u) {
        return -1;
    }
    g_bulk_out_complete = 0;
    g_bulk_out_active = 1;

    UDC_EP9_BULK_CTRL |= 1u;
    UDC_EP9_BULK_CTRL &= 0xFFFFF0FFu;
    UDC_EP9_BULK_CTRL &= ~1u;

    UDC_EP9_DMA_CTRL = 0x08000000u;
    UDC_EP9_DMA_CTRL |= 0x20000000u;
    wait_bit_set(&UDC_EP9_DMA_CTRL, 0x40000000u);

    UDC_EP9_BULK_CTRL |= 4u;
    UDC_EP9_BULK_CFG |= 1u;
    UDC_EP9_DMA_ADDR = (uint32_t)(uintptr_t)buf;
    UDC_EP9_DMA_CTRL |= len;
    UDC_EP9_DMA_CTRL |= 0x10000000u; /* OUT direction */

    UDC_DMA_INT_STAT = 0x20000000u;
    UDC_DMA_INT_EN |= 0x20000000u;

    UDC_EP9_DMA_CTRL |= 0x80000000u; /* START DMA */
    UDC_EP9_BULK_CTRL |= 0x200u;     /* Enable EP9 OUT DMA */
    return 0;
}

int usbd_bulk_out_done(void) {
    if (g_bulk_out_complete) {
        g_bulk_out_complete = 0;
        return 1;
    }
    return 0;
}

static uint32_t ms_to_ticks(uint32_t timeout_ms) {
    return (uint32_t)(((uint64_t)timeout_ms * PROFILE_TICK_HZ + 999u) / 1000u);
}

static int bulk_out_wait(uint32_t timeout_ms, void (*on_wait)(void)) {
    uint32_t start = profile_now();
    uint32_t limit = ms_to_ticks(timeout_ms);
    while ((uint32_t)(profile_now() - start) < limit) {
        usbd_poll();
        if (on_wait) {
            on_wait();
        }
        if (usbd_bulk_out_done()) {
            return 0;
        }
        if (!g_configured) {
            return -2;
        }
    }
    return -1;
}

int usbd_bulk_out_recv(void *buf, uint32_t total_len, uint32_t timeout_ms,
                       void (*on_wait)(void)) {
    /* GP328xxA EP9 DMA length fits safely within <= 16 KiB per kick (512 B in FS for responsiveness). */
    uint32_t max_chunk = usbd_is_high_speed() ? 16384u : 512u;
    uint8_t *p = (uint8_t *)buf;
    uint32_t rem = total_len;
    while (rem > 0u) {
        uint32_t chunk = (rem > max_chunk) ? max_chunk : rem;
        if (usbd_bulk_out_start(p, chunk) != 0) {
            return -1;
        }
        if (bulk_out_wait(timeout_ms, on_wait) != 0) {
            return -2;
        }
        p += chunk;
        rem -= chunk;
    }
    return 0;
}

static int bulk_in_fifo_packet(const void *buf, uint32_t len, uint32_t timeout_ms) {
    UDC_EP1_BULK_CTRL |= 1u;
    UDC_EP1_BULK_CTRL &= 0xFFFFF0FFu;
    UDC_EP1_BULK_CTRL &= ~1u;

    UDC_EP1_BULK_CTRL |= 0x104u;
    UDC_EP1_BULK_CFG |= 1u;

    const uint32_t *words = (const uint32_t *)buf;
    uint32_t nwords = len >> 2;
    uint32_t rem = len & 3u;
    for (uint32_t i = 0; i < nwords; ++i) {
        UDC_EP1_FIFO_BE = 0x0Fu;
        UDC_EP1_FIFO_DATA = words[i];
    }
    if (rem > 0u) {
        UDC_EP1_FIFO_BE = (rem == 1u) ? 1u : (rem == 2u ? 3u : 7u);
        UDC_EP1_FIFO_DATA = words[nwords];
    }

    UDC_INT_STAT0 = 0x40u;
    UDC_INT_EN0 |= 0x40u;
    UDC_EP1_BULK_CTRL |= 0x10u; /* Commit FIFO packet */

    uint32_t start = profile_now();
    uint32_t limit = ms_to_ticks(timeout_ms);
    while ((uint32_t)(profile_now() - start) < limit) {
        if (UDC_INT_STAT0 & 0x40u) {
            UDC_INT_EN0 &= ~0x40u;
            UDC_INT_STAT0 = 0x40u;
            UDC_EP1_BULK_CTRL &= ~0x300u;
            return 0;
        }
        usbd_poll();
        if (!g_configured) {
            return -2;
        }
    }
    return in_failed(-3);
}

int usbd_set_in_packet_limit(uint32_t bytes) {
    if (bytes < 64u || bytes > 512u || (bytes & 63u) != 0u) {
        return -1;
    }
    g_in_limit = bytes;
    return 0;
}

uint32_t usbd_in_packet_limit(void) {
    return g_in_limit;
}

int usbd_bulk_in_send(const void *buf, uint32_t len, uint32_t timeout_ms) {
    /* Send EP1 Bulk IN (HS: DMA for 512B multiples, FIFO for <512B; FS: 64B FIFO chunks) */
    if (!buf || len == 0u || ((uintptr_t)buf & 3u) != 0u) {
        return -1;
    }

    if (!usbd_is_high_speed()) {
        const uint8_t *p = (const uint8_t *)buf;
        uint32_t rem = len;
        while (rem > 0u) {
            uint32_t chunk = rem > 64u ? 64u : rem;
            int rc = bulk_in_fifo_packet(p, chunk, timeout_ms);
            if (rc != 0) {
                return rc;
            }
            p += chunk;
            rem -= chunk;
        }
        return 0;
    }

    if (g_in_limit < 512u) {
        const uint8_t *p = (const uint8_t *)buf;
        uint32_t rem = len;
        while (rem > 0u) {
            uint32_t chunk = rem > g_in_limit ? g_in_limit : rem;
            int rc = bulk_in_fifo_packet(p, chunk, timeout_ms);
            if (rc != 0) {
                return rc;
            }
            p += chunk;
            rem -= chunk;
        }
        return 0;
    }

#if !USBD_BULK_IN_DMA
    /* CPU-fed 512 B FIFO packets, an alternative to DMA for unaligned lengths. Kept as a
     * build option: on the macOS test setup both paths fail for IN packets above
     * ~210 bytes (see TDOF_CMD_IN_TEST), so the DMA path stays the default.
     */
    {
        const uint8_t *p = (const uint8_t *)buf;
        uint32_t rem = len;
        while (rem > 0u) {
            uint32_t chunk = rem > 512u ? 512u : rem;
            int rc = bulk_in_fifo_packet(p, chunk, timeout_ms);
            if (rc != 0) {
                return rc;
            }
            p += chunk;
            rem -= chunk;
        }
        return 0;
    }
#endif

    if (len >= 512u && (len & 511u) == 0u) {
        /* Reset EP1 FIFO */
        UDC_EP1_BULK_CTRL |= 1u;
        UDC_EP1_BULK_CTRL &= 0xFFFFF0FFu;
        UDC_EP1_BULK_CTRL &= ~1u;

        arm_drain_writes();
        /* Hardware DMA Bulk IN */
        UDC_EP1_DMA_CTRL = 0x08000000u;
        UDC_EP1_DMA_CTRL |= 0x20000000u;
        wait_bit_set(&UDC_EP1_DMA_CTRL, 0x40000000u);

        UDC_EP1_DMA_MODE &= ~1u;
        UDC_EP1_BULK_CTRL |= 0x104u;
        UDC_EP1_BULK_CFG |= 1u;
        UDC_EP1_DMA_ADDR = (uint32_t)(uintptr_t)buf;
        UDC_EP1_DMA_CTRL = (UDC_EP1_DMA_CTRL & ~0x10000000u) | len;

        UDC_INT_STAT0 = 0x8000u;
        UDC_INT_EN0 |= 0x8000u;
        UDC_EP1_DMA_CTRL |= 0x80000000u;

        uint32_t start = profile_now();
        uint32_t limit = ms_to_ticks(timeout_ms);
        while ((uint32_t)(profile_now() - start) < limit) {
            if (UDC_INT_STAT0 & 0x8000u) {
                UDC_INT_EN0 &= ~0x8000u;
                UDC_INT_STAT0 = 0x8000u;
                UDC_EP1_BULK_CTRL &= ~0x300u;
                return 0;
            }
            usbd_poll();
            if (!g_configured) {
                return -2;
            }
        }
        return in_failed(-3);
    }

    /* FIFO Bulk IN (<512 B in HS, e.g., 64 B protocol reply) */
    if (len > 512u) {
        return -4;
    }
    return bulk_in_fifo_packet(buf, len, timeout_ms);
}
