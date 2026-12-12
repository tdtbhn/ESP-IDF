#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <driver/gpio.h>

void gpio_init(void);

void app_main(void)
{
    gpio_init();


    while(1)
    {   
        int state = gpio_get_level(3);
        if (state == 1) 
        {
            gpio_set_level(4, 0); // Set GPIO 4 high
            ESP_LOGI("GPIO", "Button pressed, GPIO 4 set to HIGH");
        }
        else 
        {
            gpio_set_level(4, 1); // Set GPIO 4 low
            ESP_LOGI("GPIO", "Button released, GPIO 4 set to LOW"); 
        }
        vTaskDelay(pdMS_TO_TICKS(100)); // Delay for 1 second
    }
    
}



void gpio_init(void)
{
    // Initialize GPIO 4 as output
    gpio_reset_pin(4);
    gpio_set_direction(4, GPIO_MODE_OUTPUT);

    gpio_reset_pin(3);
    gpio_set_direction(3, GPIO_MODE_INPUT);

}