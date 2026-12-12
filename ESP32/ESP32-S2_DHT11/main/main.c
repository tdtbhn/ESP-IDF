#include <stdio.h>
#include <driver/gpio.h>
#include <esp_log.h>

const static char *TAG_MAIN = "main";
const static char *TAG_DHT11 = "DHT11";
const static char *TAG_GPIO = "GPIO";

#define DHT11_PIN GPIO_NUM_4


void GPIO_Init(void);
void DHT11_Init(void);

void app_main(void)
{
}

void GPIO_Init(void)
{
    gpio_set_direction(DHT11_PIN, GPIO_MODE_OUTPUT);

}


void DHT11_Init(void)
{
    // Initialize DHT11 sensor
}
