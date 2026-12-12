#pragma once

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Ten cac file thong bao trong thu muc voice cua ngon ngu hien tai. */
#define NO1  "No1.mp3"
#define NO2  "No2.mp3"  // Vui lòng lắp thẻ sim rồi khởi động lại thiết bị
#define NO3  "No3.mp3"  // Vui lòng kích hoạt thẻ SIM trước khi sử dụng
#define NO4  "No4.mp3"  // Vui lòng đợi trong khi mạng đang kết nối
#define NO5  "No5.mp3"  // Kết nối mạng thành công
#define NO6  "No6.mp3"  // Kết nối thất bại, vui lòng kiểm tra tín hiệu mạng
#define NO7  "No7.mp3"  // Kết nối tới ứng dụng thành công
#define NO8  "No8.mp3"  // Kết nối tới ứng dụng thất bại
#define NO9  "No9.mp3"  // Thanh toán thành công
#define NO10 "No10.mp3" // Đây là giao dịch cuối cùng
#define NO11 "No11.mp3" // Đây là giao dịch mới nhất
#define NO12 "No12.mp3" // Không có ghi nhận giao dịch nào
#define NO13 "No13.mp3" // Đang khôi phục cài đặt gốc, nhấn nút chức năng thêm một lần để xác nhận, hoặc chờ để hủy
#define NO14 "No14.mp3" // Khôi phục cài đặt gốc thành công, đang thực hiện khởi động lại thiết bị
#define NO15 "No15.mp3" // Khôi phục cài đặt gốc thất bại, đang thực hiện khởi động lại thiết bị
#define NO16 "No16.mp3" // Tín hiệu mạng tốt
#define NO17 "No17.mp3" // Tín hiệu mạng trung bình
#define NO18 "No18.mp3" // Tín hiệu mạng yếu
#define NO19 "No19.mp3" // Không có tín hiệu mạng
#define NO20 "No20.mp3" // Pin còn
#define NO21 "No21.mp3" // Âm lượng đã đạt mức cao nhất
#define NO22 "No22.mp3" // Âm lượng đã đạt mức thấp nhất
#define NO23 "No23.mp3" // Pin yếu, vui lòng cắm sạc
#define NO24 "No24.mp3" // Pin đang sạc
#define NO25 "No25.mp3" // Pin đã được sạc đầy, vui lòng rút dây sạc
#define NO26 "No26.mp3" // Thiết bị đang cập nhật phần mềm, vui lòng đợi trong giây lát
#define NO27 "No27.mp3" // Thiết bị cập nhật phần mềm thành công, đang thực hiện khởi động lại
#define NO28 "No28.mp3" // Thiết bị cập nhật phần mềm thất bại, đang thực hiện khởi động lại
#define NO29 "No29.mp3" // Đang tiến hành kết nối với ứng dụng
#define NO30 "No30.mp3" // Thiết bị sắp sập nguồn, vui lòng cắm sạc ngay
#define NO31 "No31.mp3" // Mất kết nối đến ứng dụng, vui lòng kiểm tra tín hiệu mạng
#define NO32 "No32.mp3" // Ấn giữ nút tăng âm lượng để vào chế độ kết nối Wifi hoặc nút giảm âm lượng để vào chế độ kết nối bằng thẻ SIM
#define NO33 "No33.mp3" // Vào chế độ kết nối bằng wifi, vui lòng đợi trong giây lát
#define NO34 "No34.mp3" // Vào chế độ kết nối bằng thẻ SIM
#define NO35 "No35.mp3" // Đang tiến hành kết nối với máy chủ
#define NO36 "No36.mp3" // Kết nối máy chủ thành công
#define NO37 "No37.mp3" // Kết nối máy chủ thất bại
#define NO38 "No38.mp3" // Mở trình duyệt và truy cập một chín hai chấm một sáu tám chấm sáu tám chấm sáu tám để thiết lập mạng
#define NO39 "No39.mp3" // Đang vào chế độ cài đặt giọng đọc, vui lòng nhấn nút chức năng để chọn giọng mong muốn
#define NO40 "No40.mp3" // Đây là giọng miền Bắc
#define NO41 "No41.mp3" // Đây là giọng miền Trung
#define NO42 "No42.mp3" // Đây là giọng miền Nam
#define NO43 "No43.mp3" // Đã cài đặt giọng đọc miền Bắc
#define NO44 "No44.mp3" // Đã cài đặt giọng đọc miền Trung
#define NO45 "No45.mp3" // Đã cài đặt giọng đọc miền Nam
#define NO46 "No46.mp3" // Thoát chế độ cài đặt giọng đọc
#define NO47 "No47.mp3" // Mất kết nối đến máy chủ, vui lòng kiểm tra tín hiệu mạng
#define NO48 "No48.mp3" // Vui lòng quét mã QR wifi trên thiết bị, để kết nối điện thoại với loa
#define NO49 "No49.mp3" // Đang tiến hành hủy kết nối với ứng dụng
#define NO50 "No50.mp3" // Hủy kết nối thành công, đang thực hiện khởi động lại thiết bị
#define NO51 "No51.mp3" // Hủy kết nối thất bại, đang thực hiện khởi động lại thiết bị
#define NO52 "No52.mp3" // Vào chế độ kết nối wifi, vui lòng đợi trong giây lát
#define NO53 "No53.mp3" // Thiết bị đang cập nhật cấu hình, vui lòng đợi trong giây lát
#define NO54 "No54.mp3" // Cập nhật cấu hình thành công, đang thực hiện khởi động lại
#define NO55 "No55.mp3" // Cập nhật cấu hình thất bại, đang thực hiện khởi động lại

/** Mien giong doc duoc dung de tao duong dan file MP3. */
typedef enum {
    AUDIO_VOICE_REGION_NORTH = 0,
    AUDIO_VOICE_REGION_CENTRAL,
    AUDIO_VOICE_REGION_SOUTH,
} audio_voice_region_t;

/**
 * @brief Khoi tao player va mach anti-pop dung chung.
 *
 * Goi mot lan sau audio_board_init(). Codec duoc cho on dinh trong khi PA
 * van tat, nham tranh xung "bup" khi bat dau phat am thanh.
 */
esp_err_t Audio_PlayMP3Init(void);
/*================================================================*/

/**
 * @brief Chon mien giong doc cho cac lan goi PlayMP3File tiep theo.
 *
 * Mien mac dinh khi khoi dong la AUDIO_VOICE_REGION_NORTH.
 */
esp_err_t Audio_SetVoiceRegion(audio_voice_region_t region);

/** @brief Lay mien giong doc dang duoc chon. */
audio_voice_region_t Audio_GetVoiceRegion(void);

/**
 * @brief Tao duong dan SPIFFS tu mien va ten file.
 *
 * No9.mp3, on.mp3, off.mp3 va r.mp3 uu tien file trong
 * voice_multibank/voice_multibank_<mien>.
 * Neu file multibank khong ton tai hoac rong thi dung voice_<mien>_default.
 * Cac file con lai duoc tro vao voice_<mien>_general.
 */
esp_err_t Audio_ParseMP3Path(const char *audio_file_name,
                             audio_voice_region_t region,
                             char *path,
                             size_t path_size);

/**
 * @brief Phat dong bo mot file MP3 tu SPIFFS.
 *
 * @param audio_file_name Chi ten file MP3, khong kem duong dan.
 *
 * Vi du:
 * @code
 * #define NO1 "No1.mp3"
 * Audio_SetVoiceRegion(AUDIO_VOICE_REGION_NORTH);
 * Audio_PlayMP3File(NO1);
 * Audio_PlayMP3File("on.mp3");
 * @endcode
 *
 * Ham tu tao duong dan theo mien dang chon:
 * - 4 file dac biet: uu tien
 *   /spiffs/voice_multibank/voice_multibank_<mien>/<ten_file>, sau do
 *   fallback ve /spiffs/voice_<mien>_default/<ten_file>
 * - Cac file con lai: /spiffs/voice_<mien>_general/<ten_file>
 *
 * Ham block task goi cho den khi file phat xong.
 *
 * @return
 * - ESP_OK: phat thanh cong.
 * - ESP_ERR_INVALID_ARG: con tro NULL, chuoi rong, hoac khong phai .mp3.
 * - ESP_ERR_NOT_SUPPORTED: URI HTTP/HTTPS khong duoc ho tro.
 * - Ma loi tu audio_player neu khoi tao/phat file that bai.
 */
esp_err_t Audio_PlayMP3File(const char *audio_file_name);

/*============= DAV Test Battery  ===============*/
/**
 * @brief Phat thong bao "Pin con <muc pin> phan tram".
 *
 * Phan tram duoc map xuong bac 5 gan nhat ben duoi:
 * 0..4 -> 0, 5..9 -> 5, ..., 75 -> 75, 80 -> 80, ..., 95 -> 95, 100 -> 100.
 * battery_get_percent() von da tra ve boi cua 5 nen thuc te chi la doc thang.
 * Ham block task goi cho den khi phat xong ca chuoi.
 */
esp_err_t Audio_PlayMP3BatteryPercent(int percent);

/** @brief Nhu Audio_PlayMP3BatteryPercent(), nhung phat gop truoc mot file
 * tin hieu mang (NO16/17/18/19) thanh MOT lan phat lien tuc, khong the bi
 * giao dich realtime chen vao giua. */
esp_err_t Audio_PlayMP3NetworkStatusAndBattery(const char *network_file, int percent);
/*===========================================*/

/**
 * @brief API tuong thich voi speak.h cu.
 *
 * Co the goi truc tiep bang macro ten file:
 * @code
 * #define NO1 "No1.mp3"
 * PlayMP3File(NO1);
 * @endcode
 *
 * Ham nay goi Audio_PlayMP3File() va ghi log neu co loi.
 */
void PlayMP3File(const char *audio_file_name);

#ifdef __cplusplus
}
#endif
