#ifndef __LIB_BUTTON_H__
#define __LIB_BUTTON_H__

#include <driver/gpio.h>

typedef enum 
{
    PRESSED = 1,
    RELEASED = 0
} button_state_t;


typedef struct
{
    void (*Button_Init)(gpio_num_t gpio_num);
    button_state_t (*get_state)(gpio_num_t gpio_num);
} button_t;

extern button_t _Button;

#endif // __LIB_BUTTON_H__