/*
 * SPDX-FileCopyrightText: 2021-2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <sys/unistd.h>
#include "driver/adc_types_legacy.h"
#include "esp_err.h"
#include "freertos/FreeRTOSConfig_arch.h"
#include "freertos/idf_additions.h"
#include "freertos/projdefs.h"
#include "hal/adc_types.h"
#include "hal/touch_sensor_types.h"
#include "portmacro.h"
#include "sdkconfig.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_adc/adc_continuous.h"
#include "soc/soc_caps.h"

adc_channel_t channels[2] = {ADC1_CHANNEL_0, ADC1_CHANNEL_3};
int ADC_DATA[2];
int voltage[2];

adc_continuous_handle_t adc_handle;
TaskHandle_t cb_task;

static bool IRAM_ATTR callback(adc_continuous_handle_t handle, const adc_continuous_evt_data_t *edata, void *user_data)
{
    BaseType_t mustYield = pdFALSE;
    vTaskNotifyGiveFromISR(cb_task, &mustYield);
    return (mustYield == pdTRUE);
}

void cbTask(void *parameters)
{
    uint8_t buf[30];
    uint32_t rxLen = 0;
    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        adc_continuous_read(adc_handle, buf, 12, &rxLen, 0);
        for (int i = 0; i < rxLen; i += SOC_ADC_DIGI_RESULT_BYTES)
        {
            adc_digi_output_data_t *p = (adc_digi_output_data_t *)&buf[i];
            uint16_t channel = p->type1.channel;
            uint16_t data = p->type1.data;
            if (channel == ADC1_CHANNEL_0)
                ADC_DATA[0] = data;
            if (channel == ADC1_CHANNEL_3)
                ADC_DATA[1] = data;
        }
    }
}

void ADC_Init(adc_channel_t *channels, uint8_t numChannels)
{
    // handle configuration
    adc_continuous_handle_cfg_t handle_config = {
        .conv_frame_size = 12,
        .max_store_buf_size = 24,
    };
    ESP_ERROR_CHECK(adc_continuous_new_handle(&handle_config, &adc_handle));

    // ADC Configuration with Channels
    adc_continuous_config_t adc_cnfig = {
        .pattern_num = numChannels,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
        .format = ADC_DIGI_OUTPUT_FORMAT_TYPE1,
        .sample_freq_hz = 20 * 1000};
    adc_digi_pattern_config_t channel_config[2];
    for (int i = 0; i < numChannels; i++)
    {
        channel_config[i].channel = channels[i];
        channel_config[i].atten = ADC_ATTEN_DB_12;
        channel_config[i].bit_width = ADC_BITWIDTH_12;
        channel_config[i].unit = ADC_UNIT_1;
    }
    adc_cnfig.adc_pattern = channel_config;
    ESP_ERROR_CHECK(adc_continuous_config(adc_handle, &adc_cnfig));

    // Callback Configuration
    adc_continuous_evt_cbs_t cb_config = {
        .on_conv_done = callback,
    };
    ESP_ERROR_CHECK(adc_continuous_register_event_callbacks(adc_handle, &cb_config, NULL));
}

void app_main(void)
{
    xTaskCreate(cbTask, "Callback Task", 4096, NULL, 0, &cb_task);
    ADC_Init(channels, 2);
    ESP_ERROR_CHECK(adc_continuous_start(adc_handle));

    uint32_t start_time = xTaskGetTickCount();     // lấy thời điểm bắt đầu
    const uint32_t duration = pdMS_TO_TICKS(5000); // 5 giây

    while (xTaskGetTickCount() - start_time < duration)
    {
        voltage[0] = ADC_DATA[0] * 3300 / 4095;
        voltage[1] = ADC_DATA[1] * 3300 / 4095;
        printf("CH0:%d\t CH3:%d\t mV[0]:%d\t mV[3]:%d\n",
               ADC_DATA[0], ADC_DATA[1], voltage[0], voltage[1]);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    // Dừng ADC sau khi đủ thời gian
    ESP_ERROR_CHECK(adc_continuous_stop(adc_handle));
    ESP_ERROR_CHECK(adc_continuous_deinit(adc_handle));
    printf("ADC stopped after 5 seconds\n");

    vTaskDelete(cb_task); // xóa task callback nếu không cần nữa
}
