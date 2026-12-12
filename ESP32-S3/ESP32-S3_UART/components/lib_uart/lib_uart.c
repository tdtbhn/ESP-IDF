#include "lib_uart.h"

// ==== Basic UART operations ====
void uart_basic_init(uint32_t baud_rate, gpio_num_t tx_pin, gpio_num_t rx_pin)
{
    uart_config_t uart_config = {
        .baud_rate = baud_rate,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    uart_param_config(UART_PORT_NUM, &uart_config);
    uart_set_pin(UART_PORT_NUM, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    uart_driver_install(UART_PORT_NUM, BUFFER_SIZE * 2, 0, 0, NULL, 0);
}

void uart_basic_deinit(void)
{
    uart_driver_delete(UART_PORT_NUM);
}

void uart_basic_flush(void)
{
    uart_flush(UART_PORT_NUM);
}

// ==== Send operations ====
void uart_send_byte(uint8_t data)
{
    uart_write_bytes(UART_PORT_NUM, (const char*)&data, 1);
}

void uart_send_bytes(const uint8_t *data, size_t length)
{
    uart_write_bytes(UART_PORT_NUM, (const char*)data, length);
}

// ==== Receive operations ====
int uart_receive_available(void)
{
    size_t available;
    uart_get_buffered_data_len(UART_PORT_NUM, &available);
    return (int)available;
}

int uart_receive_bytes(uint8_t *buffer, size_t length, uint32_t timeout_ms)
{
    return uart_read_bytes(UART_PORT_NUM, buffer, length, timeout_ms / portTICK_PERIOD_MS);
}

uint8_t uart_receive_byte(uint32_t timeout_ms)
{
    uint8_t byte = 0;
    uart_read_bytes(UART_PORT_NUM, &byte, 1, timeout_ms / portTICK_PERIOD_MS);
    return byte;
}

// ==== Initialize UART library ====
const uart_lib_t uart = {
    .basic = {
        .init = uart_basic_init,
        .deinit = uart_basic_deinit,
        .flush = uart_basic_flush,
    },
    .send = {
        .byte = uart_send_byte,
        .bytes = uart_send_bytes,
    },
    .receive = {
        .available = uart_receive_available,
        .bytes = uart_receive_bytes,
        .byte = uart_receive_byte,
    }
};