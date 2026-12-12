/* Transparent L2 bridge: RJ45 Ethernet <-> USB network adapter.
 *
 * Frames are forwarded between the two ports unmodified, with no IP stack in
 * the path, so the attached host appears directly on the Ethernet segment -
 * it gets its address from the network's own DHCP server exactly as if it
 * were cabled to the switch.
 */
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <inttypes.h>
#include "esp_event.h"
#include "esp_log.h"
#include "eth_iface.h"
#include "usb_ncm.h"
#include "packet_monitor.h"
#include "packet_parser.h"
#include "flow_table.h"
#include "qos_class.h"
#include "tx_sched.h"

#define ETH_HDR_LEN         14
#define ETH_ADDR_LEN        6
#define ETH_DST_OFFSET      0
#define ETH_SRC_OFFSET      6

static const char *TAG = "eth_usb_bridge";

/* The RJ45 port runs promiscuous, so it picks up every frame on the segment -
 * including traffic between hosts that has nothing to do with us. Forwarding
 * all of it would swamp the USB link. So learn the attached host's address
 * from the frames it sends and, once known, only forward what it should
 * actually see. Until then we flood, exactly as a learning bridge does. */
static uint8_t s_host_mac[ETH_ADDR_LEN];
static bool s_host_mac_known = false;

static bool frame_is_for_host(const uint8_t *frame)
{
    const uint8_t *dst = frame + ETH_DST_OFFSET;

    // Bit 0 of the first octet marks broadcast and multicast, which every
    // host on the segment is entitled to see (ARP, DHCP, mDNS...).
    if (dst[0] & 0x01) {
        return true;
    }
    if (!s_host_mac_known) {
        return true;
    }
    return memcmp(dst, s_host_mac, ETH_ADDR_LEN) == 0;
}

/* RJ45 -> USB host. Owns the frame: hands it to the scheduler, which frees it
 * on every path, or releases it here when it is not ours to forward. */
static esp_err_t eth_to_usb(uint8_t *buffer, uint32_t len, void *ctx)
{
    // Counted before filtering, so the stats show everything arriving on the
    // segment rather than only the share destined for the host.
    packet_monitor_record(PKT_DIR_RX, buffer, len);

    if (len < ETH_HDR_LEN || !frame_is_for_host(buffer)) {
        free(buffer);
        return ESP_OK;
    }

    // Flows are built only from forwarded frames. Traffic between other hosts
    // on the segment is visible thanks to promiscuous mode but cannot be
    // scheduled by us, so tracking it would only crowd out the table.
    packet_info_t info;
    packet_parse(buffer, len, &info);
    qos_class_t cls = flow_table_update(&info, len);

    // Queued rather than sent here: the scheduler decides the order packets
    // leave in, which is impossible once a packet has already been handed to
    // USB from the receive path.
    if (tx_sched_submit(buffer, (uint16_t)len, qos_queue_for(cls)) != ESP_OK) {
        ESP_LOGD(TAG, "dropped eth->usb frame (%" PRIu32 " bytes)", len);
    }
    return ESP_OK;
}

/* USB host -> RJ45. The frame belongs to TinyUSB and eth_iface_send() copies
 * it into the MAC's DMA descriptors, so there is nothing to release here. */
static esp_err_t usb_to_eth(void *buffer, uint16_t len, void *ctx)
{
    if (len >= ETH_HDR_LEN) {
        const uint8_t *src = (const uint8_t *)buffer + ETH_SRC_OFFSET;
        if (!s_host_mac_known || memcmp(s_host_mac, src, ETH_ADDR_LEN) != 0) {
            memcpy(s_host_mac, src, ETH_ADDR_LEN);
            s_host_mac_known = true;
            ESP_LOGI(TAG, "host MAC %02x:%02x:%02x:%02x:%02x:%02x",
                     src[0], src[1], src[2], src[3], src[4], src[5]);
        }
    }

    if (eth_iface_send(buffer, len) != ESP_OK) {
        ESP_LOGD(TAG, "dropped usb->eth frame (%u bytes)", len);
        return ESP_OK;
    }

    packet_monitor_record(PKT_DIR_TX, buffer, len);

    packet_info_t info;
    packet_parse(buffer, len, &info);
    flow_table_update(&info, len);
    return ESP_OK;
}

void app_main(void)
{
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // USB comes up first and unconditionally: the host must always see the
    // network adapter, even if the RJ45 side is unplugged or the PHY fails.
    ESP_ERROR_CHECK(usb_ncm_start(usb_to_eth, NULL));
    ESP_LOGI(TAG, "USB-NCM device started");

    // Started before Ethernet so no frame can arrive before there is a queue
    // to put it in.
    ESP_ERROR_CHECK(tx_sched_start(usb_ncm_send, usb_ncm_can_send));

    // Ethernet failures must not take the USB device down with them, so they
    // are logged rather than aborted on - usb_to_eth() stays inert until the
    // link is actually up.
    esp_err_t err = eth_iface_start(eth_to_usb, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Ethernet unavailable (%s), USB adapter has no uplink", esp_err_to_name(err));
        return;
    }

    ESP_ERROR_CHECK(packet_monitor_start());
    ESP_ERROR_CHECK(flow_table_start());
    ESP_LOGI(TAG, "Ethernet <-> USB-NCM bridge ready");
}
