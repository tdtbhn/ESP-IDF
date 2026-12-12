/*
 * SCCB-level connection check for:
 *   - Waveshare ESP32-P4-Module-DEV-KIT   (MIPI-CSI host)
 *   - Raspberry Pi Camera Module Rev 1.3  (OmniVision OV5647, 2-lane MIPI, RAW)
 *
 * This runs before any video bring-up so a cabling problem is reported as a
 * cabling problem instead of a driver error deeper down.
 */

#include "cam_check.h"

#include "esp_log.h"
#include "cam_pins.h"

/* OV5647 identity */
#define OV5647_ADDR             0x36        /* 7-bit; 0x6C/0x6D on the 8-bit bus */
#define OV5647_REG_ID_H         0x300A
#define OV5647_REG_ID_L         0x300B
#define OV5647_ID               0x5647

static const char *TAG = "cam_check";

/* Candidate SCL/SDA pairs, most likely first. */
static const struct {
    int scl;
    int sda;
} s_pin_candidates[] = {
    { CAM_SCCB_SCL_PIN, CAM_SCCB_SDA_PIN },
#if CAM_SCAN_ALTERNATE_PINS
    { 7, 8 },       /* swapped, in case the silkscreen lied */
    { 21, 20 },
    { 20, 21 },
#endif
};

/* Opens a bus on the given pins and probes every 7-bit address. Returns the
 * bus handle on success, with *ov5647_found telling whether 0x36 answered. */
static i2c_master_bus_handle_t scan_bus(int scl, int sda, bool *ov5647_found)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = CAM_SCCB_PORT,
        .scl_io_num = scl,
        .sda_io_num = sda,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    i2c_master_bus_handle_t bus = NULL;
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &bus);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SCL=%d SDA=%d: bus init failed (%s)", scl, sda, esp_err_to_name(ret));
        return NULL;
    }

    int found = 0;
    *ov5647_found = false;
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus, addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "  device at 0x%02X%s", addr,
                     addr == OV5647_ADDR ? "  <-- OV5647" : "");
            found++;
            if (addr == OV5647_ADDR) {
                *ov5647_found = true;
            }
        }
    }

    if (found == 0) {
        ESP_LOGW(TAG, "SCL=%d SDA=%d: bus is silent", scl, sda);
        i2c_del_master_bus(bus);
        return NULL;
    }

    ESP_LOGI(TAG, "SCL=%d SDA=%d: %d device(s)", scl, sda, found);
    return bus;
}

/* Walks the candidate list and keeps the first bus that answers. */
static i2c_master_bus_handle_t find_bus(bool *ov5647_found)
{
    for (int i = 0; i < (int)(sizeof(s_pin_candidates) / sizeof(s_pin_candidates[0])); i++) {
        int scl = s_pin_candidates[i].scl;
        int sda = s_pin_candidates[i].sda;

        /* Skip repeats of the configured pair. */
        bool dup = false;
        for (int j = 0; j < i; j++) {
            if (s_pin_candidates[j].scl == scl && s_pin_candidates[j].sda == sda) {
                dup = true;
            }
        }
        if (dup) {
            continue;
        }

        ESP_LOGI(TAG, "scanning SCL=%d SDA=%d ...", scl, sda);
        i2c_master_bus_handle_t bus = scan_bus(scl, sda, ov5647_found);
        if (bus) {
            if (i != 0) {
                ESP_LOGW(TAG, "answered on SCL=%d SDA=%d, not the configured pins - "
                              "update CAM_SCCB_SCL_PIN/CAM_SCCB_SDA_PIN in cam_pins.h", scl, sda);
            }
            return bus;
        }
    }

    return NULL;
}

/* OV5647 registers are 16-bit addressed, 8-bit wide. */
static esp_err_t sccb_read8(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t *val)
{
    uint8_t addr_buf[2] = { reg >> 8, reg & 0xFF };
    return i2c_master_transmit_receive(dev, addr_buf, sizeof(addr_buf), val, 1, 1000);
}

static bool check_id(i2c_master_bus_handle_t bus)
{
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OV5647_ADDR,
        .scl_speed_hz = CAM_SCCB_FREQ_HZ,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(bus, &dev_cfg, &dev) != ESP_OK) {
        ESP_LOGE(TAG, "cannot add device 0x%02X", OV5647_ADDR);
        return false;
    }

    uint8_t id_h = 0, id_l = 0;
    esp_err_t ret = sccb_read8(dev, OV5647_REG_ID_H, &id_h);
    if (ret == ESP_OK) {
        ret = sccb_read8(dev, OV5647_REG_ID_L, &id_l);
    }
    i2c_master_bus_rm_device(dev);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "chip ID read failed: %s (try a shorter cable or a lower "
                      "CAM_SCCB_FREQ_HZ)", esp_err_to_name(ret));
        return false;
    }

    uint16_t id = ((uint16_t)id_h << 8) | id_l;
    ESP_LOGI(TAG, "chip ID = 0x%04X (expected 0x%04X)", id, OV5647_ID);
    if (id != OV5647_ID) {
        ESP_LOGE(TAG, "wrong sensor - this is not an OV5647");
        return false;
    }

    ESP_LOGI(TAG, "OV5647 confirmed, SCCB link is healthy");
    return true;
}

static void print_wiring_help(void)
{
    ESP_LOGW(TAG, "nothing answered on the SCCB bus. Check, in this order:");
    ESP_LOGW(TAG, " 1. FPC orientation - contacts face the correct side at BOTH ends,");
    ESP_LOGW(TAG, "    and the connector latch is pushed back down");
    ESP_LOGW(TAG, " 2. the P4 kit's CSI connector is 22-pin 0.5mm; the Pi Cam Rev 1.3 is");
    ESP_LOGW(TAG, "    15-pin 1.0mm - you need the 22-to-15-pin adapter cable, not the");
    ESP_LOGW(TAG, "    white ribbon that shipped with the camera");
    ESP_LOGW(TAG, " 3. 3V3 on the connector - the camera draws ~250 mA, so power the kit");
    ESP_LOGW(TAG, "    from a supply that can deliver it (not a weak USB port)");
    ESP_LOGW(TAG, " 4. the SCCB pins in cam_pins.h against your board schematic");
}

i2c_master_bus_handle_t cam_check_sccb(void)
{
    ESP_LOGI(TAG, "=== SCCB bus scan ===");

    bool ov5647_seen = false;
    i2c_master_bus_handle_t bus = find_bus(&ov5647_seen);
    if (!bus) {
        print_wiring_help();
        return NULL;
    }

    if (!ov5647_seen) {
        ESP_LOGE(TAG, "bus is alive but 0x%02X did not answer - the device(s) listed "
                      "above are something else on a shared bus", OV5647_ADDR);
        return NULL;
    }

    if (!check_id(bus)) {
        return NULL;
    }

    return bus;
}
