#include "oled.h"
#include "oled_driver.h"

const char *TAG = "OLED";

#define I2C_MASTER_SCL_IO 22      /*!< GPIO number for I2C master clock */
#define I2C_MASTER_SDA_IO 21      /*!< GPIO number for I2C master data */
#define I2C_MASTER_NUM I2C_NUM_1  /*!< I2C port number for master dev */
#define I2C_MASTER_FREQ_HZ 100000 /*!< I2C master clock frequency */

static ssd1306_handle_t dev = NULL;

/**
 * @brief Khởi tạo I2C
 */
static void i2c_bus_init(void)
{
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
        .clk_flags = I2C_SCLK_SRC_FLAG_FOR_NOMAL,
    };

    ESP_ERROR_CHECK(i2c_param_config(I2C_MASTER_NUM, &conf));
    ESP_ERROR_CHECK(i2c_driver_install(I2C_MASTER_NUM, conf.mode, 0, 0, 0));
}

/**
 * @brief Khởi tạo SSD1306
 */
void Oled_Init(void)
{
    ESP_LOGI(TAG, "OLED initialization");
    i2c_bus_init();
    dev = ssd1306_create(I2C_MASTER_NUM, SSD1306_I2C_ADDRESS);
    if (dev == NULL)
    {
        ESP_LOGE(TAG, "Failed to initialize SSD1306");
        return;
    }
    ssd1306_clear_screen(dev, 0x00);
    ssd1306_refresh_gram(dev);
}

/**
 * @brief Get SSD1306 handle
 */
ssd1306_handle_t Oled_GetHandle(void)
{
    return dev;
}

/**
 * @brief Get OLED Driver with Function Pointers
 */
static oled_driver_t oled_driver = {
    .draw_char = ssd1306_draw_char,
    .draw_string = ssd1306_draw_string,
    .draw_num = ssd1306_draw_num,
    .draw_1616char = ssd1306_draw_1616char,
    .draw_3216char = ssd1306_draw_3216char,
    .draw_bitmap = ssd1306_draw_bitmap,
    .fill_point = ssd1306_fill_point,
    .fill_rectangle = ssd1306_fill_rectangle,
    .clear_screen = ssd1306_clear_screen,
    .refresh_gram = ssd1306_refresh_gram,
    .init = ssd1306_init,
};

oled_driver_t *Oled_GetDriver(void)
{
    return &oled_driver;
}
