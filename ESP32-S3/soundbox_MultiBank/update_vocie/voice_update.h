#ifndef __VOICE_UPDATE_H__
#define __VOICE_UPDATE_H__

#include "audio_Unzip.h" /* AUDIO_UNZIP_*: goc cac thu muc voice tren SPIFFS */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Cap nhat le tung file voice tu mot goi zip long nhau.
 *
 * Cau truc goi:
 *      /spiffs/voice_VNPT.zip
 *          config.txt              (tuy chon)
 *          north_general.zip       -> ben trong la cac file .mp3
 *          central_general.zip
 *          south_general.zip
 *          north_default.zip
 *          ...
 *
 * Luong:
 *   1. Thay /spiffs/voice_VNPT.zip -> tao thu muc /spiffs/voice_VNPT roi giai
 *      nen vao do (dung Audio_UnzipArchive() cua module minizip trong project).
 *   2. Quet tiep *.zip vua bung ra, moi zip con lai giai nen vao mot thu muc
 *      trung ten voi no (north_general.zip -> /spiffs/voice_VNPT/north_general).
 *      Lap lai toi da VOICE_UPDATE_MAX_DEPTH cap.
 *   3. Voi moi thu muc thu duoc, thay the tung file .mp3 sang dung vi tri
 *      tren thiet bi.
 *   4. Xoa file zip goc va don sach /spiffs/voice_VNPT.
 *
 * KHONG tao thu muc /spiffs/voice_VNPT khi chua co file zip. Khi khong co goi
 * moi, ham chi kiem tra xem lan truoc co sot lai thu muc goi khong de don not.
 *
 * Luu y: vi goi bi xoa ngay sau khi ap dung, ban va KHONG duoc phuc hoi tu dong.
 * Audio_UnzipVoice3Region() / Audio_UnzipVoiceMultibank() ghi de lai toan bo thu
 * muc voice, nen phai chay VoiceUpdate_* SAU hai ham do; neu sau nay thiet bi
 * giai nen lai goi voice day du thi cac file da va se mat va phai nap lai goi.
 *
 * Rule suy duong dan dich (khi config.txt khong chi dinh khac), theo dung layout
 * ma Audio_ParseMP3Path() doc:
 *      <mien>_general           -> /spiffs/<mien>_general/<file>
 *      <mien>_default           -> /spiffs/<mien>_default/<file>
 *      <mien>_multibank         -> /spiffs/voice_multibank/voice_multibank_<mien>/<file>
 * Ten thu muc kieu voice_north_general / voice_multibank_north (dung trong cac
 * goi OTA voice hien co) cung duoc nhan.
 *
 * config.txt (neu co) la JSON, mot object hoac mot mang object {fr, to}, chi
 * dung de ghi de rule cho tung file hoac tung thu muc cu the. Khong co / rong /
 * sai cu phap thi toan bo goi chay theo rule tu dong.
 */

#define PATH_VOICE_UPDATE_ZIP     AUDIO_UNZIP_ROOT_PATH "/voice_VNPT.zip"
#define VOICE_UPDATE_CONFIG_NAME  "config.txt"
#define VOICE_UPDATE_SWAP_NAME    ".swap.tmp"
#define VOICE_UPDATE_ZIP_EXT      ".zip"
#define VOICE_UPDATE_MP3_EXT      ".mp3"

#define VOICE_UPDATE_CFG_BUF      2048
#define VOICE_UPDATE_MAX_ENTRIES  32   /* so muc toi da moi lan quet thu muc    */
#define VOICE_UPDATE_MAX_ZIPS     16   /* so zip con toi da moi cap             */
#define VOICE_UPDATE_MAX_DIRS     16   /* so thu muc voice toi da trong mot goi */
#define VOICE_UPDATE_MAX_DEPTH    3    /* do sau giai nen long nhau             */
#define VOICE_UPDATE_NAME_LEN     48
#define VOICE_UPDATE_PATH_MAX     160
#define VOICE_UPDATE_COPY_BUF     1024
#define VOICE_UPDATE_MIN_ZIP_SIZE 128
#define VOICE_UPDATE_MIN_MP3_SIZE 512
#define VOICE_UPDATE_MAX_MP3_SIZE (512 * 1024)

/* Thoi gian cho fs_guard truoc khi bo qua mot file (player giu guard suot lan phat) */
#define VOICE_UPDATE_FS_WAIT_MS   10000
/* Rieng luc DOC version thi cho ngan roi dung cache: ham do duoc goi tu task
 * MQTT moi lan dung ban tin trang thai, khong duoc treo o do ca chuc giay chi
 * vi thiet bi dang doc mot giao dich. */
#define VOICE_UPDATE_FS_READ_MS   500

/* Chuoi goi minizip + SPIFFS/VFS an nhieu stack hon main task nen phai co task rieng */
#define VOICE_UPDATE_TASK_STACK   8192
#define VOICE_UPDATE_TASK_PRIO    5

/* Ma tra ve cua VoiceUpdate_CheckAndApply() / VoiceUpdate_Startup() */
#define VOICE_UPDATE_OK           0    /* da ap xong goi moi                    */
#define VOICE_UPDATE_ERR_BUSY     (-1) /* dang co mot lan cap nhat khac chay    */
#define VOICE_UPDATE_ERR_NO_MEM   (-2) /* khong du RAM cho vung lam viec        */
#define VOICE_UPDATE_ERR_NO_ZIP   (-3) /* khong co goi moi (khong phai loi)     */
#define VOICE_UPDATE_ERR_UNZIP    (-4) /* giai nen goi that bai                 */
#define VOICE_UPDATE_ERR_APPLY    (-5) /* co file khong ap duoc                 */
#define VOICE_UPDATE_ERR_TASK     (-6) /* khong tao duoc task                   */

/*
 * Chay ngay tren task dang goi. Task do phai co it nhat
 * VOICE_UPDATE_TASK_STACK byte stack.
 */
int VoiceUpdate_CheckAndApply(void);

/*
 * Diem vao dung trong main va trong luong cap nhat qua MQTT: tao task rieng co
 * du stack, chay VoiceUpdate_CheckAndApply() roi cho xong moi tra ve.
 * Goi SAU audio_unzip_startup() va audio_unzip_multibank(), neu goi truoc thi
 * ban va se bi hai ham do ghi de ngay trong cung lan boot.
 */
int VoiceUpdate_Startup(void);

/* ------------------------------------------------------------------------- */
/* Version cua goi voice general                                              */
/*                                                                            */
/* Nam trong mot file rieng tren SPIFFS chu khong trong data_login.json:       */
/* data_login.voiceVersion la version goi giong theo bank (lenh               */
/* configBrandName), con day la version goi voice general (lenh updateVoice).  */
/* Hai thu doc lap nhau, bao cao len server bang hai truong khac nhau.         */
/* ------------------------------------------------------------------------- */
/* File nay duoc dong san vao anh SPIFFS (spiffs/audioVersion.txt) voi noi dung
 * AUDIO_VERSION_LEGACY, lan doc dau tien se quy no ve AUDIO_VERSION_DEFAULT. */
#define AUDIO_VERSION_FILE     AUDIO_UNZIP_ROOT_PATH "/audioVersion.txt"
/* Moc khoi diem cua lo may hien tai: may cu ghi "Audio_Multibank_V1.0" deu duoc
 * quy ve day. Cac ban voice moi do server day xuong (lenh updateVoice) se ghi
 * de bang so version cua no ("2", "3"...). */
#define AUDIO_VERSION_DEFAULT  "1"
#define AUDIO_VERSION_LEGACY   "Audio_Multibank_V1.0"
#define AUDIO_VERSION_LEN      32

/*
 * Ghi version xuong file. Ghi ra file tam roi doi ten de len, nen mat dien
 * giua chung khong de lai file rong (file rong = mat version that).
 * Tra ve 0 khi thanh cong.
 *      Ex: Audio_WriteVersion(AUDIO_VERSION_FILE, "1.0.2");
 */
int Audio_WriteVersion(const char *vsAddressFilePath, const char *version);

/*
 * Doc version dang dung. File mat / rong -> tra AUDIO_VERSION_DEFAULT va tao
 * lai file. May lo cu ghi AUDIO_VERSION_LEGACY -> quy ve AUDIO_VERSION_DEFAULT.
 * Ket qua nam trong buffer static noi bo, luon null-terminated, khong bao gio
 * tra ve NULL.
 *      Ex: prv_copy_string(fields->voiceGeneralVersion, sizeof(...),
 *                          Audio_ReadVersion(AUDIO_VERSION_FILE));
 */
const char *Audio_ReadVersion(const char *vsAddressFilePath);

#ifdef __cplusplus
}
#endif

#endif /* __VOICE_UPDATE_H__ */
