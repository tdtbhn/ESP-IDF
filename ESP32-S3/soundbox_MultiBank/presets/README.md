Presets for building the Soundbox example without modifying the SDK.

Usage (PowerShell):

# ESP32-S3-BOX-3 build
idf.py set-target esp32s3 ; idf.py -DSDKCONFIG_DEFAULTS="presets/sdkconfig.defaults.box3" menuconfig build flash monitor

# Custom Soundbox V1.0 build
idf.py set-target esp32 ; idf.py -DSDKCONFIG_DEFAULTS="presets/sdkconfig.defaults.soundbox_v1_0" menuconfig build flash monitor

Notes:
- You may run the above from the example directory: examples/soundbox
- The preset sets the board Kconfig (when available) and the chip target.
- Wi‑Fi credentials in these presets are optional; the example currently hardcodes SSID/PASS in code.
- Ensure your audio resources are under examples/soundbox/spiffs/resource/{tips,voice} before building.
