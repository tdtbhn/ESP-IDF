#include <stdlib.h>
#include <stdbool.h>
#include <stdatomic.h>
#include "esp_log.h"
#include "esp_check.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_net.h"
#include "usb_ncm.h"

/* MAC advertised to the host for the USB side of the virtual link. Locally
 * administered (bit 1 of the first octet), so it cannot clash with a real
 * vendor address. When bridging, frames pass through unmodified, so this
 * address never appears on the wire - it is only the USB-side identity. */
#define USB_NCM_MAC     {0x02, 0x02, 0x11, 0x22, 0x33, 0x44}

/* esp_tinyusb's built-in default device descriptor only declares the
 * Interface Association Descriptor class triple when CDC is enabled - with
 * NCM alone it reports class 0/0/0. CDC-NCM groups its control and data
 * interfaces with an IAD, and the USB spec requires such a device to report
 * MISC/COMMON/IAD, otherwise Windows never binds the CDC-NCM class driver.
 * Its auto product ID bitmap likewise has no bit for the NET class, leaving
 * every NCM-only build on the same 0x4000 PID. So supply our own device
 * descriptor; the configuration descriptors from the component are correct
 * and stay in use. */
#define USB_NCM_PID     0x4001

static const char *TAG = "usb_ncm";

/* Every queued packet holds a slot in TinyUSB's device event queue
 * (CFG_TUD_TASK_QUEUE_SZ, 16 by default) from the moment it is handed over
 * until the stack copies it out. Overrunning that queue makes TinyUSB assert
 * and discard the event, and a discarded event means the deferred send never
 * runs - stranding both the packet descriptor and the frame buffer. So the
 * count of packets in flight is capped well below the queue size, leaving
 * room for the stack's own control events. */
#define MAX_INFLIGHT    8

static bool s_started = false;
static usb_ncm_rx_cb_t s_rx_cb = NULL;
static void *s_rx_ctx = NULL;
static atomic_int s_inflight;

static const tusb_desc_device_t s_device_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = TINYUSB_ESPRESSIF_VID,
    .idProduct = USB_NCM_PID,
    .bcdDevice = CONFIG_TINYUSB_DESC_BCD_DEVICE,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

/* Must mirror the device descriptor's class triple, or the host sees a
 * different device identity when it switches speeds. */
static const tusb_desc_device_qualifier_t s_qualifier_desc = {
    .bLength = sizeof(tusb_desc_device_qualifier_t),
    .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .bNumConfigurations = 0x01,
    .bReserved = 0,
};

/* Invoked by TinyUSB once a queued frame has been copied out - which is also
 * the moment its event queue slot is released. */
static void tx_buffer_free(void *buffer, void *ctx)
{
    atomic_fetch_sub_explicit(&s_inflight, 1, memory_order_relaxed);
    free(buffer);
}

static esp_err_t net_recv(void *buffer, uint16_t len, void *ctx)
{
    return s_rx_cb(buffer, len, s_rx_ctx);
}

esp_err_t usb_ncm_start(usb_ncm_rx_cb_t rx_cb, void *ctx)
{
    ESP_RETURN_ON_FALSE(rx_cb != NULL, ESP_ERR_INVALID_ARG, TAG, "rx_cb cannot be NULL");
    ESP_RETURN_ON_FALSE(!s_started, ESP_ERR_INVALID_STATE, TAG, "already started");

    s_rx_cb = rx_cb;
    s_rx_ctx = ctx;

    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    tusb_cfg.descriptor.device = &s_device_desc;
    tusb_cfg.descriptor.qualifier = &s_qualifier_desc;
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&tusb_cfg), TAG, "driver install failed");

    tinyusb_net_config_t net_config = {
        .mac_addr = USB_NCM_MAC,
        .on_recv_callback = net_recv,
        .free_tx_buffer = tx_buffer_free,
    };
    ESP_RETURN_ON_ERROR(tinyusb_net_init(&net_config), TAG, "net init failed");

    s_started = true;
    return ESP_OK;
}

bool usb_ncm_can_send(uint8_t reserve)
{
    int limit = (int)MAX_INFLIGHT - (int)reserve;

    return atomic_load_explicit(&s_inflight, memory_order_relaxed) < limit;
}

esp_err_t usb_ncm_send(void *buffer, uint16_t len)
{
    // Guard the event queue even if a caller ignored usb_ncm_can_send():
    // overrunning it strands packets rather than merely dropping them. No
    // reserve here - this is the hard cap, not a policy.
    if (!usb_ncm_can_send(0)) {
        free(buffer);
        return ESP_ERR_NO_MEM;
    }

    // Counted before submitting, so a completion running on the other core
    // can never decrement below what has actually been handed over.
    atomic_fetch_add_explicit(&s_inflight, 1, memory_order_relaxed);

    // Async so the caller is not blocked for the duration of the USB transfer.
    // On success TinyUSB releases the buffer through tx_buffer_free(); when it
    // never got queued, nothing else will, so release it here.
    esp_err_t err = tinyusb_net_send_async(buffer, len, buffer);
    if (err != ESP_OK) {
        atomic_fetch_sub_explicit(&s_inflight, 1, memory_order_relaxed);
        free(buffer);
    }
    return err;
}
