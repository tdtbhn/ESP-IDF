#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>

// Start production (factory) mode protocol server (blocking call).
// It initializes the console over USB Serial/JTAG and processes AT commands.
void factory_mode_start(void);

// Convenience: check if SN file exists; if missing, start factory and return true.
bool factory_check_and_start(const char *sn_cfg_path);

// Check if factory mode is active.
bool is_factory_mode(void);

#ifdef __cplusplus
}
#endif
