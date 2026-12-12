#ifndef _OLED_H_
#define _OLED_H_

#include "driver/i2c.h"
#include "ssd1306.h"
#include "ssd1306_fonts.h"
#include "esp_log.h"
#include "oled_driver.h"

void Oled_Init(void);
ssd1306_handle_t Oled_GetHandle(void);
oled_driver_t *Oled_GetDriver(void);

#endif // _OLED_H_