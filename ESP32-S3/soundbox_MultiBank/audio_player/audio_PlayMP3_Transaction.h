#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Phat thong bao giao dich: "Da nhan" + so tien + "dong".
 *
 * Cac file MP3 duoc chon theo mien da cau hinh bang Audio_SetVoiceRegion().
 * Ho tro so tien tu 0 den 999999999999.
 */
esp_err_t Audio_PlayMP3_Transaction(uint64_t amount);

/**
 * @brief Phat lich su giao dich: thong bao lich su + so tien + "dong".
 *
 * Cac file MP3 duoc chon theo mien da cau hinh bang Audio_SetVoiceRegion().
 * Ho tro so tien tu 0 den 999999999999.
 */
esp_err_t Audio_PlayMP3_TransactionHistory(uint64_t amount);

/** API tuong thich kieu goi cua PlayMP3File(). */
void PlayMP3_Transaction(uint64_t amount);
void PlayMP3_TransactionHistory(uint64_t amount);


esp_err_t Audio_EnqueueTransaction(uint64_t amount);

/** @brief So ban tin giao dich dang cho phat, ke ca ban tin dang phat. */
int Audio_TransactionPendingCount(void);

#ifdef __cplusplus
}
#endif
