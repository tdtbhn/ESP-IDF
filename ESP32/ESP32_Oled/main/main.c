#include <stdio.h>
#include "oled.h"
#include "lib_button.h"

void app_main(void)
{
    Oled_Init();
    button.button_init(GPIO_NUM_0); // Initialize button on GPIO0
    oled_driver_t *driver = Oled_GetDriver();
    ssd1306_handle_t dev = Oled_GetHandle();

    driver->draw_char(dev, 0, 0, 'A', 16, 1);
    driver->draw_char(dev, 0, 16, 'A', 16, 1);
    driver->draw_char(dev, 0, 32, 'A', 16, 1);
    driver->draw_char(dev, 0, 48, 'A', 16, 1);
    driver->refresh_gram(dev);
}
