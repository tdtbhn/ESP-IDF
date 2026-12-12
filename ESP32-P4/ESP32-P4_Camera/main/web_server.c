/*
 * MJPEG-over-HTTP server.
 *
 * /stream sends an endless multipart/x-mixed-replace body: a boundary, a small
 * per-part header, then the JPEG bytes, repeating. Browsers render that inside
 * a plain <img> tag, so the viewer page needs no JavaScript.
 */

#include "web_server.h"

#include <string.h>
#include <stdio.h>
#include <inttypes.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_http_server.h"

#include "camera.h"

#define PART_BOUNDARY   "espcamframe"

static const char *STREAM_CONTENT_TYPE = "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char *STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";
static const char *STREAM_PART_HDR = "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

static const char *TAG = "web";

static const char INDEX_HTML[] =
    "<!doctype html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>ESP32-P4 Camera</title>"
    "<style>"
    "body{margin:0;background:#111;color:#eee;font:14px system-ui,sans-serif;"
    "display:flex;flex-direction:column;align-items:center;gap:12px;padding:16px}"
    "img{max-width:100%;height:auto;border-radius:8px;background:#000}"
    "a{color:#6cf}"
    "</style></head><body>"
    "<h3>ESP32-P4 &middot; OV5647</h3>"
    "<img src=\"/stream\" alt=\"live stream\">"
    "<p><a href=\"/jpg\">single snapshot</a></p>"
    "</body></html>";

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t jpg_handler(httpd_req_t *req)
{
    uint8_t *jpeg = NULL;
    size_t len = 0;

    esp_err_t ret = camera_get_frame(&jpeg, &len);
    if (ret != ESP_OK) {
        httpd_resp_send_500(req);
        return ret;
    }

    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
    ret = httpd_resp_send(req, (const char *)jpeg, len);
    camera_release_frame();
    return ret;
}

static esp_err_t stream_handler(httpd_req_t *req)
{
    esp_err_t ret = httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
    if (ret != ESP_OK) {
        return ret;
    }
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    ESP_LOGI(TAG, "stream client connected");

    int64_t t_start = esp_timer_get_time();
    uint32_t frames = 0;
    uint64_t bytes = 0;

    while (true) {
        uint8_t *jpeg = NULL;
        size_t len = 0;
        if (camera_get_frame(&jpeg, &len) != ESP_OK) {
            ret = ESP_FAIL;
            break;
        }

        char part_hdr[64];
        int hdr_len = snprintf(part_hdr, sizeof(part_hdr), STREAM_PART_HDR, (unsigned)len);

        ret = httpd_resp_send_chunk(req, STREAM_BOUNDARY, strlen(STREAM_BOUNDARY));
        if (ret == ESP_OK) {
            ret = httpd_resp_send_chunk(req, part_hdr, hdr_len);
        }
        if (ret == ESP_OK) {
            ret = httpd_resp_send_chunk(req, (const char *)jpeg, len);
        }

        camera_release_frame();

        if (ret != ESP_OK) {
            break;      /* client closed the tab */
        }

        frames++;
        bytes += len;

        int64_t elapsed = esp_timer_get_time() - t_start;
        if (elapsed >= 5000000) {
            uint32_t fps_x10 = (uint32_t)((uint64_t)frames * 10000000 / elapsed);
            ESP_LOGI(TAG, "%" PRIu32 ".%" PRIu32 " fps, %" PRIu32 " KB/s avg",
                     fps_x10 / 10, fps_x10 % 10,
                     (uint32_t)(bytes * 1000000 / elapsed / 1024));
            t_start = esp_timer_get_time();
            frames = 0;
            bytes = 0;
        }
    }

    httpd_resp_send_chunk(req, NULL, 0);
    ESP_LOGI(TAG, "stream client gone");
    return ESP_OK;
}

esp_err_t web_server_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    /* Each stream ties up a worker for as long as the tab is open, so give the
     * server room for a couple of viewers plus the snapshot route. */
    config.stack_size = 8192;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.send_wait_timeout = 10;
    config.recv_wait_timeout = 10;

    httpd_handle_t server = NULL;
    esp_err_t ret = httpd_start(&server, &config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(ret));
        return ret;
    }

    static const httpd_uri_t routes[] = {
        { .uri = "/",       .method = HTTP_GET, .handler = index_handler  },
        { .uri = "/stream", .method = HTTP_GET, .handler = stream_handler },
        { .uri = "/jpg",    .method = HTTP_GET, .handler = jpg_handler    },
    };
    for (int i = 0; i < (int)(sizeof(routes) / sizeof(routes[0])); i++) {
        ret = httpd_register_uri_handler(server, &routes[i]);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "cannot register %s: %s", routes[i].uri, esp_err_to_name(ret));
            return ret;
        }
    }

    return ESP_OK;
}
