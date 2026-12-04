#ifndef TROFEO_PWM_BL_H
#define TROFEO_PWM_BL_H

#include <stdint.h>

void delay_ms(uint32_t ms);
void backlight_init(void);
void backlight_set(uint32_t duty);
void backlight_blink(uint32_t count, uint32_t on_ms, uint32_t off_ms);

#endif /* TROFEO_PWM_BL_H */
