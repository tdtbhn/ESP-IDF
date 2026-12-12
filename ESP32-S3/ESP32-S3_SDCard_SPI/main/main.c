#include "lib_SDCard.h"


void app_main(void)
{
    // Khởi tạo với chân mặc định
    if (sdcard.sdcard_init_default() != ESP_OK) {
        return;
    }

    // Lấy thông tin
    sdcard_info_t info;
    sdcard.sdcard_get_info(&info);
    ESP_LOGI("MAIN", "Card name: %s, Capacity: %lu MB", info.name, info.capacity);

    // Tạo file
    sdcard.sdcard_create_file("/sdcard/hello.txt", "Hello World!", 12);
    // Đọc file
    char buffer[256];
    size_t read_bytes;
    sdcard.sdcard_read_file("/sdcard/hello.txt", buffer, sizeof(buffer), &read_bytes);

    // Liệt kê file
    sdcard.sdcard_list_files("/sdcard");

    // Xóa file
    sdcard.sdcard_delete_file("/sdcard/hello.txt");

    // Tháo
    sdcard.sdcard_unmount();
}