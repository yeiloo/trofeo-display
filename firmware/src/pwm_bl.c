#include "pwm_bl.h"
#include "gp328xxa_regs.h"
#include "profile.h"

void delay_ms(uint32_t ms) {
    if (ms == 0u) {
        return;
    }
    uint32_t start = profile_now();
    uint32_t target = (uint32_t)(((uint64_t)ms * PROFILE_TICK_HZ + 999u) / 1000u);
    while ((uint32_t)(profile_now() - start) < target) {
        __asm__ volatile("nop");
    }
}

void backlight_init(void) {
    /* Enable Timer/PWM clocks */
    sysctrl_clk_enable(0x1Bu, 1u);
    sysctrl_clk_enable(0x16u, 1u);
    sysctrl_clk_enable(0x13u, 1u);
    R_SYS_CLK_EN0 = (R_SYS_CLK_EN0 | (1u << 13)) & 0xFFFFu;

    /* Enable PWM pinmux */
    R_FUNPOS3 |= 0x0FFFC000u;

    /* Configure LCD power and backlight enable GPIOs */
    gpio_set_dir(PIN_IOC4_LCD_PWR, 1u);
    gpio_write(PIN_IOC4_LCD_PWR, 1u);
    gpio_set_dir(PIN_IOE7_LCD_PWR, 1u);
    gpio_write(PIN_IOE7_LCD_PWR, 1u);
    gpio_set_dir(PIN_IOE6_BL_EN, 1u);
    gpio_write(PIN_IOE6_BL_EN, 0u);
}

void backlight_set(uint32_t duty) {
    if (duty > 100u) {
        duty = 100u;
    }
    /* Period = (SYSCLK/2) / 50000 = 85,500,000 / 50,000 = 1710 ticks */
    const uint32_t period = 1710u;
    uint32_t inv = 100u - duty;
    uint32_t preload = (0x10000u - period) & 0xFFFFu;
    uint32_t cmp = ((0xFFFFu - period) + ((period * inv) / 100u)) & 0xFFFFu;

    PWM7_PRELOAD = preload;
    PWM7_COMPARE = cmp;
    PWM7_CTRL = (PWM7_CTRL & 0xFFFF0000u) | 0x2060u;
    PWM7_CCP_CTRL = (PWM7_CCP_CTRL & 0xFFFF0000u) | 0xC000u;

    gpio_write(PIN_IOE6_BL_EN, duty > 0u ? 1u : 0u);
}

void backlight_blink(uint32_t count, uint32_t on_ms, uint32_t off_ms) {
    for (uint32_t i = 0; i < count; ++i) {
        backlight_set(90u);
        delay_ms(on_ms);
        backlight_set(0u);
        delay_ms(off_ms);
    }
}
