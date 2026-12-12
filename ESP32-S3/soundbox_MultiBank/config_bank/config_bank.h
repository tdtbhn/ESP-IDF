#ifndef __CONFIG_BANK_H__
#define __CONFIG_BANK_H__

#include <stdio.h>
#include <cJSON.h>
#include "data_login.h"
#include "message.h" /* provides BrandVoiceConfig */

BrandVoiceConfig Get_Config_From_Cmd(cJSON *cmd_doc);
int Save_Config(const BrandVoiceConfig *config);
BrandVoiceConfig Get_Config(void);
int Set_Default_Config(void);

#endif /* __CONFIG_BANK_H__ */