#include "lib_camera.h"

static const char *TAG = "CAMERA";
esp_err_t camera_init(void)
{
	camera_config_t config;
	config.ledc_channel = LEDC_CHANNEL_0;
	config.ledc_timer = LEDC_TIMER_0;

	config.pin_d0 = Y2_GPIO_NUM;
	config.pin_d1 = Y3_GPIO_NUM;
	config.pin_d2 = Y4_GPIO_NUM;
	config.pin_d3 = Y5_GPIO_NUM;
	config.pin_d4 = Y6_GPIO_NUM;
	config.pin_d5 = Y7_GPIO_NUM;
	config.pin_d6 = Y8_GPIO_NUM;
	config.pin_d7 = Y9_GPIO_NUM;
	config.pin_xclk = XCLK_GPIO_NUM;
	config.pin_pclk = PCLK_GPIO_NUM;
	config.pin_vsync = VSYNC_GPIO_NUM;
	config.pin_href = HREF_GPIO_NUM;
	config.pin_sccb_sda = SIOD_GPIO_NUM;
	config.pin_sccb_scl = SIOC_GPIO_NUM;
	config.pin_pwdn = PWDN_GPIO_NUM;
	config.pin_reset = RESET_GPIO_NUM;

	config.xclk_freq_hz = 20000000; // 20 MHz
	config.pixel_format = PIXFORMAT_JPEG;
	config.grab_mode = CAMERA_GRAB_LATEST;
	config.fb_count = 2;

	if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > 0)
	{
		config.frame_size = FRAMESIZE_5MP;
		config.jpeg_quality = 12;
		config.fb_location = CAMERA_FB_IN_PSRAM;
		ESP_LOGI(TAG, "PSRAM found - using optimal resolution");
	}
	else
	{
		config.frame_size = FRAMESIZE_96X96;
		config.jpeg_quality = 12;
		config.fb_location = CAMERA_FB_IN_DRAM;
		ESP_LOGW(TAG, "WARNING: No PSRAM detected - using low resolution");
	}

	// Khởi tạo camera
	esp_err_t err = ESP_FAIL;
	int retry = 0;
	while (err != ESP_OK && retry < 3)
	{
		ESP_LOGI(TAG, "Camera init attempt #%d...", retry + 1);
		err = esp_camera_init(&config);
		if (err != ESP_OK)
		{
			ESP_LOGE(TAG, "Camera init failed with error 0x%x", err);
			retry++;
			vTaskDelay(pdMS_TO_TICKS(500));
		}
	}

	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Camera init failed after multiple attempts!");
		return ESP_FAIL;
	}

	ESP_LOGI(TAG, "Camera Init Success!");

	sensor_t *s = esp_camera_sensor_get();
	if (!s)
	{
		ESP_LOGE(TAG, "ERROR: camera sensor not found!");
		return ESP_FAIL;
	}

	if (s)
	{
		s->set_vflip(s, 1); // Lật dọc
		s->set_denoise(s, 1); // 0 = tắt, 1 = bật
		s->set_gain_ctrl(s, 1); // auto gain
		s->set_whitebal(s, 1); // Bật cân bằng trắng tự động
		s->set_awb_gain(s, 1); // Bật tăng cường AWB
		s->set_exposure_ctrl(s, 1); // Bật auto exposure
		s->set_sharpness(s, 2); // Làm nét
	}

	// if (s)
	// {
	// 	s->set_denoise(s, 1); // 0 = tắt, 1 = bật
	// 	s->set_hmirror(s, 1); // Lật ngang
	// 	// s->set_vflip(s, 1);		 // Lật dọc
	// 	s->set_brightness(s, 1); // Tăng độ sáng
	// 	s->set_contrast(s, 1);	 // Tăng độ tương phản
	// 	// s->set_saturation(s, 1);				// Tăng độ bão hòa màu
	// 	s->set_whitebal(s, 1);					// Bật cân bằng trắng tự động
	// 	s->set_awb_gain(s, 1);					// Bật tăng cường AWB
	// 	s->set_exposure_ctrl(s, 1);				// Bật auto exposure
	// 	s->set_gain_ctrl(s, 1);					// Bật auto gain
	// 	s->set_gainceiling(s, GAINCEILING_64X); // Cho phép gain cao hơn
	// 	s->set_denoise(s, 1);					// Bật khử nhiễu
	// 	s->set_sharpness(s, 2);					// Làm nét
	// 	s->set_ae_level(s, 1);					// Ưu tiên ảnh sáng hơn một chút
	// }

	return ESP_OK;
}
