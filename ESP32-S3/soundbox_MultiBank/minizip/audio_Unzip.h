#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_UNZIP_ROOT_PATH                         "/spiffs"
#define AUDIO_UNZIP_3REGION_ZIP_PATH                  "/spiffs/Audio_Voices_3Regions.zip"
#define AUDIO_UNZIP_GENERAL_PATH                      "/spiffs/general"
#define AUDIO_UNZIP_DEFAULT_PATH                      "/spiffs/default"
#define AUDIO_UNZIP_MULTIBANK_PATH                    "/spiffs/multibank"

#define AUDIO_UNZIP_NORTH_GENERAL_PATH                "/spiffs/north_general"
#define AUDIO_UNZIP_CENTRAL_GENERAL_PATH              "/spiffs/central_general"
#define AUDIO_UNZIP_SOUTH_GENERAL_PATH                "/spiffs/south_general"

#define AUDIO_UNZIP_NORTH_DEFAULT_PATH                "/spiffs/north_default"
#define AUDIO_UNZIP_CENTRAL_DEFAULT_PATH              "/spiffs/central_default"
#define AUDIO_UNZIP_SOUTH_DEFAULT_PATH                "/spiffs/south_default"

#define AUDIO_UNZIP_NORTH_MULTIBANK_PATH              "/spiffs/voice_multibank/voice_multibank_north"
#define AUDIO_UNZIP_CENTRAL_MULTIBANK_PATH            "/spiffs/voice_multibank/voice_multibank_central"
#define AUDIO_UNZIP_SOUTH_MULTIBANK_PATH              "/spiffs/voice_multibank/voice_multibank_south"



/**
 * @brief Giai nen mot file ZIP vao thu muc dich.
 *
 * Ham chay dong bo va khong xoa file ZIP nguon. Cac entry tuyet doi hoac co
 * thanh phan ".." se bi tu choi de khong ghi file ra ngoai output_dir.
 */
esp_err_t Audio_UnzipArchive(const char *zip_file_path, const char *output_dir);

/**
 * @brief Giai nen goi OTA general cua 3 mien.
 *
 * Goi ZIP phai chua voice_north_general.zip, voice_central_general.zip va
 * voice_south_general.zip. Cac file MP3 duoc dua vao ba thu muc general dich.
 */
esp_err_t Audio_UnzipVoiceGeneral(const char *zip_file_path);

/**
 * @brief Giai nen goi OTA default cua 3 mien.
 *
 * Goi ZIP phai chua voice_north_default.zip, voice_central_default.zip va
 * voice_south_default.zip. Cac file MP3 duoc dua vao ba thu muc default dich.
 */
esp_err_t Audio_UnzipVoiceDefault(const char *zip_file_path);

/**
 * @brief Giai nen goi ZIP tong gom general va default cua 3 mien.
 *
 * Ham tu doc /spiffs/Audio_Voices_3Regions.zip. Goi ZIP phai chua ca 6 ZIP con
 * general/default. File ZIP tong va cac ZIP con duoc xoa sau khi xu ly.
 */
esp_err_t Audio_UnzipVoice3Region(void);

/**
 * @brief Giai nen goi voice multibank theo ten branch.
 *
 * Vi du branch_name="MSB" se doc /spiffs/voice_MSB.zip, giai nen tam vao
 * /spiffs/voice_multibank, sau do giai nen 3 ZIP con vao:
 * - /spiffs/voice_multibank/voice_multibank_north
 * - /spiffs/voice_multibank/voice_multibank_central
 * - /spiffs/voice_multibank/voice_multibank_south
 * branch_name chi duoc chua chu cai, chu so, dau '_' va dau '-'.
 *
 * File ZIP duoc xoa sau khi giai nen thanh cong. Neu giai nen loi, file ZIP
 * duoc giu lai de co the thu lai. Ham chay dong bo.
 */
esp_err_t Audio_UnzipVoiceMultibank(const char *branch_name);

/** @brief Tra ve 1 khi mot API giai nen cap cao dang chay, nguoc lai tra ve 0. */
int Audio_IsUnzipBusy(void);

/** @brief Xoa thu muc tam va ca 3 thu muc voice multibank vung mien. */
esp_err_t Audio_DeleteVoiceMultibankFiles(void);

void audio_unzip_multibank_task(void *arg);
void audio_unzip_multibank(const char *branch_name);
void audio_unzip_startup(void);

#ifdef __cplusplus
}
#endif
