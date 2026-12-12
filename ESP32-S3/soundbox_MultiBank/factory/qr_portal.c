#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_log.h"
#include "qrcode.h"

#include "qr_portal.h"
#include "app_device.h"
#include "fs_guard.h"

#define QR_PORTAL_TASK_STACK 4096
#define QR_PORTAL_TASK_PRIO  3
// Doi truoc khi sinh QR, nhuong uu tien cho AP/HTTP server khoi dong va trang
// portal (khong QR) da co the mo cho nguoi dung truoc.
#define QR_PORTAL_TASK_DELAY_MS 3000

static const char *TAG = "QR_PORTAL";

#define QR_TEMPLATE_PATH   "/spiffs/config/VNPT.html"
#define QR_OUTPUT_PATH     "/spiffs/config/vnpt_portal.html"
#define QR_OUTPUT_TMP_PATH "/spiffs/config/vnpt_portal.tmp"
#define QR_SVG_PLACEHOLDER "__DEVICE_QR_SVG__"

typedef struct {
    FILE *f;
    bool ok;
} qr_stream_ctx_t;

// Chay dong bo ben trong esp_qrcode_generate(); qrcode chi hop le trong callback nay.
// Ghi truc tiep tung module ra file thay vi dung mot buffer RAM lon, vi ham nay
// chay dung luc AP/httpd dang khoi dong va heap dang bi chiem dung nhieu.
static void qr_write_svg_cb(esp_qrcode_handle_t qrcode, void *user_data)
{
    qr_stream_ctx_t *ctx = (qr_stream_ctx_t *)user_data;
    int size = esp_qrcode_get_size(qrcode);

    if (fprintf(ctx->f,
            "<svg class=\"qr-svg\" viewBox=\"0 0 %d %d\" xmlns=\"http://www.w3.org/2000/svg\" shape-rendering=\"crispEdges\">"
            "<rect width=\"%d\" height=\"%d\" fill=\"#fff\"/>",
            size, size, size, size) < 0) {
        ctx->ok = false;
        return;
    }

    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            if (esp_qrcode_get_module(qrcode, x, y)) {
                if (fprintf(ctx->f, "<rect x=\"%d\" y=\"%d\" width=\"1\" height=\"1\"/>", x, y) < 0) {
                    ctx->ok = false;
                    return;
                }
            }
        }
    }
    if (fprintf(ctx->f, "</svg>") < 0) {
        ctx->ok = false;
    }
}

static char *read_file_all(const char *path, size_t *out_len)
{
    fs_guard_take();
    FILE *f = fs_fopen(path, "rb");
    if (!f) {
        fs_guard_give();
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) {
        fs_fclose(f);
        fs_guard_give();
        return NULL;
    }
    fseek(f, 0, SEEK_SET);

    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fs_fclose(f);
        fs_guard_give();
        return NULL;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fs_fclose(f);
    fs_guard_give();
    buf[rd] = '\0';
    if (out_len) {
        *out_len = rd;
    }
    return buf;
}

static esp_err_t write_file_all(const char *path, const char *data, size_t len)
{
    fs_guard_take();
    FILE *f = fs_fopen(path, "wb");
    if (!f) {
        fs_guard_give();
        ESP_LOGE(TAG, "khong mo duoc %s de ghi", path);
        return ESP_FAIL;
    }
    size_t written = fwrite(data, 1, len, f);
    fs_fclose(f);
    fs_guard_give();
    if (written != len) {
        ESP_LOGE(TAG, "ghi %s thieu du lieu (%u/%u)", path, (unsigned)written, (unsigned)len);
        return ESP_FAIL;
    }
    return ESP_OK;
}

// Ghi template + QR SVG truc tiep ra file tam theo kieu streaming (khong dung
// buffer RAM lon cho ca trang). Tra ve true neu thanh cong.
static bool stream_svg_page(const char *tpl, size_t tpl_len, const char *device_id,
                             const char *device_name)
{
    char *ph = strstr(tpl, QR_SVG_PLACEHOLDER);
    if (!ph) {
        ESP_LOGW(TAG, "khong tim thay placeholder %s trong template", QR_SVG_PLACEHOLDER);
        return false;
    }
    size_t prefix_len = (size_t)(ph - tpl);
    size_t suffix_off = prefix_len + strlen(QR_SVG_PLACEHOLDER);

    // Giu guard suot ca lan ghi
    fs_guard_take();
    FILE *f = fs_fopen(QR_OUTPUT_TMP_PATH, "wb");
    if (!f) {
        fs_guard_give();
        ESP_LOGW(TAG, "khong mo duoc %s de ghi", QR_OUTPUT_TMP_PATH);
        return false;
    }

    bool ok = fwrite(tpl, 1, prefix_len, f) == prefix_len;

    if (ok) {
        char payload[192];
        snprintf(payload, sizeof(payload),
            "{\"qrType\":\"SOUND_BOX_PHYSICAL\",\"deviceId\":\"%s\",\"deviceName\":\"%s\",\"publicKey\":\"xxx\"}",
            device_id, device_name);

        qr_stream_ctx_t sctx = { .f = f, .ok = true };
        esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
        cfg.display_func_with_cb = qr_write_svg_cb;
        cfg.user_data = &sctx;

        esp_err_t err = esp_qrcode_generate(&cfg, payload);
        ok = (err == ESP_OK) && sctx.ok;
        if (!ok) {
            ESP_LOGW(TAG, "esp_qrcode_generate/svg that bai: %s", esp_err_to_name(err));
        }
    }

    if (ok) {
        size_t suffix_len = tpl_len - suffix_off;
        ok = fwrite(tpl + suffix_off, 1, suffix_len, f) == suffix_len;
    }

    fs_fclose(f);
    if (!ok) {
        remove(QR_OUTPUT_TMP_PATH);
    }
    fs_guard_give();
    return ok;
}

// Chay trong task nen rieng (spawn tu qr_portal_render), khong duoc chan viec
// AP/HTTP server khoi dong. Doc lai template rieng (khong dung chung buffer voi
// buoc seed) de khong phai giu buffer song qua ranh gioi task.
static void qr_portal_task(void *arg)
{
    (void)arg;

    vTaskDelay(pdMS_TO_TICKS(QR_PORTAL_TASK_DELAY_MS));

    const char *sn = app_device_sn();
    if (!sn || !sn[0]) {
        ESP_LOGW(TAG, "device SN chua san sang, portal hien thi khong co QR");
        vTaskDelete(NULL);
        return;
    }

    // Keep MultiBank's existing QR identity format when porting from LPB.
    size_t sn_len = strlen(sn);
    const char *suffix = sn_len > 6 ? sn + (sn_len - 6) : sn;
    char device_id[32];
    snprintf(device_id, sizeof(device_id), "LPBLOA%s", suffix);
    char device_name[64];
    snprintf(device_name, sizeof(device_name), "LPBLOA_LPW1_%s", device_id);

    size_t tpl_len = 0;
    char *tpl = read_file_all(QR_TEMPLATE_PATH, &tpl_len);
    if (!tpl) {
        ESP_LOGE(TAG, "khong doc duoc template %s", QR_TEMPLATE_PATH);
        vTaskDelete(NULL);
        return;
    }

    // Ghi ban co QR ra file tam (streaming); chi thay the file da seed truoc do
    // khi thanh cong toan bo, tranh de lai file dang do.
    bool ok = stream_svg_page(tpl, tpl_len, device_id, device_name);
    free(tpl);
    if (!ok) {
        ESP_LOGW(TAG, "khong sinh duoc QR, portal hien thi khong co QR");
        vTaskDelete(NULL);
        return;
    }

    // SPIFFS_rename() bao SPIFFS_ERR_CONFLICTING_NAME neu dich da ton tai (khac
    // POSIX rename() thong thuong) - file dich chac chan da co tu buoc seed
    // nen phai xoa truoc.
    fs_guard_take();
    remove(QR_OUTPUT_PATH);
    int rename_err = rename(QR_OUTPUT_TMP_PATH, QR_OUTPUT_PATH);
    if (rename_err != 0) {
        remove(QR_OUTPUT_TMP_PATH);
    }
    fs_guard_give();
    if (rename_err != 0) {
        ESP_LOGW(TAG, "khong the thay the %s bang ban co QR", QR_OUTPUT_PATH);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Da render QR portal: deviceId=%s", device_id);
    vTaskDelete(NULL);
}

esp_err_t qr_portal_render(void)
{
    size_t tpl_len = 0;
    char *tpl = read_file_all(QR_TEMPLATE_PATH, &tpl_len);
    if (!tpl) {
        ESP_LOGE(TAG, "khong doc duoc template %s", QR_TEMPLATE_PATH);
        return ESP_ERR_NOT_FOUND;
    }

    // Ghi ngay ban sao nguyen ban cua template ra file duoc portal phuc vu, de
    // AP/HTTP server co the mo cho nguoi dung ngay (khong cho QR). Viec sinh QR
    // (co the mat chut thoi gian) chay o buoc sau, trong task nen rieng.
    esp_err_t seed_err = write_file_all(QR_OUTPUT_PATH, tpl, tpl_len);
    free(tpl);
    if (seed_err != ESP_OK) {
        return seed_err;
    }

    if (xTaskCreate(qr_portal_task, "qr_portal", QR_PORTAL_TASK_STACK, NULL,
                     QR_PORTAL_TASK_PRIO, NULL) != pdPASS) {
        ESP_LOGW(TAG, "khong tao duoc task sinh QR, portal hien thi khong co QR");
    }

    return ESP_OK;
}
