/**
 * @file    ble_scan.c
 * @brief   Quét thiết bị BLE xung quanh + kết nối tới thiết bị được chọn (NimBLE Central).
 *
 * Luồng hoạt động:
 *   ble_scan_start()   -> ble_gap_disc() (active scan) -> gom kết quả vào s_devices[]
 *                         (gộp gói ADV + SCAN_RSP theo địa chỉ để lấy được tên)
 *   ble_scan_connect() -> ble_gap_connect() -> khi kết nối xong: đổi MTU,
 *                         khám phá và in ra danh sách GATT service.
 *
 * Các callback GAP/GATT chạy trong task NimBLE host; các hàm public chạy
 * trong task ứng dụng và chờ kết quả qua semaphore.
 */
#include "ble_scan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "host/ble_hs.h"

static const char *TAG = "BLE_SCAN";

/* ------------------------------------------------------------------ */
/* Trạng thái nội bộ                                                   */
/* ------------------------------------------------------------------ */
static ble_scan_device_t s_devices[BLE_SCAN_MAX_DEVICES];
static int s_dev_count;
static SemaphoreHandle_t s_lock;      /* Bảo vệ s_devices / s_dev_count  */
static SemaphoreHandle_t s_scan_done; /* Báo quét xong                   */
static SemaphoreHandle_t s_conn_done; /* Báo kết quả kết nối             */

static volatile uint16_t s_peer_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile int s_conn_status;
static ble_scan_device_t s_peer; /* Thiết bị đang kết nối */

/* Flood state */
static volatile bool s_flood_running;
static volatile bool s_flood_stop_req;
static SemaphoreHandle_t s_flood_done; /* Báo 1 vòng flood kết nối xong */

static int scan_gap_cb(struct ble_gap_event *event, void *arg);
static int central_gap_cb(struct ble_gap_event *event, void *arg);
static int flood_gap_cb(struct ble_gap_event *event, void *arg);

/* ------------------------------------------------------------------ */
/* Tiện ích                                                            */
/* ------------------------------------------------------------------ */
static bool ensure_init(void)
{
    if (s_lock == NULL)
    {
        s_lock = xSemaphoreCreateMutex();
        s_scan_done = xSemaphoreCreateBinary();
        s_conn_done = xSemaphoreCreateBinary();
        s_flood_done = xSemaphoreCreateBinary();
    }
    return s_lock && s_scan_done && s_conn_done && s_flood_done;
}

static int get_own_addr_type(uint8_t *own)
{
    if (!ble_hs_synced())
    {
        return BLE_HS_ENOTSYNCED;
    }
    return ble_hs_id_infer_auto(0, own);
}

static int cmp_rssi_desc(const void *a, const void *b)
{
    return ((const ble_scan_device_t *)b)->rssi - ((const ble_scan_device_t *)a)->rssi;
}

/* Bảng Company ID phổ biến (Bluetooth SIG) */
typedef struct { uint16_t id; const char *name; } mfg_entry_t;
static const mfg_entry_t s_mfg_table[] = {
    {0x0006, "Microsoft"},
    {0x000D, "Texas Instruments"},
    {0x000F, "Broadcom"},
    {0x001D, "Qualcomm"},
    {0x004C, "Apple"},
    {0x0059, "Nordic Semi"},
    {0x0075, "Samsung"},
    {0x00E0, "Google"},
    {0x00D2, "Dialog Semi"},
    {0x0131, "Huawei"},
    {0x038F, "Xiaomi"},
    {0x0157, "Espressif"},
    {0x02E5, "Realtek"},
    {0x0171, "Amazon"},
    {0x0310, "Bose"},
    {0x0087, "Garmin"},
    {0x012D, "Sony"},
    {0x0269, "JBL/Harman"},
};
#define MFG_TABLE_SIZE (sizeof(s_mfg_table) / sizeof(s_mfg_table[0]))

const char *ble_scan_mfg_name(uint16_t company_id)
{
    for (size_t i = 0; i < MFG_TABLE_SIZE; i++) {
        if (s_mfg_table[i].id == company_id) return s_mfg_table[i].name;
    }
    return NULL;
}

/* Thêm/cập nhật 1 bản ghi quảng bá vào danh sách (gọi từ host task) */
static void add_adv_report(const ble_addr_t *addr, int8_t rssi, bool is_scan_rsp,
                           bool connectable, const uint8_t *data, uint8_t len)
{
    struct ble_hs_adv_fields fields;
    bool parsed = (ble_hs_adv_parse_fields(&fields, data, len) == 0);
    bool has_name = parsed && fields.name != NULL && fields.name_len > 0;

    xSemaphoreTake(s_lock, portMAX_DELAY);

    /* Tìm thiết bị đã có trong danh sách (so theo địa chỉ) */
    ble_scan_device_t *dev = NULL;
    for (int i = 0; i < s_dev_count; i++)
    {
        if (s_devices[i].addr_type == addr->type &&
            memcmp(s_devices[i].addr, addr->val, 6) == 0)
        {
            dev = &s_devices[i];
            break;
        }
    }

    if (dev == NULL)
    {
        if (s_dev_count >= BLE_SCAN_MAX_DEVICES)
        {
            xSemaphoreGive(s_lock);
            return;
        }
        dev = &s_devices[s_dev_count++];
        memset(dev, 0, sizeof(*dev));
        memcpy(dev->addr, addr->val, 6);
        dev->addr_type = addr->type;
        dev->mfg_company = 0xFFFF;
    }

    dev->rssi = rssi;
    if (!is_scan_rsp)
    {
        dev->connectable = connectable;
    }
    if (has_name)
    {
        size_t n = fields.name_len < (BLE_SCAN_NAME_MAX - 1) ? fields.name_len
                                                             : (BLE_SCAN_NAME_MAX - 1);
        memcpy(dev->name, fields.name, n);
        dev->name[n] = '\0';
    }

    if (parsed)
    {
        if (fields.mfg_data != NULL && fields.mfg_data_len >= 2 && dev->mfg_company == 0xFFFF)
        {
            dev->mfg_company = fields.mfg_data[0] | ((uint16_t)fields.mfg_data[1] << 8);
        }
        if (fields.num_uuids16 > 0 && dev->svc_uuid16 == 0)
        {
            dev->svc_uuid16 = fields.uuids16[0].value;
        }
    }

    xSemaphoreGive(s_lock);
}

/* ------------------------------------------------------------------ */
/* Callback quét                                                       */
/* ------------------------------------------------------------------ */
static int scan_gap_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
    case BLE_GAP_EVENT_DISC:
    {
        uint8_t t = event->disc.event_type;
        add_adv_report(&event->disc.addr, event->disc.rssi,
                       t == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP,
                       t == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND || t == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND,
                       event->disc.data, event->disc.length_data);
        return 0;
    }

#if MYNEWT_VAL(BLE_EXT_ADV)
    case BLE_GAP_EVENT_EXT_DISC:
    {
        const struct ble_gap_ext_disc_desc *d = &event->ext_disc;
        bool legacy = d->props & BLE_HCI_ADV_LEGACY_MASK;
        bool scan_rsp = d->props & BLE_HCI_ADV_SCAN_RSP_MASK;
        bool conn = d->props & BLE_HCI_ADV_CONN_MASK;
        add_adv_report(&d->addr, d->rssi, legacy && scan_rsp, conn,
                       d->data, d->length_data);
        return 0;
    }
#endif

    case BLE_GAP_EVENT_DISC_COMPLETE:
        ESP_LOGI(TAG, "Quét xong (reason=%d)", event->disc_complete.reason);
        xSemaphoreGive(s_scan_done);
        return 0;

    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Khám phá GATT service của thiết bị đã kết nối                       */
/* ------------------------------------------------------------------ */
static int svc_disc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *service, void *arg)
{
    if (error->status == 0)
    {
        char uuid_str[BLE_UUID_STR_LEN];
        ble_uuid_to_str(&service->uuid.u, uuid_str);
        printf("    - Service %s  (handle 0x%04X - 0x%04X)\n",
               uuid_str, service->start_handle, service->end_handle);
    }
    else if (error->status == BLE_HS_EDONE)
    {
        printf("  => Khám phá service xong.\n");
    }
    else
    {
        ESP_LOGW(TAG, "Khám phá service lỗi: %d", error->status);
    }
    return 0;
}

static int mtu_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                  uint16_t mtu, void *arg)
{
    if (error->status == 0)
    {
        ESP_LOGI(TAG, "MTU với thiết bị = %u", mtu);
    }
    /* Đổi MTU xong (dù thành công hay không) mới khám phá service */
    printf("  Các GATT service của thiết bị:\n");
    ble_gattc_disc_all_svcs(conn_handle, svc_disc_cb, NULL);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Callback GAP cho kết nối vai trò Central                            */
/* ------------------------------------------------------------------ */
static int central_gap_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
    case BLE_GAP_EVENT_CONNECT:
        s_conn_status = event->connect.status;
        if (event->connect.status == 0)
        {
            s_peer_conn = event->connect.conn_handle;
            ESP_LOGI(TAG, "Đã kết nối tới thiết bị (handle=%d)", s_peer_conn);
            if (ble_gattc_exchange_mtu(s_peer_conn, mtu_cb, NULL) != 0)
            {
                ble_gattc_disc_all_svcs(s_peer_conn, svc_disc_cb, NULL);
            }
        }
        else
        {
            ESP_LOGW(TAG, "Kết nối thất bại, status=%d", event->connect.status);
            s_peer_conn = BLE_HS_CONN_HANDLE_NONE;
        }
        xSemaphoreGive(s_conn_done);
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "Thiết bị \"%s\" đã ngắt kết nối (reason=0x%x)",
                 s_peer.name[0] ? s_peer.name : "?", event->disconnect.reason);
        s_peer_conn = BLE_HS_CONN_HANDLE_NONE;
        return 0;

    case BLE_GAP_EVENT_MTU:
        return 0;

    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* API public                                                          */
/* ------------------------------------------------------------------ */
esp_err_t ble_scan_start(uint32_t duration_ms)
{
    if (!ensure_init())
    {
        return ESP_ERR_NO_MEM;
    }

    uint8_t own_addr_type;
    if (get_own_addr_type(&own_addr_type) != 0)
    {
        ESP_LOGE(TAG, "BLE chưa sẵn sàng");
        return ESP_ERR_INVALID_STATE;
    }

    /* Xoá danh sách cũ */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_dev_count = 0;
    xSemaphoreGive(s_lock);
    xSemaphoreTake(s_scan_done, 0);

    struct ble_gap_disc_params params = {0};
    params.passive = 0;           /* Active scan: gửi SCAN_REQ để lấy tên trong scan response */
    params.filter_duplicates = 0; /* Tự lọc trùng trong add_adv_report() */
    params.itvl = 0x50;           /* 50 ms  */
    params.window = 0x30;         /* 30 ms  (chừa thời gian cho quảng bá/kết nối của ble_conn) */

    if (ble_gap_disc_active())
    {
        ble_gap_disc_cancel();
    }
    int rc = ble_gap_disc(own_addr_type, (int32_t)duration_ms, &params, scan_gap_cb, NULL);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "ble_gap_disc lỗi: %d", rc);
        return ESP_FAIL;
    }

    if (xSemaphoreTake(s_scan_done, pdMS_TO_TICKS(duration_ms + 2000)) != pdTRUE)
    {
        ble_gap_disc_cancel();
        ESP_LOGW(TAG, "Hết thời gian chờ quét");
    }

    /* Sắp xếp theo RSSI: thiết bị gần nhất lên đầu */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    qsort(s_devices, s_dev_count, sizeof(s_devices[0]), cmp_rssi_desc);
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

int ble_scan_get_count(void)
{
    return s_dev_count;
}

bool ble_scan_get_device(int index, ble_scan_device_t *out)
{
    if (out == NULL || s_lock == NULL)
    {
        return false;
    }
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (index >= 0 && index < s_dev_count)
    {
        *out = s_devices[index];
        ok = true;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

esp_err_t ble_scan_connect(int index, uint32_t timeout_ms)
{
    if (!ensure_init())
    {
        return ESP_ERR_NO_MEM;
    }
    ble_scan_device_t dev;
    if (!ble_scan_get_device(index, &dev))
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_peer_conn != BLE_HS_CONN_HANDLE_NONE)
    {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t own_addr_type;
    if (get_own_addr_type(&own_addr_type) != 0)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* NimBLE không cho kết nối khi đang quét */
    if (ble_gap_disc_active())
    {
        ble_gap_disc_cancel();
    }

    ble_addr_t peer = {.type = dev.addr_type};
    memcpy(peer.val, dev.addr, 6);
    s_peer = dev;
    s_conn_status = -1;
    xSemaphoreTake(s_conn_done, 0);

    int rc = ble_gap_connect(own_addr_type, &peer, (int32_t)timeout_ms, NULL,
                             central_gap_cb, NULL);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "ble_gap_connect lỗi: %d", rc);
        return ESP_FAIL;
    }

    /* Chờ sự kiện CONNECT (NimBLE tự huỷ sau timeout_ms và báo status lỗi) */
    if (xSemaphoreTake(s_conn_done, pdMS_TO_TICKS(timeout_ms + 2000)) != pdTRUE)
    {
        ble_gap_conn_cancel();
        return ESP_ERR_TIMEOUT;
    }
    if (s_conn_status == BLE_HS_ETIMEOUT)
    {
        return ESP_ERR_TIMEOUT;
    }
    return (s_conn_status == 0) ? ESP_OK : ESP_FAIL;
}

esp_err_t ble_scan_disconnect(void)
{
    uint16_t conn = s_peer_conn;
    if (conn == BLE_HS_CONN_HANDLE_NONE)
    {
        return ESP_ERR_INVALID_STATE;
    }
    return ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM) == 0 ? ESP_OK : ESP_FAIL;
}

bool ble_scan_is_connected(void)
{
    return s_peer_conn != BLE_HS_CONN_HANDLE_NONE;
}

bool ble_scan_get_connected_device(ble_scan_device_t *out)
{
    if (out == NULL || !ble_scan_is_connected())
    {
        return false;
    }
    *out = s_peer;
    return true;
}

/* ------------------------------------------------------------------ */
/* Thêm thiết bị thủ công                                              */
/* ------------------------------------------------------------------ */
int ble_scan_add_manual(const uint8_t addr[6], uint8_t addr_type, const char *name)
{
    if (!ensure_init())
        return -1;

    xSemaphoreTake(s_lock, portMAX_DELAY);

    /* Kiểm tra trùng địa chỉ */
    for (int i = 0; i < s_dev_count; i++)
    {
        if (s_devices[i].addr_type == addr_type &&
            memcmp(s_devices[i].addr, addr, 6) == 0)
        {
            xSemaphoreGive(s_lock);
            return i;
        }
    }

    if (s_dev_count >= BLE_SCAN_MAX_DEVICES)
    {
        xSemaphoreGive(s_lock);
        return -1;
    }

    ble_scan_device_t *dev = &s_devices[s_dev_count];
    memset(dev, 0, sizeof(*dev));
    memcpy(dev->addr, addr, 6);
    dev->addr_type = addr_type;
    dev->connectable = true;
    dev->rssi = 0;
    dev->mfg_company = 0xFFFF;
    if (name && name[0])
    {
        strncpy(dev->name, name, BLE_SCAN_NAME_MAX - 1);
        dev->name[BLE_SCAN_NAME_MAX - 1] = '\0';
    }
    else
    {
        snprintf(dev->name, BLE_SCAN_NAME_MAX, "(thủ công)");
    }

    int idx = s_dev_count++;
    xSemaphoreGive(s_lock);
    return idx;
}

/* ------------------------------------------------------------------ */
/* Flood connect: kết nối liên tục                                     */
/* ------------------------------------------------------------------ */

/* Callback GAP riêng cho flood: không khám phá service, chỉ báo semaphore */
static int flood_gap_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
    case BLE_GAP_EVENT_CONNECT:
        s_conn_status = event->connect.status;
        if (event->connect.status == 0)
        {
            s_peer_conn = event->connect.conn_handle;
        }
        else
        {
            s_peer_conn = BLE_HS_CONN_HANDLE_NONE;
        }
        xSemaphoreGive(s_flood_done);
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        s_peer_conn = BLE_HS_CONN_HANDLE_NONE;
        xSemaphoreGive(s_flood_done);
        return 0;

    default:
        return 0;
    }
}

void ble_scan_flood_connect(int index, uint32_t max_attempts, uint32_t delay_ms,
                            uint32_t *stats_ok, uint32_t *stats_fail)
{
    if (!ensure_init())
    {
        return;
    }
    ble_scan_device_t dev;
    if (!ble_scan_get_device(index, &dev))
    {
        printf("Index thiết bị không hợp lệ.\n");
        return;
    }

    uint8_t own_addr_type;
    if (get_own_addr_type(&own_addr_type) != 0)
    {
        printf("BLE chưa sẵn sàng.\n");
        return;
    }

    ble_addr_t peer = {.type = dev.addr_type};
    memcpy(peer.val, dev.addr, 6);

    s_flood_running = true;
    s_flood_stop_req = false;

    uint32_t ok = 0, fail = 0;
    uint32_t attempt = 0;

    printf(">>> BẮT ĐẦU flood kết nối tới %s [%02X:%02X:%02X:%02X:%02X:%02X]\n",
           dev.name[0] ? dev.name : "(không tên)",
           dev.addr[5], dev.addr[4], dev.addr[3], dev.addr[2], dev.addr[1], dev.addr[0]);
    printf(">>> Nhấn phím bất kỳ để DỪNG.\n\n");

    while (!s_flood_stop_req)
    {
        if (max_attempts > 0 && attempt >= max_attempts)
        {
            break;
        }
        attempt++;

        /* Dọn semaphore cũ */
        xSemaphoreTake(s_flood_done, 0);

        /* Hủy quét nếu đang chạy */
        if (ble_gap_disc_active())
        {
            ble_gap_disc_cancel();
        }

        /* Nếu đang có kết nối cũ (flood trước đó) thì ngắt trước */
        if (s_peer_conn != BLE_HS_CONN_HANDLE_NONE)
        {
            ble_gap_terminate(s_peer_conn, BLE_ERR_REM_USER_CONN_TERM);
            xSemaphoreTake(s_flood_done, pdMS_TO_TICKS(2000));
            xSemaphoreTake(s_flood_done, 0); /* dọn thừa */
        }

        /* Gửi yêu cầu kết nối */
        s_conn_status = -1;
        int rc = ble_gap_connect(own_addr_type, &peer, 3000 /* timeout 3s */, NULL,
                                 flood_gap_cb, NULL);
        if (rc != 0)
        {
            /* Có thể bị BLE_HS_EALREADY nếu đang connect -> hủy rồi thử lại */
            if (rc == BLE_HS_EALREADY)
            {
                ble_gap_conn_cancel();
                vTaskDelay(pdMS_TO_TICKS(50));
            }
            fail++;
            printf("[#%lu] Lỗi gửi connect: %d\r\n", (unsigned long)attempt, rc);
        }
        else
        {
            /* Chờ kết quả kết nối */
            if (xSemaphoreTake(s_flood_done, pdMS_TO_TICKS(5000)) == pdTRUE)
            {
                if (s_conn_status == 0)
                {
                    ok++;
                    printf("[#%lu] KẾT NỐI OK (handle=%d) -> ngắt ngay\r\n",
                           (unsigned long)attempt, s_peer_conn);
                    /* Ngắt ngay lập tức để flood tiếp */
                    ble_gap_terminate(s_peer_conn, BLE_ERR_REM_USER_CONN_TERM);
                    /* Chờ ngắt xong */
                    xSemaphoreTake(s_flood_done, pdMS_TO_TICKS(2000));
                }
                else
                {
                    fail++;
                    printf("[#%lu] Kết nối thất bại (status=%d)\r\n",
                           (unsigned long)attempt, s_conn_status);
                }
            }
            else
            {
                fail++;
                printf("[#%lu] Timeout chờ kết nối\r\n", (unsigned long)attempt);
                ble_gap_conn_cancel();
            }
        }

        /* Delay giữa các lần */
        if (delay_ms > 0 && !s_flood_stop_req)
        {
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
        }
        else
        {
            /* Nhường CPU tối thiểu */
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    /* Dọn dẹp: ngắt kết nối nếu còn */
    if (s_peer_conn != BLE_HS_CONN_HANDLE_NONE)
    {
        ble_gap_terminate(s_peer_conn, BLE_ERR_REM_USER_CONN_TERM);
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    s_flood_running = false;
    printf("\n>>> DỪNG flood. Tổng: %lu lần thử, %lu OK, %lu thất bại.\n",
           (unsigned long)attempt, (unsigned long)ok, (unsigned long)fail);

    if (stats_ok)   *stats_ok = ok;
    if (stats_fail)  *stats_fail = fail;
}

void ble_scan_flood_stop(void)
{
    s_flood_stop_req = true;
}

bool ble_scan_flood_is_running(void)
{
    return s_flood_running;
}
