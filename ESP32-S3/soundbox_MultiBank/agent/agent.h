#ifndef __AGENT__
#define __AGENT__

#include <stdbool.h>

#include "error_code.h"
#include "cJSON.h"
#include "message.h"
#include "http_download.h"

#define PATH_ROOT "D:/"

#define AGENT_CONFIG_BANK_RECORD_FILE "D:/agent_config_bank_command.json"
#define AGENT_MQTT_PAYLOAD_SIZE       4096

#define TOPIC_LEN MAX_STRING_LENGTH

#define REQ_ID_LEN 64


typedef struct {
    char pub_req[TOPIC_LEN];
    uint8_t ae_create_enqueued;
    uint8_t oneM2m_post_ae_enqueued;
    /* registration completion flags */
    uint8_t platform_cnt_done;
    uint8_t platform_sub_done;
    uint8_t app_cnt_done;
    uint8_t app_sub_done;
    uint8_t telemetry_cnt_done;
    uint8_t connected_sent;
    /* Set once the "connected" device-status ACK has been handled, so a
     * duplicate/delayed re-delivery of the same ACK (network retry, broker
     * redelivery) does not replay the LED/voice notification again. */
    uint8_t connected_ack_processed;
    /* in-flight request flags to avoid enqueue duplicates */
    uint8_t platform_cnt_req_sent;
    uint8_t platform_sub_req_sent;
    uint8_t app_cnt_req_sent;
    uint8_t app_sub_req_sent;
    uint8_t telemetry_cnt_req_sent;
    uint8_t telemetry_bootstrap_sent;
    uint8_t command_bootstrap_sent;
} Agent_IotCtx_t;


/* Last received command/context (saved for ACK/response builders) */
/* Reduce sizes for long-lived static buffers to save RAM */
#ifndef AGENT_SMALL_STR
#define AGENT_SMALL_STR REQ_ID_LEN
#endif
#ifndef AGENT_NAME_STR
#define AGENT_NAME_STR 64
#endif
#ifndef AGENT_RAW_CON
#define AGENT_RAW_CON 256
#endif

typedef struct {
    char rqi[AGENT_SMALL_STR];
    char typeMessage[AGENT_NAME_STR];
    char commandId[AGENT_NAME_STR];
    char name[AGENT_NAME_STR];
    char commandType[AGENT_NAME_STR];
    char recordId[AGENT_NAME_STR];
    char raw_con[AGENT_RAW_CON];
} Agent_LastCmd_t;

typedef struct 
{
    char Pub_req[256];
    char Sub_req[256];
    char Pub_Resp[256];
    char Sub_Resp[256];
}topic_mqtt;


topic_mqtt create_topic(connected_inf con_inf);

int Agent_IotPrepare(const connected_inf *inf, topic_mqtt *topic_out);
void coppy_string(char *dst, size_t dst_size, const char *src);
int Agent_IotEnqueueCreateAe(void);
void Agent_IotProcessRegistration(void);
/* Xoa sach tien do dang ky oneM2M (khong giu buoc nao da xong) */
void Agent_IotResetRegistration(void);
/* Da qua deviceStatus "connected" -> chuoi dang ky hoan tat */
bool Agent_IotRegistrationDone(void);
/* process_task goi dinh ky: phat hien buoc treo -> reset + bao that bai */
void Agent_IotRegistrationTick(void);
int Agent_HandleOneM2MMessage(const char *payload);
int Agent_BuildOneM2MAck(const char *payload, char *output, size_t output_size);
int Send_Message_RemoveDecivce(void);

/* Called from app_process.c on PWR_EVT_BATTERY_PERCENT_CHANGED (battery_charger.c).
 * Republishes a fresh device-status/telemetry snapshot so app/server see the
 * new battery % without waiting for a reconnect. Sends immediately if the
 * telemetry container is ready and MQTT is up; otherwise queues for the next
 * opportunity (flushed the same way as the pending OTA response). */
void Agent_NotifyBatteryChanged(int percent);

/* True trong suot qua trinh cap nhat cau hinh bank (lenh configBrandName):
 * tinh tu luc bat dau tai goi voice, qua buoc luu brandName/voiceVersion, cho
 * den khi thiet bi reboot. Chi ve false khi qua trinh that bai (tai qua han).
 *
 * app_process dung ham nay - cung voi OTA_Https_IsRunning() cho OTA firmware -
 * de khoa TOAN BO phim bam: mot lan tat nguon / reset factory chen vao giua se
 * lam hong goi giong dang ghi xuong SPIFFS. */
bool Agent_BankConfigInProgress(void);

/* Factory cleanup shared by the MQTT commission remove flow and the local
 * button-triggered reset: deletes the downloaded multibank voice directories
 * and the persisted transaction history. Publish the remove/ack message
 * FIRST, then call this, then reset_factory() + reboot.
 * Returns 0 when everything was removed, <0 if any deletion failed. */
int Agent_Factory_Cleanup_Files(void);

#endif
