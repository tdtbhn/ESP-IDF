#include "fs_guard.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG_FS = "FS_GUARD";

static SemaphoreHandle_t s_fs_mutex = NULL;

/* ===== Bang theo doi file dang mo =====
 * SPIFFS chi cho 5 file mo cung luc nen 8 o la du rong. */
#define FS_TRACK_MAX   8
#define FS_TRACK_PATH  56

typedef struct {
    FILE *f;
    char  path[FS_TRACK_PATH];
} fs_track_t;

static fs_track_t s_track[FS_TRACK_MAX];
static int s_track_count = 0;
static portMUX_TYPE s_track_mux = portMUX_INITIALIZER_UNLOCKED;

FILE *fs_fopen(const char *path, const char *mode)
{
    FILE *f = fopen(path, mode);
    if (!f) {
        return NULL;
    }
    portENTER_CRITICAL(&s_track_mux);
    s_track_count++;
    for (int i = 0; i < FS_TRACK_MAX; ++i) {
        if (s_track[i].f == NULL) {
            s_track[i].f = f;
            strncpy(s_track[i].path, path ? path : "?", FS_TRACK_PATH - 1);
            s_track[i].path[FS_TRACK_PATH - 1] = '\0';
            break;
        }
    }
    portEXIT_CRITICAL(&s_track_mux);
    return f;
}

int fs_fclose(FILE *f)
{
    if (!f) {
        return 0;
    }
    /* Xoa khoi bang TRUOC khi dong: sau fclose() con tro khong con hop le. */
    char closed[FS_TRACK_PATH];
    closed[0] = '\0';
    portENTER_CRITICAL(&s_track_mux);
    for (int i = 0; i < FS_TRACK_MAX; ++i) {
        if (s_track[i].f == f) {
            memcpy(closed, s_track[i].path, FS_TRACK_PATH);
            s_track[i].f = NULL;
            s_track[i].path[0] = '\0';
            break;
        }
    }
    if (s_track_count > 0) {
        s_track_count--;
    }
    portEXIT_CRITICAL(&s_track_mux);

    int fd = fileno(f);

    if (fflush(f) != 0) {
        ESP_LOGW(TAG_FS, "fflush loi (%s) errno=%d (%s)",
                 closed[0] ? closed : "?", errno, strerror(errno));
    }

    if (fd >= 0) {
        for (int i = 0; i < 3; ++i) {
            errno = 0;
            if (fsync(fd) == 0) {
                break;
            }
            ESP_LOGW(TAG_FS, "fsync loi lan %d (%s) errno=%d (%s), thu lai",
                     i + 1, closed[0] ? closed : "?", errno, strerror(errno));
            vTaskDelay(pdMS_TO_TICKS(10));   // cho GC/flash ranh roi thu lai
        }
    }

    errno = 0;
    int r = fclose(f);
    if (r != 0) {
        ESP_LOGE(TAG_FS, "fclose THAT BAI (%s) errno=%d (%s) -> RO 1 FD, con %d fd dang mo",
                 closed[0] ? closed : "?", errno, strerror(errno), s_track_count);
    }
    return r;
}

int fs_open_count(void)
{
    return s_track_count;
}

void fs_open_dump(const char *why)
{
    ESP_LOGE(TAG_FS, "=== %s: dang co %d file mo ===", why ? why : "dump", s_track_count);
    for (int i = 0; i < FS_TRACK_MAX; ++i) {
        if (s_track[i].f != NULL) {
            ESP_LOGE(TAG_FS, "   [%d] %s", i, s_track[i].path);
        }
    }
}

void fs_guard_init(void)
{
    if (!s_fs_mutex) {
        s_fs_mutex = xSemaphoreCreateRecursiveMutex();
    }
}

void fs_guard_take(void)
{
    fs_guard_init();
    if (s_fs_mutex) {
        xSemaphoreTakeRecursive(s_fs_mutex, portMAX_DELAY);
    }
}

bool fs_guard_take_timeout(TickType_t ticks)
{
    fs_guard_init();
    if (s_fs_mutex) {
        return xSemaphoreTakeRecursive(s_fs_mutex, ticks) == pdTRUE;
    }
    return false;
}

void fs_guard_give(void)
{
    if (s_fs_mutex) {
        xSemaphoreGiveRecursive(s_fs_mutex);
    }
}
