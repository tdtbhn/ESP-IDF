/**
 * @file    ble_conn.c
 * @brief   Triển khai thư viện kết nối BLE (NimBLE).
 *
 * GATT server gồm:
 *   - HID Service (0x1812, bàn phím)  -> Windows có driver sẵn nên GIỮ kết nối
 *   - Battery Service (0x180F)        -> bắt buộc theo chuẩn HID over GATT
 *   - Device Information (0x180A)     -> PnP ID, bắt buộc theo chuẩn HOGP
 *   - Nordic UART Service (NUS)       -> truyền dữ liệu tuỳ ý với ứng dụng trên laptop
 */
#include "ble_conn.h"

#include <string.h>

#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "BLE_CONN";

/* Có sẵn trong NimBLE nhưng không được khai báo trong header public */
void ble_store_config_init(void);

#define BLE_CONN_ADV_NAME_MAX 29
#define BLE_CONN_RX_BUF_SIZE 512
#define BLE_CONN_SEND_RETRY 20

#define BLE_APPEARANCE_HID_KEYBOARD 0x03C1

/* UUID 16-bit chuẩn */
#define UUID_SVC_HID 0x1812
#define UUID_SVC_BATTERY 0x180F
#define UUID_SVC_DEVICE_INFO 0x180A
#define UUID_CHR_HID_INFO 0x2A4A
#define UUID_CHR_REPORT_MAP 0x2A4B
#define UUID_CHR_HID_CTRL_POINT 0x2A4C
#define UUID_CHR_REPORT 0x2A4D
#define UUID_CHR_PROTOCOL_MODE 0x2A4E
#define UUID_CHR_BATTERY_LEVEL 0x2A19
#define UUID_CHR_PNP_ID 0x2A50
#define UUID_CHR_MANUFACTURER 0x2A29
#define UUID_DSC_REPORT_REF 0x2908

/* ------------------------------------------------------------------ */
/* UUID Nordic UART Service (little-endian)                            */
/* ------------------------------------------------------------------ */
static const ble_uuid128_t s_nus_svc_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
static const ble_uuid128_t s_nus_rx_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
static const ble_uuid128_t s_nus_tx_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

/* ------------------------------------------------------------------ */
/* Dữ liệu HID                                                         */
/* ------------------------------------------------------------------ */
#define HID_REPORT_ID_KEYBOARD 1

/* Report map bàn phím chuẩn: 1 byte modifier, 1 byte dự phòng, 6 phím, 5 LED */
static const uint8_t s_hid_report_map[] = {
    0x05, 0x01,                   /* Usage Page (Generic Desktop)   */
    0x09, 0x06,                   /* Usage (Keyboard)               */
    0xA1, 0x01,                   /* Collection (Application)       */
    0x85, HID_REPORT_ID_KEYBOARD, /*   Report ID                    */
    0x05, 0x07,                   /*   Usage Page (Key Codes)       */
    0x19, 0xE0, 0x29, 0xE7,       /*   Usage Min/Max (modifiers)    */
    0x15, 0x00, 0x25, 0x01,       /*   Logical Min 0 / Max 1        */
    0x75, 0x01, 0x95, 0x08,       /*   8 x 1 bit                    */
    0x81, 0x02,                   /*   Input (Data, Var, Abs)       */
    0x95, 0x01, 0x75, 0x08,       /*   1 x 8 bit                    */
    0x81, 0x01,                   /*   Input (Const) - reserved     */
    0x95, 0x05, 0x75, 0x01,       /*   5 x 1 bit                    */
    0x05, 0x08,                   /*   Usage Page (LEDs)            */
    0x19, 0x01, 0x29, 0x05,       /*   Usage Min/Max                */
    0x91, 0x02,                   /*   Output (Data, Var, Abs)      */
    0x95, 0x01, 0x75, 0x03,       /*   1 x 3 bit                    */
    0x91, 0x01,                   /*   Output (Const) - padding     */
    0x95, 0x06, 0x75, 0x08,       /*   6 x 8 bit                    */
    0x15, 0x00, 0x25, 0x65,       /*   Logical Min 0 / Max 101      */
    0x05, 0x07,                   /*   Usage Page (Key Codes)       */
    0x19, 0x00, 0x29, 0x65,       /*   Usage Min/Max                */
    0x81, 0x00,                   /*   Input (Data, Array)          */
    0xC0                          /* End Collection                 */
};

/* bcdHID = 1.11, country = 0, flags = NormallyConnectable */
static const uint8_t s_hid_info[] = {0x11, 0x01, 0x00, 0x02};
/* Report Reference: {Report ID, Type (1 = Input, 2 = Output)} */
static const uint8_t s_hid_input_ref[] = {HID_REPORT_ID_KEYBOARD, 0x01};
static const uint8_t s_hid_output_ref[] = {HID_REPORT_ID_KEYBOARD, 0x02};
/* PnP ID: nguồn VID = USB (0x02), VID 0x303A (Espressif), PID 0x4001, version 0x0100 */
static const uint8_t s_pnp_id[] = {0x02, 0x3A, 0x30, 0x01, 0x40, 0x00, 0x01};
static const char s_manufacturer[] = "Espressif";

static uint8_t s_hid_protocol_mode = 1; /* 1 = Report mode */
static uint8_t s_hid_ctrl_point;
static uint8_t s_hid_input_report[8];
static uint8_t s_hid_output_report; /* Trạng thái LED (CapsLock...) */
static uint8_t s_battery_level = 100;

/* Mô tả một giá trị thuộc tính: con trỏ dữ liệu + độ dài */
typedef struct
{
    void *data;
    uint16_t len;
} attr_val_t;

static const attr_val_t s_val_report_map = {(void *)s_hid_report_map, sizeof(s_hid_report_map)};
static const attr_val_t s_val_hid_info = {(void *)s_hid_info, sizeof(s_hid_info)};
static const attr_val_t s_val_input_ref = {(void *)s_hid_input_ref, sizeof(s_hid_input_ref)};
static const attr_val_t s_val_output_ref = {(void *)s_hid_output_ref, sizeof(s_hid_output_ref)};
static const attr_val_t s_val_pnp_id = {(void *)s_pnp_id, sizeof(s_pnp_id)};
static const attr_val_t s_val_manufacturer = {(void *)s_manufacturer, sizeof(s_manufacturer) - 1};
static const attr_val_t s_val_protocol_mode = {&s_hid_protocol_mode, 1};
static const attr_val_t s_val_ctrl_point = {&s_hid_ctrl_point, 1};
static const attr_val_t s_val_input_report = {s_hid_input_report, sizeof(s_hid_input_report)};
static const attr_val_t s_val_output_report = {&s_hid_output_report, 1};
static const attr_val_t s_val_battery = {&s_battery_level, 1};

/* ------------------------------------------------------------------ */
/* Trạng thái nội bộ                                                   */
/* ------------------------------------------------------------------ */
static ble_conn_rx_cb_t s_rx_cb;
static ble_conn_state_cb_t s_state_cb;
static uint8_t s_own_addr_type;
static uint16_t s_tx_handle;
static uint16_t s_hid_input_handle;
static uint16_t s_battery_handle;
static volatile uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_notify_enabled;     /* NUS TX   */
static volatile bool s_hid_notify_enabled; /* HID input */
static bool s_initialized;

static int gap_event_cb(struct ble_gap_event *event, void *arg);
static int nus_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg);
static int attr_val_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt, void *arg);
static void start_advertising(void);

/* ------------------------------------------------------------------ */
/* Bảng GATT                                                           */
/* ------------------------------------------------------------------ */
static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        /* ----- HID Service (bàn phím) ----- */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_SVC_HID),
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_HID_INFO),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_hid_info,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_REPORT_MAP),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_report_map,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC,
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_HID_CTRL_POINT),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_ctrl_point,
                .flags = BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_PROTOCOL_MODE),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_protocol_mode,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                /* Input report: ESP32 -> laptop (phím bấm) */
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_REPORT),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_input_report,
                .val_handle = &s_hid_input_handle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY,
                .descriptors = (struct ble_gatt_dsc_def[]){
                    {
                        .uuid = BLE_UUID16_DECLARE(UUID_DSC_REPORT_REF),
                        .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC,
                        .access_cb = attr_val_access_cb,
                        .arg = (void *)&s_val_input_ref,
                    },
                    {0},
                },
            },
            {
                /* Output report: laptop -> ESP32 (đèn CapsLock/NumLock) */
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_REPORT),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_output_report,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC |
                         BLE_GATT_CHR_F_WRITE_NO_RSP,
                .descriptors = (struct ble_gatt_dsc_def[]){
                    {
                        .uuid = BLE_UUID16_DECLARE(UUID_DSC_REPORT_REF),
                        .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC,
                        .access_cb = attr_val_access_cb,
                        .arg = (void *)&s_val_output_ref,
                    },
                    {0},
                },
            },
            {0},
        },
    },
    {
        /* ----- Battery Service ----- */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_SVC_BATTERY),
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_BATTERY_LEVEL),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_battery,
                .val_handle = &s_battery_handle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
            },
            {0},
        },
    },
    {
        /* ----- Device Information Service ----- */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_SVC_DEVICE_INFO),
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_PNP_ID),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_pnp_id,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_MANUFACTURER),
                .access_cb = attr_val_access_cb,
                .arg = (void *)&s_val_manufacturer,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {0},
        },
    },
    {
        /* ----- Nordic UART Service (dữ liệu tuỳ ý) ----- */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_nus_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                /* RX: laptop ghi dữ liệu xuống ESP32 */
                .uuid = &s_nus_rx_uuid.u,
                .access_cb = nus_access_cb,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                /* TX: ESP32 gửi dữ liệu lên laptop qua notify */
                .uuid = &s_nus_tx_uuid.u,
                .access_cb = nus_access_cb,
                .val_handle = &s_tx_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {0},
        },
    },
    {0},
};

/* Đọc/ghi các thuộc tính đơn giản mô tả bằng attr_val_t */
static int attr_val_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    const attr_val_t *v = (const attr_val_t *)arg;

    switch (ctxt->op)
    {
    case BLE_GATT_ACCESS_OP_READ_CHR:
    case BLE_GATT_ACCESS_OP_READ_DSC:
        return os_mbuf_append(ctxt->om, v->data, v->len) == 0
                   ? 0
                   : BLE_ATT_ERR_INSUFFICIENT_RES;

    case BLE_GATT_ACCESS_OP_WRITE_CHR:
    {
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, v->data, v->len, &len) != 0)
        {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        return 0;
    }

    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

static int nus_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR &&
        ble_uuid_cmp(ctxt->chr->uuid, &s_nus_rx_uuid.u) == 0)
    {
        static uint8_t buf[BLE_CONN_RX_BUF_SIZE];
        uint16_t len = 0;
        int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len);
        if (rc != 0)
        {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        ESP_LOGD(TAG, "RX %u bytes", len);
        if (s_rx_cb)
        {
            s_rx_cb(buf, len);
        }
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

/* ------------------------------------------------------------------ */
/* Quảng bá (advertising)                                              */
/* ------------------------------------------------------------------ */
static void start_advertising(void)
{
    int rc;

    /* Gói quảng bá: flags + appearance (bàn phím) + UUID HID + UUID NUS (29 byte) */
    static const ble_uuid16_t adv_uuid16[] = {BLE_UUID16_INIT(UUID_SVC_HID)};

    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.appearance = BLE_APPEARANCE_HID_KEYBOARD;
    fields.appearance_is_present = 1;
    fields.uuids16 = adv_uuid16;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 0;
    fields.uuids128 = &s_nus_svc_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "adv_set_fields lỗi: %d", rc);
        return;
    }

    /* Scan response: tên thiết bị */
    const char *name = ble_svc_gap_device_name();
    size_t name_len = strlen(name);
    struct ble_hs_adv_fields rsp = {0};
    rsp.name = (const uint8_t *)name;
    rsp.name_len = name_len > BLE_CONN_ADV_NAME_MAX ? BLE_CONN_ADV_NAME_MAX : name_len;
    rsp.name_is_complete = name_len <= BLE_CONN_ADV_NAME_MAX;

    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "adv_rsp_set_fields lỗi: %d", rc);
        return;
    }

    struct ble_gap_adv_params adv_params = {0};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;

    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, gap_event_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY)
    {
        ESP_LOGE(TAG, "adv_start lỗi: %d", rc);
        return;
    }
    ESP_LOGI(TAG, "Đang quảng bá với tên \"%s\"", name);
}

/* ------------------------------------------------------------------ */
/* Sự kiện GAP                                                         */
/* ------------------------------------------------------------------ */
static void set_connected(uint16_t handle)
{
    bool was_connected = (s_conn_handle != BLE_HS_CONN_HANDLE_NONE);
    s_conn_handle = handle;
    s_notify_enabled = false;
    s_hid_notify_enabled = false;
    bool now_connected = (handle != BLE_HS_CONN_HANDLE_NONE);
    if (s_state_cb && was_connected != now_connected)
    {
        s_state_cb(now_connected);
    }
}

static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0)
        {
            ESP_LOGI(TAG, "Đã kết nối (handle=%d)", event->connect.conn_handle);
            set_connected(event->connect.conn_handle);
            /* Chủ động yêu cầu mã hoá: nếu đã ghép đôi trước đó sẽ dùng lại khoá */
            ble_gap_security_initiate(event->connect.conn_handle);
        }
        else
        {
            ESP_LOGW(TAG, "Kết nối thất bại (status=%d), quảng bá lại",
                     event->connect.status);
            start_advertising();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "Ngắt kết nối (reason=0x%x)", event->disconnect.reason);
        set_connected(BLE_HS_CONN_HANDLE_NONE);
        start_advertising();
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        start_advertising();
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_tx_handle)
        {
            s_notify_enabled = event->subscribe.cur_notify;
            ESP_LOGI(TAG, "NUS notify %s", s_notify_enabled ? "BẬT" : "TẮT");
        }
        else if (event->subscribe.attr_handle == s_hid_input_handle)
        {
            s_hid_notify_enabled = event->subscribe.cur_notify;
            ESP_LOGI(TAG, "HID notify %s", s_hid_notify_enabled ? "BẬT" : "TẮT");
        }
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU = %d", event->mtu.value);
        break;

    case BLE_GAP_EVENT_ENC_CHANGE:
        ESP_LOGI(TAG, "Mã hoá liên kết: status=%d", event->enc_change.status);
        break;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
    {
        /* Laptop đã xoá bond cũ và ghép đôi lại: xoá bond cũ phía ESP32 */
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0)
        {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    default:
        break;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Đồng bộ host / task                                                 */
/* ------------------------------------------------------------------ */
static void on_reset(int reason)
{
    ESP_LOGE(TAG, "BLE host reset, reason=%d", reason);
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "Không có địa chỉ BLE hợp lệ: %d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "infer_auto lỗi: %d", rc);
        return;
    }

    uint8_t addr[6] = {0};
    ble_hs_id_copy_addr(s_own_addr_type, addr, NULL);
    ESP_LOGI(TAG, "Địa chỉ BLE: %02X:%02X:%02X:%02X:%02X:%02X",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);

    start_advertising();
}

static void host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE host task chạy");
    nimble_port_run(); /* Chỉ thoát khi nimble_port_stop() */
    nimble_port_freertos_deinit();
}

/* ------------------------------------------------------------------ */
/* API public                                                          */
/* ------------------------------------------------------------------ */
esp_err_t ble_conn_init(const ble_conn_config_t *cfg)
{
    if (cfg == NULL || cfg->device_name == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_initialized)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* NVS cần cho PHY calibration và lưu thông tin ghép đôi */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "nvs_flash_init lỗi: %s", esp_err_to_name(err));
        return err;
    }

    err = nimble_port_init();
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "nimble_port_init lỗi: %s", esp_err_to_name(err));
        return err;
    }

    s_rx_cb = cfg->on_receive;
    s_state_cb = cfg->on_state;

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* Bảo mật: "Just Works" + bonding (HID bắt buộc mã hoá) */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(s_gatt_svcs);
    if (rc == 0)
    {
        rc = ble_gatts_add_svcs(s_gatt_svcs);
    }
    if (rc != 0)
    {
        ESP_LOGE(TAG, "Đăng ký GATT lỗi: %d", rc);
        return ESP_FAIL;
    }

    rc = ble_svc_gap_device_name_set(cfg->device_name);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "Đặt tên thiết bị lỗi: %d", rc);
        return ESP_ERR_INVALID_ARG;
    }
    ble_svc_gap_device_appearance_set(BLE_APPEARANCE_HID_KEYBOARD);

    ble_store_config_init();

    s_initialized = true;
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

esp_err_t ble_conn_send(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t conn = s_conn_handle;
    if (conn == BLE_HS_CONN_HANDLE_NONE || !s_notify_enabled)
    {
        return ESP_ERR_INVALID_STATE;
    }

    uint16_t mtu = ble_att_mtu(conn);
    size_t chunk = (mtu > 3) ? (size_t)(mtu - 3) : 20;

    while (len > 0)
    {
        size_t n = len < chunk ? len : chunk;
        int rc;
        int retry = 0;
        do
        {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(data, n);
            if (om == NULL)
            {
                rc = BLE_HS_ENOMEM;
            }
            else
            {
                rc = ble_gatts_notify_custom(conn, s_tx_handle, om); /* om luôn được giải phóng */
            }
            if (rc == BLE_HS_ENOMEM)
            {
                vTaskDelay(pdMS_TO_TICKS(10)); /* Chờ buffer trống */
            }
        } while (rc == BLE_HS_ENOMEM && ++retry < BLE_CONN_SEND_RETRY);

        if (rc != 0)
        {
            ESP_LOGW(TAG, "notify lỗi: %d", rc);
            return (rc == BLE_HS_ENOMEM) ? ESP_ERR_NO_MEM : ESP_FAIL;
        }
        data += n;
        len -= n;
    }
    return ESP_OK;
}

esp_err_t ble_conn_send_str(const char *str)
{
    if (str == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    return ble_conn_send((const uint8_t *)str, strlen(str));
}

esp_err_t ble_conn_hid_send_keys(uint8_t modifier, const uint8_t keys[6])
{
    uint16_t conn = s_conn_handle;
    if (conn == BLE_HS_CONN_HANDLE_NONE || !s_hid_notify_enabled)
    {
        return ESP_ERR_INVALID_STATE;
    }

    s_hid_input_report[0] = modifier;
    s_hid_input_report[1] = 0;
    if (keys != NULL)
    {
        memcpy(&s_hid_input_report[2], keys, 6);
    }
    else
    {
        memset(&s_hid_input_report[2], 0, 6);
    }

    struct os_mbuf *om = ble_hs_mbuf_from_flat(s_hid_input_report, sizeof(s_hid_input_report));
    if (om == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    return ble_gatts_notify_custom(conn, s_hid_input_handle, om) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t ble_conn_set_battery_level(uint8_t percent)
{
    s_battery_level = percent > 100 ? 100 : percent;
    if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE)
    {
        ble_gatts_chr_updated(s_battery_handle); /* Notify nếu laptop đã đăng ký */
    }
    return ESP_OK;
}

bool ble_conn_is_connected(void)
{
    return s_conn_handle != BLE_HS_CONN_HANDLE_NONE;
}

bool ble_conn_is_ready(void)
{
    return ble_conn_is_connected() && s_notify_enabled;
}

esp_err_t ble_conn_disconnect(void)
{
    uint16_t conn = s_conn_handle;
    if (conn == BLE_HS_CONN_HANDLE_NONE)
    {
        return ESP_ERR_INVALID_STATE;
    }
    return ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM) == 0 ? ESP_OK : ESP_FAIL;
}
