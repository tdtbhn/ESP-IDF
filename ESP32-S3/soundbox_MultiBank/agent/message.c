#include "message.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include "config_bank.h"
#include "data_login.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "mqtt_ctrl.h"
#include "app_device.h"
#include "battery_charger.h"
#include "volume_ctrl.h"
#include "dev_info.h"
#include "http_download.h"
#include "voice_update.h"

#define TAG "MESSAGE"

/* Global instances (defined in header as extern) */
DeviceConfig deviceConfig = {0};
RequestIdentifiers requestIds = {0};
ResourceNames resourceNames = {0};

/* Static counter for request IDs */
static uint32_t request_counter = 0;

#define STATUS_PARENT_RN "main-ONE_RetailX"
#define STATUS_CONTAINER_RN "cnt_device_status"

static const char *safe_str(const char *s)
{
	return s ? s : "";
}

static bool is_valid_network_mode_string(const char *mode)
{
	return mode != NULL &&
		   (strcmp(mode, "0") == 0 ||
			strcmp(mode, "1") == 0 ||
			strcmp(mode, "2") == 0);
}

const char *PlatformMessenger_Get_Network_Mode(void)
{
	/* Prefer the persisted selection; otherwise this board is WiFi-only. */
	if (is_valid_network_mode_string(g_data_login.networkMode)) {
		return g_data_login.networkMode;
	}

	return "1";
}

const char *PlatformMessenger_Get_Active_Network_Mode(void)
{
	return "0";
}

const char *PlatformMessenger_Get_Active_Connectivity_Type(void)
{
	return "wifi";
}

const char *PlatformMessenger_Get_Runtime_Status(void)
{
	if (mqtt_ctrl_connected()) {
		return "online";
	}

	wifi_ap_record_t ap = {0};
	if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
		return "online";
	}

	return "offline";
}

const char *PlatformMessenger_Get_Runtime_Battery_Level(int battery_percent)
{
	if (battery_percent < 0) {
		return "Unknown";
	}

	if (battery_percent <= 15) {
		return "Low";
	}

	if (battery_percent <= 60) {
		return "Medium";
	}

	return "High";
}

static void prv_copy_string(char *dest, size_t dest_size, const char *src)
{
	if (!dest || dest_size == 0) {
		return;
	}

	dest[0] = '\0';
	if (!src || src[0] == '\0') {
		return;
	}

	strncpy(dest, src, dest_size - 1);
	dest[dest_size - 1] = '\0';
}

static void prv_fill_runtime_network_details(DeviceStatusRuntimeFields *fields, int *network_rssi)
{
	if (fields == NULL) {
		return;
	}

	if (network_rssi != NULL) {
		*network_rssi = -1;
	}

	wifi_ap_record_t ap = {0};
	if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
		prv_copy_string(fields->wifiSsid, sizeof(fields->wifiSsid), (const char *)ap.ssid);
		if (network_rssi != NULL) {
			*network_rssi = ap.rssi;
		}
	}

	esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
	esp_netif_ip_info_t ip_info;
	if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK) {
		snprintf(fields->ipLocal, sizeof(fields->ipLocal), IPSTR, IP2STR(&ip_info.ip));
	}

	uint8_t mac[6] = {0};
	esp_read_mac(mac, ESP_MAC_WIFI_STA);
	snprintf(fields->macWifi, sizeof(fields->macWifi), "%02X:%02X:%02X:%02X:%02X:%02X",
			 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

int PlatformMessenger_Fill_Runtime_DeviceStatusPayload(DeviceStatusPayload *payload,
													   DeviceStatusRuntimeFields *fields,
													   const BrandVoiceConfig *config)
{
	int battery_percent;
	int network_rssi = -1;

	if (payload == NULL || fields == NULL) {
		return -1;
	}

	memset(fields, 0, sizeof(*fields));
	memset(payload, 0, sizeof(*payload));

	/* Bac bao ra ngoai: 5, 15, 20, 30 ... 100 - xem battery_charger.h */
	battery_percent = battery_get_percent_reported();

	payload->deviceId = deviceConfig.device_ID;
	payload->deviceName = deviceConfig.device_Name;

	prv_copy_string(fields->status, sizeof(fields->status), PlatformMessenger_Get_Runtime_Status());
	snprintf(fields->resetFactory, sizeof(fields->resetFactory), "%d", g_data_login.resetFactory);
	prv_copy_string(fields->uid, sizeof(fields->uid), app_device_sn());

	char fw_ver[32] = {0};
	get_app_softerware_version(fw_ver);
	prv_copy_string(fields->firmwareVersion, sizeof(fields->firmwareVersion), fw_ver);
	/* Version goi voice general nam trong file rieng (module update_vocie),
	 * khong phai trong data_login nhu voiceVersion cua goi giong theo bank. */
	prv_copy_string(fields->voiceGeneralVersion, sizeof(fields->voiceGeneralVersion),
					Audio_ReadVersion(AUDIO_VERSION_FILE));
	prv_copy_string(fields->batteryLevel, sizeof(fields->batteryLevel),
					PlatformMessenger_Get_Runtime_Battery_Level(battery_percent));
	prv_copy_string(fields->networkMode, sizeof(fields->networkMode),
					PlatformMessenger_Get_Active_Network_Mode());
	prv_copy_string(fields->model, sizeof(fields->model),
					g_data_login.Model[0] != '\0' ? g_data_login.Model : "PaymentSpeaker01");
	prv_copy_string(fields->modelDevice, sizeof(fields->modelDevice),
					g_data_login.ModelDevice[0] != '\0' ? g_data_login.ModelDevice : "PS21VP");

	if (config != NULL) {
		prv_copy_string(fields->brandName, sizeof(fields->brandName), config->brandName);
		prv_copy_string(fields->voiceVersion, sizeof(fields->voiceVersion), config->voiceVersion);
	}

	if (fields->brandName[0] == '\0') {
		prv_copy_string(fields->brandName, sizeof(fields->brandName), g_data_login.brandName);
	}

	if (fields->voiceVersion[0] == '\0') {
		prv_copy_string(fields->voiceVersion, sizeof(fields->voiceVersion), g_data_login.voiceVersion);
	}

	prv_fill_runtime_network_details(fields, &network_rssi);

	payload->status = fields->status;
	payload->resetFactory = fields->resetFactory[0] != '\0' ? fields->resetFactory : "";
	payload->macWifi = fields->macWifi[0] != '\0' ? fields->macWifi : "";
	payload->uid = fields->uid[0] != '\0' ? fields->uid : "";
	payload->wifiSsid = fields->wifiSsid[0] != '\0' ? fields->wifiSsid : "";
	payload->ipLocal = fields->ipLocal[0] != '\0' ? fields->ipLocal : "";
	payload->firmwareVersion = fields->firmwareVersion;
	payload->voiceGeneralVersion = fields->voiceGeneralVersion;
	payload->volumeSpeaker = volume_get();

	/* No cellular hardware on this board. */
	payload->cellularBrand = "";

	payload->batteryPercent = battery_percent;
	payload->batteryLevel = fields->batteryLevel;
	payload->networkRssi = network_rssi;
	payload->networkMode = fields->networkMode;
	payload->model = fields->model;
	payload->brandName = fields->brandName[0] != '\0' ? fields->brandName : "";
	payload->voiceVersion = fields->voiceVersion[0] != '\0' ? fields->voiceVersion : "";
	payload->buzzerState = 1;
	payload->buzzerVolume = payload->volumeSpeaker;
	return 0;
}

static const char *json_string_value(const cJSON *item)
{
	return (item && cJSON_IsString(item) && item->valuestring) ? item->valuestring : NULL;
}

static void json_add_string_or_null(cJSON *obj, const char *key, const char *value)
{
	if (!obj || !key) {
		return;
	}

	if (value != NULL) {
		cJSON_AddStringToObject(obj, key, value);
	} else {
		cJSON_AddNullToObject(obj, key);
	}
}

static void json_add_int_or_null(cJSON *obj, const char *key, int value)
{
	if (!obj || !key) {
		return;
	}

	if (value >= 0) {
		cJSON_AddNumberToObject(obj, key, value);
	} else {
		cJSON_AddNullToObject(obj, key);
	}
}

static int json_to_string(cJSON *json, char *output, size_t output_size)
{
	if (!json || !output || output_size == 0)
		return -1;

	char *json_str = cJSON_PrintUnformatted(json);
	if (!json_str)
		return -2;

	size_t len = strlen(json_str);
	if (len >= output_size) {
		cJSON_free(json_str);
		return -3;
	}

	strcpy(output, json_str);
	cJSON_free(json_str);
	return 0;
}

static int store_config_string(char *dest, const char *src, const char *label)
{
	if (!dest || !src || !label)
		return -1;

	strncpy(dest, src, MAX_STRING_LENGTH - 1);
	dest[MAX_STRING_LENGTH - 1] = '\0';
	return 0;
}

static bool matches_non_empty(const char *expected, const char *actual)
{
	return expected && expected[0] && actual && strcmp(actual, expected) == 0;
}

static void refresh_request_id(const char *prefix, char *target, size_t target_size)
{
	if (!prefix || !target || target_size == 0) {
		return;
	}

	if (PlatformMessenger_Generate_Request_ID(prefix, target, target_size) != 0)
		target[0] = '\0';
}

static int build_content_instance_message(const char *from,
									 const char *request_id,
									 const char *to,
									 const char *token,
									 const char *content,
									 char *output,
									 size_t output_size)
{
	if (!output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddStringToObject(root, "fr", safe_str(from));
	cJSON_AddNumberToObject(root, "op", OP_CREATE);
	cJSON_AddStringToObject(root, "rqi", safe_str(request_id));
	cJSON_AddStringToObject(root, "to", safe_str(to));
	cJSON_AddNumberToObject(root, "ty", TY_CONTENT_INSTANCE);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(safe_str(token)));
	cJSON_AddItemToObject(root, "tkns", tkns);

	cJSON *pc = cJSON_CreateObject();
	cJSON_AddItemToObject(root, "pc", pc);

	cJSON *m2m_cin = cJSON_CreateObject();
	cJSON_AddItemToObject(pc, "m2m:cin", m2m_cin);
	cJSON_AddStringToObject(m2m_cin, "cnf", "text/plains:0");
	cJSON_AddStringToObject(m2m_cin, "con", safe_str(content));

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

void PlatformMessenger_Init(void)
{
	memset(&deviceConfig, 0, sizeof(deviceConfig));
	memset(&requestIds, 0, sizeof(requestIds));
	memset(&resourceNames, 0, sizeof(resourceNames));
	request_counter = 0;

	/* sensible defaults for resource names used by agent */
	strncpy(resourceNames.container.application, "cnt_command", MAX_STRING_LENGTH - 1);
	strncpy(resourceNames.container.platform, "cnt_config_platform", MAX_STRING_LENGTH - 1);
	strncpy(resourceNames.container.telemetry, "cnt_telemetry", MAX_STRING_LENGTH - 1);
	strncpy(resourceNames.subscription.application, "subscription_application", MAX_STRING_LENGTH - 1);
	strncpy(resourceNames.subscription.platform, "subscription_platform", MAX_STRING_LENGTH - 1);

	/* pre-generate a few request ids to avoid null rqi usage */
	PlatformMessenger_Generate_Request_ID("rqi_aeid", requestIds.aeid, sizeof(requestIds.aeid));
	PlatformMessenger_Generate_Request_ID("rqi_cnt_app", requestIds.container.application, sizeof(requestIds.container.application));
	PlatformMessenger_Generate_Request_ID("rqi_cnt_plat", requestIds.container.platform, sizeof(requestIds.container.platform));
	PlatformMessenger_Generate_Request_ID("rqi_cnt_tel", requestIds.container.telemetry, sizeof(requestIds.container.telemetry));
	PlatformMessenger_Generate_Request_ID("rqi_sub_app", requestIds.subscription.application, sizeof(requestIds.subscription.application));
	PlatformMessenger_Generate_Request_ID("rqi_sub_plat", requestIds.subscription.platform, sizeof(requestIds.subscription.platform));
	PlatformMessenger_Generate_Request_ID("rqi_cin", requestIds.contentInstance, sizeof(requestIds.contentInstance));
	PlatformMessenger_Generate_Request_ID("rqi_dev_status", requestIds.deviceStatus, sizeof(requestIds.deviceStatus));
	PlatformMessenger_Generate_Request_ID("rqi_dev_telemetry", requestIds.deviceTelemetry, sizeof(requestIds.deviceTelemetry));
}

int PlatformMessenger_Generate_Request_ID(const char *prefix, char *output, size_t output_size)
{
	if (!prefix || !output || output_size == 0)
		return -1;

	request_counter++;
	time_t t = time(NULL);
	unsigned long ts = (unsigned long)(t ? t : 0);

	int res = snprintf(output, output_size, "%s_%lu_%u", prefix, ts, (unsigned)request_counter);
	if (res < 0 || (size_t)res >= output_size)
		return -2;

	return 0;
}

void PlatformMessenger_Set_Device_Config(const char *deviceId, const char *deviceName,
										const char *accessToken, const char *cseId,
										const char *cseName)
{
	if (deviceId) strncpy(deviceConfig.device_ID, deviceId, MAX_STRING_LENGTH - 1);
	if (deviceName) strncpy(deviceConfig.device_Name, deviceName, MAX_STRING_LENGTH - 1);
	if (accessToken) strncpy(deviceConfig.device_Token, accessToken, MAX_STRING_LENGTH - 1);
	if (cseId) strncpy(deviceConfig.cse_id_info, cseId, MAX_STRING_LENGTH - 1);
	if (cseName) strncpy(deviceConfig.cse_name_info, cseName, MAX_STRING_LENGTH - 1);
}

void PlatformMessenger_Update_AEID(const char *aeid)
{
	if (!aeid) return;
	/* update runtime copy */
	strncpy(deviceConfig.aeid_info, aeid, MAX_STRING_LENGTH - 1);
	deviceConfig.aeid_info[MAX_STRING_LENGTH - 1] = '\0';

	/* persist to dataLogin.conf so AE_ID survives reboot */
	if (aeid[0] != '\0') {
		get_data_login();
		strncpy(g_data_login.AE_ID, aeid, sizeof(g_data_login.AE_ID) - 1);
		g_data_login.AE_ID[sizeof(g_data_login.AE_ID) - 1] = '\0';
		if (update_data_login(&g_data_login) != ESP_OK) {
			ESP_LOGE(TAG, "Failed to save AE_ID to dataLogin.conf");
		} else {
			ESP_LOGI(TAG, "Saved AE_ID to dataLogin.conf: %s", g_data_login.AE_ID);
		}
	}
}

int PlatformMessenger_Request_Create_AEID(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_aeid", requestIds.aeid, sizeof(requestIds.aeid));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *mqtt_addr = (char *)malloc(MAX_PATH_LENGTH);
	if (!mqtt_addr) { cJSON_Delete(root); return -3; }
	memset(mqtt_addr, 0, MAX_PATH_LENGTH);
	snprintf(mqtt_addr, MAX_PATH_LENGTH, "mqtt://%s", deviceConfig.device_ID[0] ? deviceConfig.device_ID : "");

	char *cse_addr = (char *)malloc(MAX_PATH_LENGTH);
	if (!cse_addr) { free(mqtt_addr); cJSON_Delete(root); return -4; }
	memset(cse_addr, 0, MAX_PATH_LENGTH);
	snprintf(cse_addr, MAX_PATH_LENGTH, "%s%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info);

	cJSON_AddStringToObject(root, "fr", deviceConfig.device_ID);
	cJSON_AddNumberToObject(root, "op", OP_CREATE);

	cJSON *pc = cJSON_CreateObject();
	cJSON *m2m_ae = cJSON_CreateObject();
	cJSON_AddStringToObject(m2m_ae, "api", API_NAME);
	cJSON_AddBoolToObject(m2m_ae, "rr", 1);

	cJSON *poa = cJSON_CreateArray();
	cJSON_AddItemToArray(poa, cJSON_CreateString(mqtt_addr));
	cJSON_AddItemToObject(m2m_ae, "poa", poa);

	cJSON_AddStringToObject(m2m_ae, "rn", deviceConfig.device_Name);

	cJSON *srv = cJSON_CreateArray();
	cJSON_AddItemToArray(srv, cJSON_CreateString("3"));
	cJSON_AddItemToObject(m2m_ae, "srv", srv);

	cJSON_AddItemToObject(pc, "m2m:ae", m2m_ae);
	cJSON_AddItemToObject(root, "pc", pc);

	cJSON_AddStringToObject(root, "rqi", requestIds.aeid);
	cJSON_AddStringToObject(root, "to", cse_addr);
	cJSON_AddNumberToObject(root, "ty", TY_AE);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);

	cJSON_Delete(root);
	free(mqtt_addr);
	free(cse_addr);
	return ret;
}

int PlatformMessenger_Request_Get_AEID(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	/* Generate a new request id for AE retrieval */
	refresh_request_id("rqi_aeid", requestIds.aeid, sizeof(requestIds.aeid));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *to_str = (char *)malloc(MAX_PATH_LENGTH);
	if (!to_str) { cJSON_Delete(root); return -3; }
	memset(to_str, 0, MAX_PATH_LENGTH);
	snprintf(to_str, MAX_PATH_LENGTH, "%s%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name);

	cJSON_AddStringToObject(root, "fr", deviceConfig.device_ID);
	cJSON_AddNumberToObject(root, "op", OP_RETRIEVE);
	cJSON_AddStringToObject(root, "rqi", requestIds.aeid);
	cJSON_AddStringToObject(root, "to", to_str);
	cJSON_AddNumberToObject(root, "ty", TY_AE);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	free(to_str);
	return ret;
}

int PlatformMessenger_Request_Create_Container_Platform(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_cnt_plat", requestIds.container.platform, sizeof(requestIds.container.platform));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *parent_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!parent_path) { cJSON_Delete(root); return -2; }
	memset(parent_path, 0, MAX_PATH_LENGTH);
	snprintf(parent_path, MAX_PATH_LENGTH, "%s%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name);

	cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
	cJSON_AddNumberToObject(root, "op", OP_CREATE);

	cJSON *pc = cJSON_CreateObject();
	cJSON *m2m_cnt = cJSON_CreateObject();
	cJSON_AddStringToObject(m2m_cnt, "rn", resourceNames.container.platform);
	cJSON_AddItemToObject(pc, "m2m:cnt", m2m_cnt);
	cJSON_AddItemToObject(root, "pc", pc);

	cJSON_AddStringToObject(root, "rqi", requestIds.container.platform);
	cJSON_AddStringToObject(root, "to", parent_path);
	cJSON_AddNumberToObject(root, "ty", TY_CONTAINER);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	free(parent_path);
	return ret;
}

int PlatformMessenger_Request_Create_Subscription_Platform(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_sub_plat", requestIds.subscription.platform, sizeof(requestIds.subscription.platform));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *notif_uri = (char *)malloc(MAX_PATH_LENGTH);
	if (!notif_uri) { cJSON_Delete(root); return -2; }
	memset(notif_uri, 0, MAX_PATH_LENGTH);
	snprintf(notif_uri, MAX_PATH_LENGTH, "%s/%s", deviceConfig.cse_id_info, deviceConfig.aeid_info);

	char *container_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!container_path) { free(notif_uri); cJSON_Delete(root); return -2; }
	memset(container_path, 0, MAX_PATH_LENGTH);
	snprintf(container_path, MAX_PATH_LENGTH, "%s%s/%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name, resourceNames.container.platform);

	cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
	cJSON_AddNumberToObject(root, "op", OP_CREATE);

	cJSON *pc = cJSON_CreateObject();
	cJSON *m2m_sub = cJSON_CreateObject();
	cJSON_AddStringToObject(m2m_sub, "rn", resourceNames.subscription.platform);

	cJSON *enc = cJSON_CreateObject();
	cJSON *net = cJSON_CreateArray();
	cJSON_AddItemToArray(net, cJSON_CreateNumber(NET_CREATE_DIRECT_CHILD));
	cJSON_AddItemToObject(enc, "net", net);
	cJSON_AddItemToObject(m2m_sub, "enc", enc);
	cJSON_AddStringToObject(m2m_sub, "nu", notif_uri);

	cJSON_AddNumberToObject(m2m_sub, "nct", 1);

	cJSON_AddItemToObject(pc, "m2m:sub", m2m_sub);
	cJSON_AddItemToObject(root, "pc", pc);

	cJSON_AddStringToObject(root, "rqi", requestIds.subscription.platform);
	cJSON_AddStringToObject(root, "to", container_path);
	cJSON_AddNumberToObject(root, "ty", TY_SUBSCRIPTION);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	free(notif_uri);
	free(container_path);
	return ret;
}

int PlatformMessenger_Request_Get_Subscription_Platform(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_sub_plat_get", requestIds.subscription.platform_retrieve, sizeof(requestIds.subscription.platform_retrieve));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *sub_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!sub_path) { cJSON_Delete(root); return -2; }
	memset(sub_path, 0, MAX_PATH_LENGTH);
	snprintf(sub_path, MAX_PATH_LENGTH, "%s%s/%s/%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name, resourceNames.container.platform, resourceNames.subscription.platform);

	cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
	cJSON_AddNumberToObject(root, "op", OP_RETRIEVE);
	cJSON_AddStringToObject(root, "rqi", requestIds.subscription.platform_retrieve);
	cJSON_AddStringToObject(root, "to", sub_path);
	cJSON_AddNumberToObject(root, "ty", TY_SUBSCRIPTION);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	free(sub_path);
	return ret;
}

int PlatformMessenger_Request_Create_Container_Application(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_cnt_app", requestIds.container.application, sizeof(requestIds.container.application));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *parent_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!parent_path) { cJSON_Delete(root); return -2; }
	memset(parent_path, 0, MAX_PATH_LENGTH);
	snprintf(parent_path, MAX_PATH_LENGTH, "%s%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name);

	cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
	cJSON_AddNumberToObject(root, "op", OP_CREATE);

	cJSON *pc = cJSON_CreateObject();
	cJSON *m2m_cnt = cJSON_CreateObject();
	cJSON_AddStringToObject(m2m_cnt, "rn", resourceNames.container.application);
	cJSON_AddItemToObject(pc, "m2m:cnt", m2m_cnt);
	cJSON_AddItemToObject(root, "pc", pc);

	cJSON_AddStringToObject(root, "rqi", requestIds.container.application);
	cJSON_AddStringToObject(root, "to", parent_path);
	cJSON_AddNumberToObject(root, "ty", TY_CONTAINER);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	free(parent_path);
	return ret;
}

int PlatformMessenger_Request_Create_Subscription_Application(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_sub_app", requestIds.subscription.application, sizeof(requestIds.subscription.application));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *notif_uri = (char *)malloc(MAX_PATH_LENGTH);
	if (!notif_uri) { cJSON_Delete(root); return -2; }
	memset(notif_uri, 0, MAX_PATH_LENGTH);
	snprintf(notif_uri, MAX_PATH_LENGTH, "%s/%s", deviceConfig.cse_id_info, deviceConfig.aeid_info);

	char *container_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!container_path) { free(notif_uri); cJSON_Delete(root); return -2; }
	memset(container_path, 0, MAX_PATH_LENGTH);
	snprintf(container_path, MAX_PATH_LENGTH, "%s%s/%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name, resourceNames.container.application);

	cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
	cJSON_AddNumberToObject(root, "op", OP_CREATE);

	cJSON *pc = cJSON_CreateObject();
	cJSON *m2m_sub = cJSON_CreateObject();
	cJSON_AddStringToObject(m2m_sub, "rn", resourceNames.subscription.application);

	cJSON *enc = cJSON_CreateObject();
	cJSON *net = cJSON_CreateArray();
	cJSON_AddItemToArray(net, cJSON_CreateNumber(NET_CREATE_DIRECT_CHILD));
	cJSON_AddItemToObject(enc, "net", net);
	cJSON_AddItemToObject(m2m_sub, "enc", enc);
	cJSON_AddStringToObject(m2m_sub, "nu", notif_uri);

	cJSON_AddNumberToObject(m2m_sub, "nct", 1);

	cJSON_AddItemToObject(pc, "m2m:sub", m2m_sub);
	cJSON_AddItemToObject(root, "pc", pc);

	cJSON_AddStringToObject(root, "rqi", requestIds.subscription.application);
	cJSON_AddStringToObject(root, "to", container_path);
	cJSON_AddNumberToObject(root, "ty", TY_SUBSCRIPTION);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	free(notif_uri);
	free(container_path);
	return ret;
}

int PlatformMessenger_Request_Get_Subscription_Application(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_sub_app_get", requestIds.subscription.application_retrieve, sizeof(requestIds.subscription.application_retrieve));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *sub_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!sub_path) { cJSON_Delete(root); return -2; }
	memset(sub_path, 0, MAX_PATH_LENGTH);
	snprintf(sub_path, MAX_PATH_LENGTH, "%s%s/%s/%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name, resourceNames.container.application, resourceNames.subscription.application);

	cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
	cJSON_AddNumberToObject(root, "op", OP_RETRIEVE);
	cJSON_AddStringToObject(root, "rqi", requestIds.subscription.application_retrieve);
	cJSON_AddStringToObject(root, "to", sub_path);
	cJSON_AddNumberToObject(root, "ty", TY_SUBSCRIPTION);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	free(sub_path);
	return ret;
}

int PlatformMessenger_Request_Create_Container_Telemetry(char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_cnt_tel", requestIds.container.telemetry, sizeof(requestIds.container.telemetry));

	cJSON *root = cJSON_CreateObject();
	if (!root) return -2;

	char *parent_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!parent_path) { cJSON_Delete(root); return -2; }
	memset(parent_path, 0, MAX_PATH_LENGTH);
	snprintf(parent_path, MAX_PATH_LENGTH, "%s%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name);

	cJSON_AddStringToObject(root, "fr", deviceConfig.aeid_info);
	cJSON_AddNumberToObject(root, "op", OP_CREATE);

	cJSON *pc = cJSON_CreateObject();
	cJSON *m2m_cnt = cJSON_CreateObject();
	cJSON_AddStringToObject(m2m_cnt, "rn", resourceNames.container.telemetry);
	cJSON_AddItemToObject(pc, "m2m:cnt", m2m_cnt);
	cJSON_AddItemToObject(root, "pc", pc);

	cJSON_AddStringToObject(root, "rqi", requestIds.container.telemetry);
	cJSON_AddStringToObject(root, "to", parent_path);
	cJSON_AddNumberToObject(root, "ty", TY_CONTAINER);

	cJSON *tkns = cJSON_CreateArray();
	cJSON_AddItemToArray(tkns, cJSON_CreateString(deviceConfig.device_Token));
	cJSON_AddItemToObject(root, "tkns", tkns);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	free(parent_path);
	return ret;
}

int PlatformMessenger_Send_Content_Instance_Telemetry(const char *strContent, const char *rqi,
													  char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	const char *effective_rqi = rqi;
	if (!effective_rqi || effective_rqi[0] == '\0') {
		refresh_request_id("rqi_dev_telemetry", requestIds.deviceTelemetry, sizeof(requestIds.deviceTelemetry));
		effective_rqi = requestIds.deviceTelemetry[0] ? requestIds.deviceTelemetry : requestIds.contentInstance;
	}

	char *container_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!container_path) return -2;
	memset(container_path, 0, MAX_PATH_LENGTH);
	snprintf(container_path, MAX_PATH_LENGTH, "%s%s/%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name, resourceNames.container.telemetry);
	int ret = build_content_instance_message(
		deviceConfig.aeid_info,
		effective_rqi,
		container_path,
		deviceConfig.device_Token,
		strContent,
		output,
		output_size);
	free(container_path);
	return ret;
}

int PlatformMessenger_Send_Content_Instance_Command(const char *strContent, char *output, size_t output_size)
{
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_cin", requestIds.contentInstance, sizeof(requestIds.contentInstance));

	char *container_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!container_path) return -2;
	memset(container_path, 0, MAX_PATH_LENGTH);
	snprintf(container_path, MAX_PATH_LENGTH, "%s%s/%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, deviceConfig.device_Name, resourceNames.container.application);
	int ret = build_content_instance_message(
		deviceConfig.aeid_info,
		requestIds.contentInstance,
		container_path,
		deviceConfig.device_Token,
		strContent,
		output,
		output_size);
	free(container_path);
	return ret;
}

int PlatformMessenger_Send_Status_Connected(char *output, size_t output_size)
{
	DeviceStatusRuntimeFields runtime_fields;
	BrandVoiceConfig temp = Get_Config();
	if (!output || output_size == 0) return -1;

	refresh_request_id("rqi_dev_status", requestIds.deviceStatus, sizeof(requestIds.deviceStatus));

	/* Allocate large temporaries on the heap to avoid MQTT task stack overflow */
	char *status_content = (char *)malloc(JSON_BUFFER_SIZE);
	if (!status_content) return -2;
	memset(status_content, 0, JSON_BUFFER_SIZE);

	DeviceStatusPayload payload = {0};
	PlatformMessenger_Fill_Runtime_DeviceStatusPayload(&payload, &runtime_fields, &temp);

	if (PlatformMessenger_Build_Data_DeviceStatus(&payload, true, true, status_content, JSON_BUFFER_SIZE) < 0) {
		strncpy(status_content, "{}", JSON_BUFFER_SIZE - 1);
	}

	char *container_path = (char *)malloc(MAX_PATH_LENGTH);
	if (!container_path) {
		free(status_content);
		return -3;
	}
	memset(container_path, 0, MAX_PATH_LENGTH);
	if(g_data_login.resetFactory != 1)
	{
		snprintf(container_path, MAX_PATH_LENGTH, "%s%s/%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, app_name, STATUS_CONTAINER_RN);
	}
	else
	{
		snprintf(container_path, MAX_PATH_LENGTH, "%s%s/%s/%s", deviceConfig.cse_id_info, deviceConfig.cse_name_info, g_data_login.appName, STATUS_CONTAINER_RN);
	}

	int ret = build_content_instance_message(
		deviceConfig.device_ID,
		requestIds.deviceStatus,
		container_path,
		deviceConfig.device_Token,
		status_content,
		output,
		output_size);

	free(status_content);
	free(container_path);
	return ret;
}

int PlatformMessenger_Build_ContentInstance_Envelope(const char *from, const char *requestId,
											 const char *to, const char *token,
											 const char *content,
											 char *output, size_t output_size)
{
	return build_content_instance_message(from, requestId, to, token, content, output, output_size);
}

int PlatformMessenger_Build_Command_Envelope(const CommandResponseMeta *meta,
										  const char *responseData,
										  char *output, size_t output_size)
{
	if (!meta || !output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddStringToObject(root, "commandId", safe_str(meta->commandId));
	cJSON_AddStringToObject(root, "name", safe_str(meta->name));
	cJSON_AddStringToObject(root, "commandType", safe_str(meta->commandType));
	cJSON_AddStringToObject(root, "recordId", safe_str(meta->recordId));
	cJSON_AddStringToObject(root, "status", "5");
	cJSON_AddStringToObject(root, "responseData", safe_str(responseData));

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

/* BE gui lenh playSpeaker xuong voi khoa "id" (muc 3, BE-Device Api doc),
 * nhung o chieu ACK nguoc lai spec doi thanh "requestId" - doi tai cho neu
 * co, khong dung ca hai khoa cung luc. */
static void prv_rename_id_to_request_id(cJSON *item)
{
	if (!item || !cJSON_IsObject(item)) {
		return;
	}

	cJSON *id_item = cJSON_DetachItemFromObjectCaseSensitive(item, "id");
	if (!id_item) {
		return;
	}

	if (!cJSON_HasObjectItem(item, "requestId")) {
		cJSON_AddItemToObject(item, "requestId", id_item);
	} else {
		cJSON_Delete(id_item);
	}
}

int PlatformMessenger_Build_ResponseData_PlaySpeaker(bool status, const char *errorCode,
										 const char *dataJson,
										 char *output, size_t output_size)
{
	if (!output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddStringToObject(root, "typeMessage", typeMessageControlRev);

	cJSON *dataMessage = cJSON_CreateObject();
	cJSON_AddItemToObject(root, "dataMessage", dataMessage);

	cJSON *properties = cJSON_CreateObject();
	cJSON_AddItemToObject(dataMessage, "properties", properties);
	cJSON_AddStringToObject(properties, "command", commandPlaySpeakerRev);
	cJSON_AddStringToObject(properties, "status", status ? "success" : "failed");

	/* Spec tra ve null khi khong co loi */
	if (errorCode && errorCode[0] && strcmp(errorCode, "0") != 0) {
		cJSON_AddStringToObject(properties, "errorCode", errorCode);
	} else {
		cJSON_AddNullToObject(properties, "errorCode");
	}

	/* Copy nguyen du lieu nhan duoc vao properties.data, chi doi rieng khoa
	 * "id" -> "requestId" cho dung chieu ACK cua spec. */
	cJSON *payload = (dataJson && dataJson[0]) ? cJSON_Parse(dataJson) : NULL;
	if (payload) {
		if (cJSON_IsArray(payload)) {
			cJSON *item = NULL;
			cJSON_ArrayForEach(item, payload) {
				prv_rename_id_to_request_id(item);
			}
		} else {
			prv_rename_id_to_request_id(payload);
		}
		cJSON_AddItemToObject(properties, "data", payload);
	} else {
		cJSON_AddNullToObject(properties, "data");
	}

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

int PlatformMessenger_Build_ResponseData_Commission(bool status, const char *errorCode,
									   unsigned long timestamp,
									   char *output, size_t output_size)
{
	if (!output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddNumberToObject(root, "timestamp", (double)timestamp);
	cJSON_AddStringToObject(root, "version", "1.0");
	cJSON_AddStringToObject(root, "typeMessage", "commission");

	cJSON *dataMessage = cJSON_CreateObject();
	cJSON_AddItemToObject(root, "dataMessage", dataMessage);

	cJSON *properties = cJSON_CreateObject();
	cJSON_AddItemToObject(dataMessage, "properties", properties);
	cJSON_AddStringToObject(properties, "command", commandRemovePaymentSpeakerRev);
	cJSON_AddStringToObject(properties, "status", status ? "success" : "failed");
	cJSON_AddStringToObject(properties, "errorCode", errorCode ? errorCode : "0");

	cJSON *data = cJSON_CreateObject();
	cJSON_AddItemToObject(properties, "data", data);
	cJSON_AddStringToObject(data, "status", status ? "success" : "failed");

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

int PlatformMessenger_Build_ResponseData_UpdateFirmwareOta(bool success, const char *errorCode,
									   unsigned long timestamp,
									   char *output, size_t output_size)
{
	if (!output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddNumberToObject(root, "timestamp", (double)timestamp);
	cJSON_AddStringToObject(root, "version", VERSION_FIRMWARE);
	cJSON_AddStringToObject(root, "typeMessage", typeMessageUpdateFirmwareRev);
	cJSON_AddStringToObject(root, "otaStatus", success ? "success" : "failed");
	if (errorCode && errorCode[0] && strcmp(errorCode, "0") != 0) {
		cJSON_AddStringToObject(root, "error", errorCode);
	} else {
		cJSON_AddNullToObject(root, "error");
	}

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

int PlatformMessenger_Build_Data_RemovePaymentSpeaker(char *output, size_t output_size)
{
	if (!output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddStringToObject(root, "requestID", "");
	cJSON_AddStringToObject(root, "status", "success");
	cJSON_AddStringToObject(root, "typeMessage", "commission");

	cJSON *dataMessage = cJSON_CreateObject();
	cJSON_AddItemToObject(root, "dataMessage", dataMessage);

	cJSON *properties = cJSON_CreateObject();
	cJSON_AddItemToObject(dataMessage, "properties", properties);
	cJSON_AddStringToObject(properties, "command", commandRemovePaymentSpeakerRev);

	cJSON *data = cJSON_CreateObject();
	cJSON_AddItemToObject(properties, "data", data);
	cJSON_AddStringToObject(data, "status", "success");

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

int PlatformMessenger_Build_Data_Request_Transaction_History(int numCount,
										 const char *transactionId,
										 char *output, size_t output_size)
{
	if (!output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	const char *record_id = (transactionId && transactionId[0]) ? transactionId : "boot_record";

	cJSON_AddStringToObject(root, "typeMessage", "getData");
	cJSON_AddStringToObject(root, "recordId", record_id);

	cJSON *dataMessage = cJSON_CreateObject();
	cJSON_AddItemToObject(root, "dataMessage", dataMessage);
	cJSON_AddStringToObject(dataMessage, "connectivityType",
							PlatformMessenger_Get_Active_Connectivity_Type());

	cJSON *properties = cJSON_CreateObject();
	cJSON_AddItemToObject(dataMessage, "properties", properties);
	cJSON_AddStringToObject(properties, "command", "transactionsHistory");

	cJSON *data = cJSON_CreateObject();
	cJSON_AddItemToObject(properties, "data", data);
	cJSON_AddNumberToObject(data, "numCount", numCount);
	if (transactionId && transactionId[0])
		cJSON_AddStringToObject(data, "transactionId", transactionId);
	else
		cJSON_AddNullToObject(data, "transactionId");

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

/**
 * @brief Build device status data payload
 * 
 * @param payload 
 * @param includeNetworkMode 
 * @param includeBrandVoice 
 * @param output 
 * @param output_size 
 * @return int 
 */
int PlatformMessenger_Build_Data_DeviceStatus(const DeviceStatusPayload *payload,
									 bool includeNetworkMode,
									 bool includeBrandVoice,
									 char *output, size_t output_size)
{
	if (!payload || !output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddStringToObject(root, "deviceId", safe_str(payload->deviceId));
	cJSON_AddStringToObject(root, "deviceName", safe_str(payload->deviceName));
	cJSON_AddStringToObject(root, "status", safe_str(payload->status));
	const char *sur_val = NULL;
	if (deviceConfig.ri_platform[0]) sur_val = deviceConfig.ri_platform;
	else if (deviceConfig.ri_application[0]) sur_val = deviceConfig.ri_application;
	json_add_string_or_null(root, "sur", sur_val);
	json_add_string_or_null(root, "resetFactory", payload->resetFactory);
	json_add_string_or_null(root, "macWifi", payload->macWifi);
	json_add_string_or_null(root, "uid", payload->uid);
	json_add_string_or_null(root, "wifiSsid", payload->wifiSsid);
	json_add_string_or_null(root, "ipLocal", payload->ipLocal);
	json_add_string_or_null(root, "firmwareVersion", VERSION_FIRMWARE);
	json_add_string_or_null(root, "voiceGeneralVersion", payload->voiceGeneralVersion);
	json_add_int_or_null(root, "volumeSpeaker", payload->volumeSpeaker);
	json_add_string_or_null(root, "cellularBrand", payload->cellularBrand);
	json_add_int_or_null(root, "batterPer", payload->batteryPercent);
	json_add_string_or_null(root, "batterLevel", payload->batteryLevel);
	json_add_int_or_null(root, "networkRssi", payload->networkRssi);
	if (includeNetworkMode)
		json_add_string_or_null(root, "networkMode", "0");
	cJSON_AddStringToObject(root, "Model", payload->model ? payload->model : "PaymentSpeaker01");
	json_add_string_or_null(root, "ModelDevice", MODEL_DEVICE);
	if (payload->buildTime > 0) {
		cJSON_AddNumberToObject(root, "buildTime", (double)payload->buildTime);
	} else {
		cJSON_AddNullToObject(root, "buildTime");
	}

	if (includeBrandVoice) {
		json_add_string_or_null(root, "brandName", payload->brandName);
		json_add_string_or_null(root, "voiceVersion", payload->voiceVersion);
	}

	cJSON *buzzerState = cJSON_CreateObject();
	cJSON_AddItemToObject(root, "buzzerState", buzzerState);
	json_add_int_or_null(buzzerState, "state", payload->buzzerState);
	json_add_int_or_null(buzzerState, "volume", payload->buzzerVolume);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

/**
 * @brief Build bao tin bao pin doi 5% - dung dung cau truc ben Vanstone
 * (BatteryChangeSendToBE -> sendDeviceStatusUpdate, typeMessage="updateData"),
 * KHONG dung chung voi bao trang thai day du (deviceTelemetry/deviceStatus).
 */
int PlatformMessenger_Build_Data_BatteryUpdate(int batteryPercent,
											   char *output, size_t output_size)
{
	if (!output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddStringToObject(root, "requestID", "");
	cJSON_AddStringToObject(root, "typeMessage", "updateData");

	cJSON *dataMessage = cJSON_CreateObject();
	cJSON_AddItemToObject(root, "dataMessage", dataMessage);

	cJSON *properties = cJSON_CreateObject();
	cJSON_AddItemToObject(dataMessage, "properties", properties);

	cJSON *data = cJSON_CreateObject();
	cJSON_AddItemToObject(properties, "data", data);

	cJSON_AddStringToObject(data, "uid", safe_str(app_device_sn()));

	cJSON *battery = cJSON_CreateObject();
	cJSON_AddItemToObject(data, "battery", battery);
	cJSON_AddNumberToObject(battery, "value", batteryPercent);
	cJSON_AddStringToObject(battery, "level",
							 (batteryPercent >= 0 && batteryPercent <= 15) ? "low" : "high");

	cJSON *volumer = cJSON_CreateObject();
	cJSON_AddItemToObject(data, "volumer", volumer);
	cJSON_AddNumberToObject(volumer, "value", volume_get());

	wifi_ap_record_t ap = {0};
	bool has_ap = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);

	cJSON *networkInfor = cJSON_CreateObject();
	cJSON_AddItemToObject(data, "networkInfor", networkInfor);
	cJSON_AddStringToObject(networkInfor, "cellularBrand", "");
	cJSON_AddStringToObject(networkInfor, "wifiName", has_ap ? (const char *)ap.ssid : "");
	cJSON_AddNumberToObject(networkInfor, "rssi", has_ap ? ap.rssi : -1);

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

/**
 * @brief function to build platform ACK response for incoming request, can be used for both platform and application level requests depending on the rqi provided
 *
 * @param incomingRqi
 * @param output
 * @param output_size
 * @return int
 */
int PlatformMessenger_Build_Response_To_Platform_Ack(const char *incomingRqi,
											 char *output, size_t output_size)
{
	if (!output || output_size == 0)
		return -1;

	cJSON *root = cJSON_CreateObject();
	if (!root)
		return -2;

	cJSON_AddNumberToObject(root, "rsc", 2000);
	cJSON_AddStringToObject(root, "rqi", (incomingRqi && incomingRqi[0]) ? incomingRqi : requestIds.aeid);

	char from[MAX_STRING_LENGTH + 2] = {0};
	snprintf(from, sizeof(from), "/%s", safe_str(deviceConfig.aeid_info));
	cJSON_AddStringToObject(root, "fr", from);
	cJSON_AddStringToObject(root, "to", safe_str(deviceConfig.cse_id_info));

	int ret = json_to_string(root, output, output_size);
	cJSON_Delete(root);
	return ret;
}

/* --- Subscription RI helpers --- */
int PlatformMessenger_Store_RI_Platform(const char *ri)
{
	return store_config_string(deviceConfig.ri_platform, ri, "ri_platform");
}

int PlatformMessenger_Store_RI_Application(const char *ri)
{
	return store_config_string(deviceConfig.ri_application, ri, "ri_application");
}

bool PlatformMessenger_Sur_Matches(const char *sur)
{
	return matches_non_empty(deviceConfig.ri_platform, sur)
		|| matches_non_empty(deviceConfig.ri_application, sur);
}

int PlatformMessenger_Handle_Subscription_Response(cJSON *m2m_sub, bool isPlatform)
{
	if (!m2m_sub) return -1;
	cJSON *ri = cJSON_GetObjectItem(m2m_sub, "ri");
	const char *ri_value = json_string_value(ri);
	if (!ri || !cJSON_IsString(ri) || !ri_value) return -2;

	return isPlatform
		? PlatformMessenger_Store_RI_Platform(ri_value)
		: PlatformMessenger_Store_RI_Application(ri_value);
}

int PlatformMessenger_Store_Last_Rqi(const char *rqi)
{
	return store_config_string(deviceConfig.last_rqi_sur, rqi, "last_rqi_sur");
}

