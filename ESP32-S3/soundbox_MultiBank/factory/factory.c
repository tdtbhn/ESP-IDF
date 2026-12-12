#include "factory.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "sdkconfig.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_console.h"
#include "argtable3/argtable3.h"
#include "linenoise/linenoise.h"
#include "esp_vfs_dev.h"
#include "esp_err.h"
#if defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
#include "esp_vfs_usb_serial_jtag.h"
#endif
#include "esp_system.h"

#include "board_def.h"
// AT server
#include "at_server.h"
#include "led.h"
#include "led_task.h"
#include "dev_info.h"
#include "power_ctrl.h"
#include "audio_player.h"
#include "soundbox_audio_res.h"
#include <errno.h>

static const char *TAG = "FACTORY";
#define FACTORY_FLAG_FPATH   "/spiffs/.factory_mode"

static bool factory_mode = false;

void factory_mode_start(void)
{
    ESP_LOGW(TAG, "Entering FACTORY MODE (engineering)");
    // audio_player_play_sync(TTS_ID_SYSTEM_POWER_ON);
    // 启动 AT 指令服务（USB/JTAG 或 UART0 由实现自动选择）
    at_server_start();
    factory_mode = true;
    // Hand LED ownership to factory mode; led_task stops driving the channels
    led_task_post(LED_EVT_FACTORY_ENTER);

    // 工程模式：不继续运行应用，保持空转，等待 AT
    while (1) {
            // 上电指示：RGB 依次点亮 500ms
        const int delay_ms = 500;
        led_off_all();
        led_on_chan(LED_CH_R);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
        led_off_all();
        led_on_chan(LED_CH_G);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
        led_off_all();
        led_on_chan(LED_CH_B);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

bool factory_check_and_start(const char *sn_cfg_path)
{
    (void)sn_cfg_path; // 改为从 NVS 判断，忽略文件路径

    device_info_t info = {0};
    esp_err_t err = appDevinfoSnGet(&info);
    if (err == ESP_OK && info.device_sn[0] != '\0') {
        ESP_LOGI(TAG, "Factory check: SN in NVS present: %s", info.device_sn);
        struct stat st = {0};
        if (stat(FACTORY_FLAG_FPATH, &st) != 0) {
            if (errno == ENOENT) {
                ESP_LOGW(TAG, "File not found: %s", FACTORY_FLAG_FPATH);
                return false;
            }
        }
        if(st.st_size > 0) {
            ESP_LOGW(TAG, "Factory flag file found: %s", FACTORY_FLAG_FPATH);
        } else {
            ESP_LOGI(TAG, "Factory flag file empty: %s", FACTORY_FLAG_FPATH);
            return false;
        }
    }

    ESP_LOGW(TAG, "Factory check: SN not found in NVS -> enter FACTORY MODE");
    power_hold_set(true);
    factory_mode_start();
    return true; // 不返回（工程模式阻塞），此处仅语义完整
}

bool is_factory_mode(void)
{
    return factory_mode;
}
// esptool.py --chip esp32s3 -p /dev/ttyS48 -b 460800 --before=default_reset --after=hard_reset --no-stub write_flash --flash_mode dout --flash_freq 80m --flash_size 8MB 0x0 soundbox_wifi_all.bin
// 检查网络连接	check_rssi	disable	AT+RSSI?	+RSSI: -56
// 检查MAC	check_MAC	enable	AT+MACADDR=R,0	+MACADDR: XX:XX:XX:XX:XX:XX
// 测试LED	test_led	enable	AT+PTLEDTEST=1,500,55,37,73,3	AT+PTRGBTEST=1,500,2,74,14
// 检查软硬件版本	check_vers	enable	AT+FSWVER	AT+FHWVER?
// 上传音频文件	upload_audio	enable	AT+QFOPEN="/spiffs/test.mp3",1 -> AT+QFWRITE=<fd>,<len> -> raw data -> AT+QFCLOSE=<fd>	+QFOPEN: <fd>
// 测试喇叭	test_audio	enable	AT+PTAUDIOTEST=1,"/spiffs/test.mp3",%d,%d,%d	循环播放指定文件
// 测试按键	test_button	enable	AT+PTBTNTEST=1,1,34,33,10	waitButtonClick()
// 测试充电	test_charge	enable	AT+PTCHARGETEST=1,1	
// 检查联网	check_net	disable	AT+PING=baidu.com	+PING: 32 bytes from XX.xx.xx.xx: icmp_seq=0 ttl=56 time=12.42 ms
// AT+WIFITEST="{wifi_name}","{wifi_pwd}"
// AT+PTBTNTEST=1,1,34,33,10
	// 2025-10-13 16:52:04,618 - __Dut__ - INFO - [dut] <- b'AT+QFOPEN=D:/test.amr,1\r'											
	// 2025-10-13 16:52:04,874 - __Dut__ - INFO - [dut] -> b'\r\n+QFOPEN: 257\r\n' [finish=True,TT=255.81ms]											
	// 2025-10-13 16:52:04,874 - __Dut__ - INFO - [dut] <- b'AT+QFWRITE=257,4102\r'											
	// 2025-10-13 16:52:04,878 - __Dut__ - INFO - [dut] -> b'\r\nCONNECT\r\n' [finish=True,TT=2.99ms]											
	// 2025-10-13 16:52:04,880 - __Dut__ - INFO - [dut] <- b'#!AMR\n<\x1aO#@\xb3\xb9\xe7\xe4\xe2\xd0H\xf5#W4@\x00B\xf5;\xdf\x0f\xf0\x00\x04\x0f&W\xaf\x0b\x80<R\x92\x7f\xb4\xa3\xb5\x1d#\xdd\xc15\x1bBb6Z\xe7\x89\xf9\xbd-'											
	// 2025-10-13 16:52:05,063 - __Dut__ - INFO - [dut] -> b'\r\n+QFWRITE: 4102,4102\r\n\r\nOK\r\n' [finish=True,TT=183.13ms]											
	// 2025-10-13 16:52:05,064 - __Dut__ - INFO - [dut] <- b'AT+QFCLOSE=257\r'											
	// 2025-10-13 16:52:05,065 - __Dut__ - INFO - [dut] -> b'\r\nOK\r\n' [finish=True,TT=1.00ms]
    
// [20:19:33.042]发→◇AT+QFOPEN=.factory_mode,1
// □
// [20:19:33.614]收←◆
// +QFOPEN: 1070233736

// OK

// [20:19:37.265]发→◇AT+QFWRITE=1070233736,12
// □
// [20:19:37.314]收←◆
// CONNECT

// [20:19:38.478]发→◇AT+CGDCONT
// □
// [20:19:38.513]收←◆
// +QFWRITE: 12,12

// OK

// [20:20:28.996]发→◇AT+QFCLOSE=1070233736
// □
// [20:20:29.014]收←◆
// OK