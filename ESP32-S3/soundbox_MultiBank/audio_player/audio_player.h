#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*playDoneCb_t)(void);

/*
 * Muc uu tien cua mot lan phat (SRS Tingpay_FW03 / FW05).
 *
 * NORMAL: tieng do nguoi dung / he thong sinh ra (lich su giao dich, pin, tin
 *         hieu, thong bao trang thai...). Co the bi cat ngang khi co thong bao
 *         bien dong so du.
 * URGENT: thong bao giao dich moi. Duoc phuc vu truoc moi ban tin NORMAL dang
 *         cho, va KHONG bao gio bi cat - nhieu giao dich ve lien tiep thi phat
 *         lan luot, khong phat de len nhau.
 */
typedef enum {
    AUDIO_PRIO_NORMAL = 0,
    AUDIO_PRIO_URGENT = 1,
} audio_prio_t;

/*
 * Ma tra ve khi mot lan phat NORMAL bi cat ngang de nhuong duong cho thong bao
 * giao dich moi, hoac bi huy trong luc con nam trong hang doi.
 */
#define AUDIO_PLAYER_ABORTED  ESP_ERR_NOT_FINISHED

// 初始化播放器模块（一次性）
esp_err_t audio_player_init(void);

// 同步播放本地文件（阻塞直到完毕）
esp_err_t audio_player_play_sync(const char *uri);

// Nhu audio_player_play_sync() nhung chon duoc muc uu tien.
esp_err_t audio_player_play_sync_prio(const char *uri, audio_prio_t prio);

// 同步无缝播放多个本地文件（全部必须是同格式：推荐相同采样率/编码的 MP3）
esp_err_t audio_player_play_sequence_sync(const char *uris, int level);

// Phat dong bo mot danh sach duong dan phan tach boi dau phay tren cung pipeline.
// Moi phan tu co the la ten resource cu hoac duong dan tuyet doi /spiffs/...
esp_err_t audio_player_play_path_sequence_sync(const char *uris);

// Nhu audio_player_play_path_sequence_sync() nhung chon duoc muc uu tien.
esp_err_t audio_player_play_path_sequence_sync_prio(const char *uris,
                                                    audio_prio_t prio);

/**
 * @brief Nhu audio_player_play_path_sequence_sync_prio() nhung KHONG cho task
 * goi phai doi phat xong (xep hang roi tra ve ngay).
 *
 * Dung cho cac nguon submit lien tuc, khong duoc block (vd process_task nhan
 * ban tin MQTT): submit thang vao hang doi cua muc uu tien tuong ung, khong
 * qua tang trung gian nao - tranh khe ho race giua "giao dich truoc vua phat
 * xong" va "giao dich sau kip xep hang lai", khien mot ban tin NORMAL khac
 * chen duoc vao giua trong luc backlog URGENT van con.
 */
esp_err_t audio_player_play_path_sequence_async_prio(const char *uris,
                                                      audio_prio_t prio);

/** @brief So ban tin URGENT dang cho + dang phat (hang doi + lan dang chay). */
int audio_player_urgent_pending_count(void);

/*
 * Thoi gian phat toi thieu duoc bao dam cho mot lan phat NORMAL truoc khi no co
 * the bi mot lan phat NORMAL khac cat ngang (AUDIO_PREEMPT_SOFT).
 *
 * Khong co nguong nay thi nguoi dung bam nut lien tuc se cat cau dang doc sau
 * vai chuc ms - tai xuong chi con la tieng nhiu ngan, va do dung/dung lai
 * pipeline ton ~400ms/lan nen thiet bi khong kip phat gi ca. 400ms ~ 2 am tiet,
 * du de nghe ra la co gi do dang phat.
 */
#define AUDIO_MIN_PLAY_MS 400

typedef enum {
    /*
     * Cat ngay lap tuc, khong cho du AUDIO_MIN_PLAY_MS. Danh cho thong bao bien
     * dong so du (SRS Tingpay_FW03: giao dich moi phai duoc uu tien ngay).
     */
    AUDIO_PREEMPT_NOW = 0,
    /*
     * Cho lan phat hien tai chay du AUDIO_MIN_PLAY_MS roi moi cat. Danh cho thao
     * tac cua nguoi dung (SRS Tingpay_FW05): van doi chuc nang duoc, nhung khong
     * bao gio de lai mot manh am thanh cut ngun.
     */
    AUDIO_PREEMPT_SOFT,
} audio_preempt_mode_t;

/*
 * Cat ngang lan phat NORMAL dang chay va huy moi ban tin NORMAL con dang cho
 * trong hang doi, de nhuong duong cho mot thong bao uu tien (giao dich moi)
 * hoac khi nguoi dung chuyen sang chuc nang khac.
 *
 * Ban tin con NAM TRONG HANG DOI bi huy ngay o ca hai che do; `mode` chi anh
 * huong den lan phat DANG CHAY.
 *
 * Lan phat dang chay duoc dung theo dung trinh tu chong "bup": tat PA truoc roi
 * moi ha pipeline. Do tre toi da ~20ms (cong thoi gian cho cua che do SOFT).
 *
 * Ban tin bi cat / bi huy tra ve AUDIO_PLAYER_ABORTED cho task da goi no, nen
 * khong task nao bi treo. Lan phat URGENT khong bao gio bi ham nay cat.
 */
void audio_player_preempt_normal(audio_preempt_mode_t mode);

// 异步播放（立即返回）；重复调用会打断上一次并播放新的
esp_err_t audio_player_play_async(const char *uri, int level);

// 异步播放且可停止（调用 audio_player_stop 可中断该次播放）
esp_err_t audio_player_play_async_stoppable(const char *uri, int level);

// 停止异步播放（若在播放）
esp_err_t audio_player_stop(void);

// 设置播放时的功放/codec 使能钩子（可为空）；on=true 开启，false 关闭
void audio_player_set_power_hook(void (*hook)(bool on));

/**
 * @brief PA/codec co dang bat (dang thuc su phat am thanh ra loa) hay khong.
 *
 * Dung de cac module khac (vi du battery_charger.c) tranh doc dien ap pin
 * dung luc loa dang keo dong - dong tai bien thien cua amp qua chung duong
 * nguon voi diem chia ap ADC pin co the lam sut ap tuc thoi, gay doc sai.
 */
bool audio_player_is_amp_on(void);

// 0..100 software gain percent applied on PCM after decoder (in addition to codec HW volume)
esp_err_t audio_player_set_softgain_percent(int percent);

/* Gioi han toc do doc cho phep. */
#define AUDIO_SPEED_MIN  0.5f
#define AUDIO_SPEED_MAX  2.0f

/**
 * @brief Dat toc do doc, GIU NGUYEN cao do giong.
 *
 * Keo gian/nen truc thoi gian bang WSOLA, chay ngay trong tang `gate` cua
 * pipeline nen khong sinh them task hay ring buffer nao. Khac han cach tang
 * sample rate cua I2S: cach do lam giong bi the the, con cach nay chi lam doc
 * nhanh hon, chat giong khong doi.
 *
 * @param speed 1.0 = nguyen ban; 1.25 = nhanh hon 25%; kep ve [0.5, 2.0].
 *              De 1.0 thi khong cap phat gi -> khong ton them RAM/CPU.
 *
 * Ap dung tu LAN PHAT KE TIEP (khong doi lan phat dang chay).
 */
esp_err_t audio_player_set_speed(float speed);

/** @brief Lay toc do doc dang dat. */
float audio_player_get_speed(void);

esp_err_t play_mp3_uri(const char *uri);

esp_err_t audio_player_play_asyncCB(const char *uri, playDoneCb_t cb);

#ifdef __cplusplus
}
#endif
