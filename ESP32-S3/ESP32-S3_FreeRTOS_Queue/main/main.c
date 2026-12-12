#include "lib_uart.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_system.h>
#include "freertos/queue.h"

QueueHandle_t queue_buffer;

#define LED_OnBoard 48

void task_led(void *pvParameters)
{
    int led_state;
    while (1)
    {
        if (xQueueReceive(queue_buffer, &led_state, portMAX_DELAY))
        {
            gpio_set_level(LED_OnBoard, led_state);
        }
    }
}

void task_uart(void *pvParameters)
{
    char data_receive[16];
    int index = 0;

    while (1)
    {
        uint8_t _char = uart.receive.byte(100);

        if (_char == '\r' || _char == '\n')
        {
            if (index > 0)
            {
                data_receive[index] = '\0';

                // printf("Received: %s\n", data_receive);

                if (strcmp(data_receive, "LED_ON") == 0)
                {
                    int led_state = 1;
                    xQueueSend(queue_buffer, &led_state, portMAX_DELAY);
                }
                else if (strcmp(data_receive, "LED_OFF") == 0)
                {
                    int led_state = 0;
                    xQueueSend(queue_buffer, &led_state, portMAX_DELAY);
                }

                // Reset buffer
                index = 0;
                memset(data_receive, 0, sizeof(data_receive));
            }
        }
        if (_char >= 32 && _char <= 126)
        {
            if (index < sizeof(data_receive) - 1)
            {
                data_receive[index++] = _char;
            }
            else
            {
                index = 0;
                memset(data_receive, 0, sizeof(data_receive));
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void app_main(void)
{
    gpio_reset_pin(LED_OnBoard);
    gpio_set_direction(LED_OnBoard, GPIO_MODE_OUTPUT);
    uart.basic.init(115200, 17, 18);

    queue_buffer = xQueueCreate(5, sizeof(int));

    if (queue_buffer != NULL)
    {
        xTaskCreate(task_uart, "task_uart", 2048, NULL, 2, NULL);
        xTaskCreate(task_led, "task_led", 2048, NULL, 1, NULL);
    }
    // while(1)
    // {
    //     gpio_set_level(LED_OnBoard, 0); // Ensure LED is off initially
    //     vTaskDelay(pdMS_TO_TICKS(1000)); // Delay to ensure LED state is set before tasks start
    //     gpio_set_level(LED_OnBoard, 1); // Turn on LED to indicate system is ready
    //     vTaskDelay(pdMS_TO_TICKS(1000)); // Delay to keep LED on for a second
    // }
}
