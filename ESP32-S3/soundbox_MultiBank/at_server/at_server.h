/**
 * Minimal AT server for production test.
 * Currently supports:
 *   AT      -> OK
 *   AT+RST  -> OK then restart
 *   AT+GMR  -> OK <fw version>
 * Unknown  -> ERROR
 * Lines terminated by \r or \n. Response ends with \r\n.
 */
#pragma once
#include "soundbox_buttons.h"
#ifdef __cplusplus
extern "C" {
#endif

void at_server_start(void);
bool at_server_button_test_enabled(void);
void at_server_button_event(sb_btn_id_t btn_id, sb_btn_evt_type_t evt_type);

#ifdef __cplusplus
}
#endif
