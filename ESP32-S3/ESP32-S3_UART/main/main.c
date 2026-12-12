#include <lib_uart.h>
#include <lib_math.h>

#define UART_TX_PIN     17
#define UART_RX_PIN     18
#define UART_BAUD_RATE  115200   

uint8_t test_data[6] = {0xFF , 0x00, 0x01 , 0x00 , 0xF0 , 0x0E};

void app_main(void)
{
    // Initialize UART using simplified library
    uart.basic.init(UART_BAUD_RATE, UART_TX_PIN, UART_RX_PIN);

    uart.send.bytes(test_data, 6);
    
    int value_test  = 134 ; 

    while(1)
    {
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
}


