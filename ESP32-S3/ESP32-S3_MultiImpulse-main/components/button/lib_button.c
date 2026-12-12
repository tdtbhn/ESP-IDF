#include "lib_button.h"


/**
 * @brief Initialize the button GPIO pin
 * 
 * @param gpio_num 
 */
void Button_Init(gpio_num_t gpio_num) 
{
    // Initialize the GPIO pin for the button
    gpio_reset_pin(gpio_num);
    gpio_set_direction(gpio_num, GPIO_MODE_INPUT);
    gpio_set_pull_mode(gpio_num, GPIO_PULLUP_ONLY); // Use pull-up resistor
}


/**
 * @brief Get the state object
 * 
 * @param gpio_num 
 * @return button_state_t 
 */
button_state_t get_state(gpio_num_t gpio_num) 
{
    // Read the state of the button
    int level = gpio_get_level(gpio_num);
    return (level == 0) ? PRESSED : RELEASED; // Active low button
}

/**
 * @brief Button structure initialization
 * 
 */
button_t _Button = 
{
    .Button_Init = Button_Init,
    .get_state = get_state
};

