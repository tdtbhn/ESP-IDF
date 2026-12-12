// seq_spiffs_stream.c
#include "seq_spiffs_stream.h"
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>
#include "audio_element.h"
#include "audio_mem.h"
#include "esp_log.h"
#include "esp_err.h"
#include "audio_error.h"
#include "dev_info.h"
#include "ringbuf.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "osi_fifo.h"

static const char *TAG = "SEQ_SPIFFS";



/* ---------- 配置常量 ---------- */
#define PRELOAD_FIFO_SIZE   (8 * 1024)  
#define MAX_PATH_LEN      128
#define MAX_NAME_LEN      128
#define PRELOAD_TASK_STACK 4096
#define PRELOAD_TASK_PRIO   19        // 低于 I2S 任务 (20)

typedef struct {
    /* ----- URI 列表 ----- */
    char  *uris;
    char  *pstart;
    int    count;
    int    index;

    /* ----- 预加载线程控制 ----- */
    TaskHandle_t        preload_task;
    SemaphoreHandle_t   space_sem;     // 预加载线程等待缓冲空间
    SemaphoreHandle_t   data_sem;      // 读线程等待数据到达
    volatile bool       stop;
    volatile bool       finished;
    FILE *current_file;

    /* ----- FIFO ----- */
    osiFifo_t fifo;
    void *fifo_data;
    bool                first_file;
} seq_ctx_t;

static size_t fifo_bytes_locked(osiFifo_t *fifo)
{
    if (!fifo || !fifo->lock) {
        return 0;
    }
    SemaphoreHandle_t lock = (SemaphoreHandle_t)fifo->lock;
    xSemaphoreTakeRecursive(lock, portMAX_DELAY);
    size_t bytes = osiFifoBytes(fifo);
    xSemaphoreGiveRecursive(lock);
    return bytes;
}

/* ---------- 内部函数 ---------- */
static void preload_task_entry(void *arg);

static bool resolve_audio_path(const char *name, char *path, size_t path_size)
{
    int length;
    if (strncmp(name, "/spiffs/", 8) == 0) {
        length = snprintf(path, path_size, "%s", name);
    } else {
        const char *lang = config_get_language() == 0 ? "VN" : "EN";
        length = snprintf(path, path_size, "/spiffs/resource/%s/%s", lang, name);
    }
    return length >= 0 && (size_t)length < path_size;
}

/* ---------- ID3 跳过 ---------- */
static void skip_id3_if_needed(FILE *f)
{
    if (!f || ftell(f) != 0) return;
    uint8_t hdr[10];
    if (fread(hdr, 1, 10, f) != 10) { fseek(f, 0, SEEK_SET); return; }
    if (hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        int size = ((hdr[6] & 0x7F) << 21) | ((hdr[7] & 0x7F) << 14) |
                   ((hdr[8] & 0x7F) << 7)  | (hdr[9] & 0x7F);
        fseek(f, 10 + size, SEEK_SET);
        ESP_LOGD(TAG, "Skipped ID3 (%d bytes)", size + 10);
    } else {
        fseek(f, 0, SEEK_SET);
    }
}

static void preload_task_entry(void *arg)
{
    seq_ctx_t *ctx = (seq_ctx_t *)arg;
    char tmp[512];
    ESP_LOGI(TAG, "Preload task started: %s", ctx->pstart ? ctx->pstart : "<none>");
    while (!ctx->stop) {
        if (!ctx->pstart || ctx->pstart[0] == '\0') {
            break;
        }

        if (ctx->current_file == NULL) {
            char *pend = strchr(ctx->pstart, ',');
            int name_len = pend ? (pend - ctx->pstart) : strlen(ctx->pstart);
            if (name_len <= 0 || name_len >= MAX_NAME_LEN) {
                ESP_LOGE(TAG, "Invalid sequence path length: %d", name_len);
                ctx->pstart = pend ? pend + 1 : NULL;
                continue;
            }

            char name[MAX_NAME_LEN];
            memcpy(name, ctx->pstart, name_len);
            name[name_len] = '\0';

            char path[MAX_PATH_LEN];
            if (!resolve_audio_path(name, path, sizeof(path))) {
                ESP_LOGE(TAG, "Sequence path too long: %s", name);
                ctx->pstart = pend ? pend + 1 : NULL;
                continue;
            }

            ctx->pstart = pend ? pend + 1 : NULL;
            ctx->current_file = fopen(path, "rb");
            if (!ctx->current_file) {
                ESP_LOGW(TAG, "Preload open failed: %s", path);
                continue;
            }
            skip_id3_if_needed(ctx->current_file);
            ESP_LOGI(TAG, "Preload file: %s", name);
        }

        while (!ctx->stop && ctx->current_file) {
            int rs = fread(tmp, 1, sizeof(tmp), ctx->current_file);
            if (rs <= 0) {
                fclose(ctx->current_file);
                ctx->current_file = NULL;
                break;
            }

            while (!ctx->stop && (size_t)rs > osiFifoSpace(&ctx->fifo)) {
                if (ctx->space_sem) {
                    xSemaphoreTake(ctx->space_sem, portMAX_DELAY);
                } else {
                    vTaskDelay(1);
                }
            }
            if (ctx->stop) {
                break;
            }

            osiFifoPut(&ctx->fifo, tmp, rs);
            if (ctx->data_sem) {
                xSemaphoreGive(ctx->data_sem);
            }
        }
    }

    if (ctx->current_file) {
        fclose(ctx->current_file);
        ctx->current_file = NULL;
    }
    ctx->finished = true;
    if (ctx->data_sem) {
        xSemaphoreGive(ctx->data_sem);
    }
    if (ctx->space_sem) {
        xSemaphoreGive(ctx->space_sem);
    }
    ctx->preload_task = NULL;
    vTaskDelete(NULL);
}

/* ---------- audio_element 接口 ---------- */
static esp_err_t _open(audio_element_handle_t self)
{
    seq_ctx_t *ctx = (seq_ctx_t *)audio_element_getdata(self);
    ctx->first_file = true;
    ctx->finished = false;
    ctx->stop = false;
    ctx->current_file = NULL;
    ctx->preload_task = NULL;

    if (ctx->space_sem) {
        vSemaphoreDelete(ctx->space_sem);
    }
    if (ctx->data_sem) {
        vSemaphoreDelete(ctx->data_sem);
    }
    ctx->space_sem = xSemaphoreCreateBinary();
    if (!ctx->space_sem) {
        return ESP_ERR_NO_MEM;
    }
    ctx->data_sem = xSemaphoreCreateBinary();
    if (!ctx->data_sem) {
        vSemaphoreDelete(ctx->space_sem);
        ctx->space_sem = NULL;
        return ESP_ERR_NO_MEM;
    }

    ctx->pstart = ctx->uris;
    ESP_LOGI(TAG, "SEQ SPIFFS stream open, uris: %s",  ctx->uris);

    bool fifo_created = false;
    if (!ctx->fifo_data) {
        ctx->fifo_data = audio_calloc(1, PRELOAD_FIFO_SIZE);
        if (!ctx->fifo_data) {
            ESP_LOGE(TAG, "Failed to allocate FIFO data");
            return ESP_ERR_NO_MEM;
        }
        if (!osiFifoInit(&ctx->fifo, ctx->fifo_data, PRELOAD_FIFO_SIZE)) {
            ESP_LOGE(TAG, "Failed to create FIFO");
            audio_free(ctx->fifo_data);
            ctx->fifo_data = NULL;
            return ESP_ERR_NO_MEM;
        }
        fifo_created = true;
    } else {
        osiFifoReset(&ctx->fifo);
    }

    char *pend = strchr(ctx->pstart, ',');
    int name_len = pend ? (pend - ctx->pstart) : strlen(ctx->pstart);
    if (name_len <= 0 || name_len >= MAX_NAME_LEN) {
        ESP_LOGE(TAG, "Invalid first sequence path length: %d", name_len);
        return ESP_ERR_INVALID_ARG;
    }
    char name[MAX_NAME_LEN];
    memcpy(name, ctx->pstart, name_len);
    name[name_len] = '\0';

    char path[MAX_PATH_LEN];
    if (!resolve_audio_path(name, path, sizeof(path))) {
        ESP_LOGE(TAG, "First sequence path too long: %s", name);
        return ESP_ERR_INVALID_SIZE;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "Open first file failed: %s name: %s start:%s", path, name, ctx->pstart);
        if (fifo_created) {
            osiFifoDelete(&ctx->fifo);
            audio_free(ctx->fifo_data);
            ctx->fifo_data = NULL;
        } else {
            osiFifoReset(&ctx->fifo);
        }
        if (ctx->space_sem) {
            vSemaphoreDelete(ctx->space_sem);
            ctx->space_sem = NULL;
        }
        if (ctx->data_sem) {
            vSemaphoreDelete(ctx->data_sem);
            ctx->data_sem = NULL;
        }
        return ESP_ERR_INVALID_STATE;
    }

    char *temp = audio_calloc(1, PRELOAD_FIFO_SIZE);
    if (!temp) {
        ESP_LOGE(TAG, "Failed to allocate temp buffer");
        fclose(f);
        ctx->current_file = NULL;
        if (fifo_created) {
            osiFifoDelete(&ctx->fifo);
            audio_free(ctx->fifo_data);
            ctx->fifo_data = NULL;
        } else {
            osiFifoReset(&ctx->fifo);
        }
        if (ctx->space_sem) {
            vSemaphoreDelete(ctx->space_sem);
            ctx->space_sem = NULL;
        }
        if (ctx->data_sem) {
            vSemaphoreDelete(ctx->data_sem);
            ctx->data_sem = NULL;
        }
        return ESP_ERR_NO_MEM;
    }
    ctx->current_file = f;

    while (1)
    {
        if(osiFifoSpace(&ctx->fifo) == 0) {
            break;
        }
        int r = fread(temp, 1, PRELOAD_FIFO_SIZE, f);
        if(r == 0) {
            fclose(f);
            ctx->current_file = NULL;
            break;
        }
        int rf = osiFifoPut(&ctx->fifo, temp, r);
        if(rf != r) {
            ESP_LOGW(TAG, "First file read fifo write size not match %d %d", r, rf);
            break;
        }
        if (ctx->data_sem) {
            xSemaphoreGive(ctx->data_sem);
        }
    }
    audio_free(temp);

    ctx->pstart = pend ? pend + 1 : NULL;
    ESP_LOGI(TAG, "First file %s loaded into fifo", name);
    ctx->first_file = false;

    struct stat st;
    if (stat(path, &st) == 0) {
        audio_element_set_total_bytes(self, st.st_size);
    } else {
        audio_element_set_total_bytes(self, 0);
    }

    /* 启动预加载线程 */
    BaseType_t rc = xTaskCreatePinnedToCore(
        preload_task_entry, "seq_preload", PRELOAD_TASK_STACK,
        ctx, PRELOAD_TASK_PRIO, &ctx->preload_task, 1);
    if (rc != pdPASS) {
        ESP_LOGE(TAG, "Failed to create preload task");
        fclose(f);
        ctx->current_file = NULL;
        osiFifoReset(&ctx->fifo);
        if (ctx->space_sem) {
            vSemaphoreDelete(ctx->space_sem);
            ctx->space_sem = NULL;
        }
        if (ctx->data_sem) {
            vSemaphoreDelete(ctx->data_sem);
            ctx->data_sem = NULL;
        }
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

static int _read(audio_element_handle_t self, char *buffer, int len,
                 TickType_t ticks_to_wait, void *context)
{
    seq_ctx_t *ctx = (seq_ctx_t *)audio_element_getdata(self);
    if (!ctx) {
        return AEL_IO_FAIL;
    }

    TickType_t start_tick = xTaskGetTickCount();
    while (1) {
        if (ctx->stop) {
            return AEL_IO_DONE;
        }

        int rlen = osiFifoGet(&ctx->fifo, buffer, len);
        if (rlen > 0) {
            if (ctx->space_sem) {
                xSemaphoreGive(ctx->space_sem);
            }
            return rlen;
        }

        if (ctx->finished && fifo_bytes_locked(&ctx->fifo) == 0) {
            return AEL_IO_DONE;
        }

        if (ticks_to_wait == 0) {
            /* The source task runs at a higher priority than seq_preload.
             * taskYIELD() only yields to tasks at the same priority, so the
             * old code immediately ran again and starved both seq_preload
             * and IDLE1 until the task watchdog fired.  Block until the
             * producer supplies data (or _close/finished wakes us). */
            if (ctx->data_sem) {
                xSemaphoreTake(ctx->data_sem, portMAX_DELAY);
            } else {
                vTaskDelay(1);
            }
            continue;
        }

        if (ticks_to_wait != portMAX_DELAY) {
            TickType_t now = xTaskGetTickCount();
            if ((now - start_tick) >= ticks_to_wait) {
                return 0;
            }
            TickType_t remain = ticks_to_wait - (now - start_tick);
            if (ctx->data_sem) {
                if (xSemaphoreTake(ctx->data_sem, remain) != pdTRUE) {
                    return 0;
                }
            } else {
                vTaskDelay(remain);
            }
        } else {
            if (ctx->data_sem) {
                xSemaphoreTake(ctx->data_sem, portMAX_DELAY);
            } else {
                vTaskDelay(1);
            }
        }
    }
}

static esp_err_t _close(audio_element_handle_t self)
{
    seq_ctx_t *ctx = (seq_ctx_t *)audio_element_getdata(self);

    ctx->stop = true;
    ctx->finished = true;

    if (ctx->space_sem) {
        xSemaphoreGive(ctx->space_sem);
    }
    if (ctx->data_sem) {
        xSemaphoreGive(ctx->data_sem);
    }

    while (ctx->preload_task) {
        /* CONFIG_FREERTOS_HZ can make pdMS_TO_TICKS(5) equal zero.
         * Always block for at least one tick so the lower-priority preload
         * task can observe stop and terminate. */
        vTaskDelay(1);
    }

    if (ctx->current_file) {
        fclose(ctx->current_file);
        ctx->current_file = NULL;
    }

    if (ctx->fifo_data) {
        osiFifoReset(&ctx->fifo);
    }
    return ESP_OK;
}

static esp_err_t _destroy(audio_element_handle_t self)
{
    seq_ctx_t *ctx = (seq_ctx_t *)audio_element_getdata(self);
    _close(self);
    if (ctx->space_sem) {
        vSemaphoreDelete(ctx->space_sem);
        ctx->space_sem = NULL;
    }
    if (ctx->data_sem) {
        vSemaphoreDelete(ctx->data_sem);
        ctx->data_sem = NULL;
    }
    osiFifoDelete(&ctx->fifo);
    audio_free(ctx->fifo_data);
    ctx->fifo_data = NULL;
    audio_free(ctx->uris);
    ctx->uris = NULL;
    audio_free(ctx);
    return ESP_OK;
}

static int _process(audio_element_handle_t self, char *in, int in_len)
{
    int r = audio_element_input(self, in, in_len);
    return r > 0 ? audio_element_output(self, in, r) : r;
}

/* ---------- 初始化 ---------- */
audio_element_handle_t seq_spiffs_stream_init(const seq_spiffs_cfg_t *cfg)
{
    if (!cfg || !cfg->uris || cfg->count <= 0) return NULL;

    audio_element_cfg_t ecfg = DEFAULT_AUDIO_ELEMENT_CONFIG();
    ecfg.open     = _open;
    ecfg.close    = _close;
    ecfg.process  = _process;
    ecfg.destroy  = _destroy;
    ecfg.task_stack = cfg->task_stack ? cfg->task_stack : 4096;
    ecfg.task_prio  = cfg->task_prio  ? cfg->task_prio  : 20;
    ecfg.task_core  = cfg->task_core;
    ecfg.out_rb_size = cfg->out_rb_size ? cfg->out_rb_size : (PRELOAD_FIFO_SIZE);
    ecfg.buffer_len  = cfg->buffer_len  ? cfg->buffer_len  : 4096;
    ecfg.tag = "seqspiffs";
    ecfg.read = _read;

    seq_ctx_t *ctx = audio_calloc(1, sizeof(seq_ctx_t));
    AUDIO_MEM_CHECK(TAG, ctx, return NULL);

    memset(ctx, 0, sizeof(seq_ctx_t));

    size_t uris_size = strlen(cfg->uris) + 1;
    ctx->uris = audio_calloc(1, uris_size);
    if (!ctx->uris) {
        audio_free(ctx);
        return NULL;
    }
    memcpy(ctx->uris, cfg->uris, uris_size);
    ctx->pstart = ctx->uris;
    ctx->count = cfg->count;

    audio_element_handle_t el = audio_element_init(&ecfg);
    if (!el) {
        audio_free(ctx->uris);
        audio_free(ctx);
        return NULL;
    }
    audio_element_setdata(el, ctx);
    return el;
}
