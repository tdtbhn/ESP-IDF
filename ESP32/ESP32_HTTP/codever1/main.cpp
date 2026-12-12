/**
 * @file main.cpp
 * @brief OneIoT Platform - Complete MQTT Flow using pure C library with cJSON
 * @details Follows test_ping_server.py and ONEIOT_MQTT_FLOW.md specification
 *
 * FLOW STEPS:
 * 1. Connect to WiFi
 * 2. Connect to MQTT Broker (username=device_ID, password=access_token)
 * 3. Create Application Entity (AE) - Get AEID
 * 4. Create Platform Container (cnt_config_platform)
 * 5. Create Application Container (cnt_config_application)
 * 6. Create Platform Subscription
 * 7. Create Application Subscription
 * 8. Send Telemetry Data periodically
 */

#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>

// Include C library headers
extern "C"
{
#include <message_json.h>
#include <handler_mqtt.h>
}

#define WIFI_SSID "thang"
#define WIFI_PASSWORD "11122004"

// OneIoT Platform Configuration (from config.txt)
#define DEVICE_ID "S2c5c5f7b-1c64-4f41-9e37-26a8df9850ab"
#define DEVICE_NAME "AQITEST"
#define ACCESS_TOKEN "eyJhbGciOiJIUzI1NiJ9.eyJqdGkiOiJ0ay04MTEyZDI0Yi02ZjMwLTQzZTEtYmFmNy04NDY4NWUwZmJjNjMiLCJleHAiOjE3OTA2NDUxMTR9.DNAOppTrmY_pxNzZyv9F3XCqGl2Wgaew-X30lfiVrB8"
#define BROKER_HOST "oneiot.com.vn"
#define BROKER_PORT 2007

// CSE Information
#define CSE_ID "/in-cse"
#define CSE_NAME "/in-name"

// Container Names
#define CNT_PLATFORM "cnt_config_platform"
#define CNT_APPLICATION "cnt_config_application"

// Subscription Names
#define SUB_PLATFORM "sub_platform"
#define SUB_APPLICATION "sub_application"

// ==================== GLOBALS ====================
WiFiClient espClient;
PubSubClient mqttClient(espClient);

enum FlowState
{
  STATE_INIT,
  STATE_WIFI_CONNECTING,
  STATE_MQTT_CONNECTING,
  STATE_CREATE_AE,
  STATE_WAIT_AE_RESPONSE,
  STATE_RETRIEVE_AE,
  STATE_WAIT_AE_RETRIEVE_RESPONSE,
  STATE_CREATE_CNT_PLATFORM,
  STATE_WAIT_CNT_PLATFORM,
  STATE_CREATE_CNT_APPLICATION,
  STATE_WAIT_CNT_APPLICATION,
  STATE_CREATE_SUB_PLATFORM,
  STATE_WAIT_SUB_PLATFORM,
  STATE_CREATE_SUB_APPLICATION,
  STATE_WAIT_SUB_APPLICATION,
  STATE_READY,
  STATE_RUNNING
};

FlowState currentState = STATE_INIT;
String currentAEID = "";
String topic_pub = "";
String topic_sub = "";
String topic_pub_with_aeid = "";
String topic_sub_with_aeid = "";
String topic_notif = "";

unsigned long lastActionTime = 0;
unsigned long lastTelemetryTime = 0;
const unsigned long ACTION_TIMEOUT = 5000;
const unsigned long TELEMETRY_INTERVAL = 10000;
int telemetryCount = 0;
bool waitingForResponse = false;

// ==================== PLATFORM IMPLEMENTATION ====================
extern "C"
{
  uint32_t Platform_Get_Millis(void)
  {
    return millis();
  }
}

// Generate request ID using C library
String generateRqi(const char *prefix)
{
  char buffer[MAX_STRING_LENGTH];
  PlatformMessenger_Generate_Request_ID(prefix, buffer, sizeof(buffer));
  return String(buffer);
}

// ==================== MQTT CALLBACK ====================
void mqttCallback(char *topic, byte *payload, unsigned int length)
{
  char jsonBuffer[2048];
  if (length >= sizeof(jsonBuffer))
  {
    Serial.println("[ERROR] Payload too large!");
    return;
  }

  memcpy(jsonBuffer, payload, length);
  jsonBuffer[length] = '\0';

  Serial.printf("RECEIVED on: %s\n", topic);
  Serial.println(jsonBuffer);
  Serial.println();

  // Decode response using C library
  DecodedResponse response;
  DecodedResponse_Init(&response);

  int result = MQTTMessageHandler_Decode_Response(jsonBuffer, &response);

  if (result == 0)
  {
    Serial.printf("Response Code: %d\n", response.rsc);
    Serial.printf("Request ID: %s\n", response.rqi);
    Serial.printf("Success: %s\n", response.isSuccess ? "YES" : "NO");

    // Handle CONFLICT (4105)
    if (response.rsc == 4105)
    {
      Serial.println("Resource already exists (4105 CONFLICT)");

      if (currentState == STATE_WAIT_AE_RESPONSE)
      {
        Serial.println("AE exists. Retrieving AEID...");

        // Send RETRIEVE request immediately
        char retrievePayload[JSON_BUFFER_SIZE];
        String rqi = generateRqi("req_get_aeid");
        strncpy(requestIds.aeid, rqi.c_str(), MAX_STRING_LENGTH - 1);

        int result = PlatformMessenger_Request_Retrieve_AEID(retrievePayload, sizeof(retrievePayload));
        if (result == 0)
        {
          Serial.println("Sending RETRIEVE AEID:");
          Serial.println(retrievePayload);
          mqttClient.publish(topic_pub.c_str(), retrievePayload);
          // Stay in WAIT_AE_RESPONSE state to receive AEID
        }
        waitingForResponse = false;
        return;
      }
      else
      {
        // Continue to next step
        if (currentState == STATE_WAIT_CNT_PLATFORM)
        {
          currentState = STATE_CREATE_CNT_APPLICATION;
        }
        else if (currentState == STATE_WAIT_CNT_APPLICATION)
        {
          currentState = STATE_CREATE_SUB_PLATFORM;
        }
        else if (currentState == STATE_WAIT_SUB_PLATFORM)
        {
          currentState = STATE_CREATE_SUB_APPLICATION;
        }
        else if (currentState == STATE_WAIT_SUB_APPLICATION)
        {
          currentState = STATE_READY;
        }
      }
      waitingForResponse = false;
      return;
    }

    if (!response.isSuccess)
    {
      Serial.printf("Error: %s\n", response.errorMsg);
      waitingForResponse = false;
      return;
    }

    Serial.println("Success!");

    // Extract AEID
    if (strlen(response.aeid) > 0)
    {
      currentAEID = String(response.aeid);
      Serial.printf("AEID: %s\n", currentAEID.c_str());

      // Update device config with AEID
      PlatformMessenger_Update_AEID(currentAEID.c_str());

      // Update topics
      topic_pub_with_aeid = "/oneM2M/req/" + currentAEID + CSE_ID + "/json";
      topic_sub_with_aeid = "/oneM2M/resp/" + currentAEID + CSE_ID + "/json";
      topic_notif = "/oneM2M/req" + String(CSE_ID) + "/" + currentAEID + "/json";

      Serial.println("Updated topics:");
      Serial.printf("  Pub: %s\n", topic_pub_with_aeid.c_str());
      Serial.printf("  Sub: %s\n", topic_sub_with_aeid.c_str());

      mqttClient.subscribe(topic_sub_with_aeid.c_str());
      mqttClient.subscribe(topic_notif.c_str());
      Serial.println("Subscribed to AEID topics");
    }

    // State transitions
    switch (currentState)
    {
    case STATE_WAIT_AE_RESPONSE:
      if (strlen(response.aeid) > 0)
      {
        Serial.println("\nAE Created!");
        currentState = STATE_CREATE_CNT_PLATFORM;
      }
      break;
    case STATE_WAIT_CNT_PLATFORM:
      Serial.println("\nPlatform Container Created!");
      currentState = STATE_CREATE_CNT_APPLICATION;
      break;
    case STATE_WAIT_CNT_APPLICATION:
      Serial.println("\nApplication Container Created!");
      currentState = STATE_CREATE_SUB_PLATFORM;
      break;
    case STATE_WAIT_SUB_PLATFORM:
      Serial.println("\n Platform Subscription Created!");
      currentState = STATE_CREATE_SUB_APPLICATION;
      break;
    case STATE_WAIT_SUB_APPLICATION:
      Serial.println("\n Application Subscription Created!");
      Serial.println("\n READY TO SEND TELEMETRY!");
      currentState = STATE_READY;
      break;
    case STATE_RUNNING:
      Serial.println(" Telemetry acknowledged");
      break;
    default:
      break;
    }

    waitingForResponse = false;
  }
  else
  {
    Serial.printf("[ERROR] Decode failed: %d\n", result);
  }
}

// ==================== CONNECTION ====================
void connectWiFi()
{

  Serial.println("STEP 1: Connecting to WiFi");

  Serial.printf("SSID: %s\n", WIFI_SSID);

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20)
  {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED)
  {
    Serial.println("\n WiFi connected!");
    Serial.printf("IP: %s\n", WiFi.localIP().toString().c_str());
    currentState = STATE_MQTT_CONNECTING;
  }
  else
  {
    Serial.println("\nWiFi failed!");
    delay(5000);
    ESP.restart();
  }
}

void connectMQTT()
{

  Serial.println("STEP 2: Connecting to MQTT");

  Serial.printf("Broker: %s:%d\n", BROKER_HOST, BROKER_PORT);
  Serial.printf("Auth: username=%s\n", DEVICE_ID);

  mqttClient.setServer(BROKER_HOST, BROKER_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(2048);

  if (mqttClient.connect(DEVICE_ID, DEVICE_ID, ACCESS_TOKEN))
  {
    Serial.println(" MQTT Connected!");

    mqttClient.subscribe(topic_sub.c_str());
    Serial.printf(" Subscribed: %s\n", topic_sub.c_str());

    currentState = STATE_CREATE_AE;
    delay(1000);
  }
  else
  {
    Serial.printf("MQTT failed, state: %d\n", mqttClient.state());
    delay(5000);
  }
}

// ==================== FLOW STEPS ====================
void step3_CreateAE()
{

  Serial.println("STEP 3: Creating AE");

  // Generate and set request ID
  String rqi = generateRqi("req_aeid");
  strncpy(requestIds.aeid, rqi.c_str(), MAX_STRING_LENGTH - 1);

  char payload[JSON_BUFFER_SIZE];
  int result = PlatformMessenger_Request_Create_AEID(payload, sizeof(payload));

  if (result == 0)
  {
    Serial.println("Sending CREATE AE:");
    Serial.println(payload);

    mqttClient.publish(topic_pub.c_str(), payload);

    currentState = STATE_WAIT_AE_RESPONSE;
    waitingForResponse = true;
    lastActionTime = millis();
  }
  else
  {
    Serial.printf("Failed to create AE payload: %d\n", result);
  }
}

void step4_CreatePlatformContainer()
{

  Serial.println("STEP 4: Creating Platform Container");

  // Generate and set request ID
  String rqi = generateRqi("req_cnt_platform");
  strncpy(requestIds.container.platform, rqi.c_str(), MAX_STRING_LENGTH - 1);

  char payload[JSON_BUFFER_SIZE];
  int result = PlatformMessenger_Request_Create_Container_Platform(payload, sizeof(payload));

  if (result == 0)
  {
    Serial.println("Sending:");
    Serial.println(payload);

    const char *pub_topic = currentAEID.length() > 0 ? topic_pub_with_aeid.c_str() : topic_pub.c_str();
    mqttClient.publish(pub_topic, payload);

    currentState = STATE_WAIT_CNT_PLATFORM;
    waitingForResponse = true;
    lastActionTime = millis();
  }
  else
  {
    Serial.printf("Failed: %d\n", result);
  }
}

void step5_CreateApplicationContainer()
{

  Serial.println("STEP 5: Creating Application Container");

  // Generate and set request ID
  String rqi = generateRqi("req_cnt_app");
  strncpy(requestIds.container.application, rqi.c_str(), MAX_STRING_LENGTH - 1);

  char payload[JSON_BUFFER_SIZE];
  int result = PlatformMessenger_Request_Create_Container_Application(payload, sizeof(payload));

  if (result == 0)
  {
    Serial.println("Sending:");
    Serial.println(payload);

    mqttClient.publish(topic_pub_with_aeid.c_str(), payload);

    currentState = STATE_WAIT_CNT_APPLICATION;
    waitingForResponse = true;
    lastActionTime = millis();
  }
  else
  {
    Serial.printf("Failed: %d\n", result);
  }
}

void step6_CreatePlatformSubscription()
{

  Serial.println("STEP 6: Creating Platform Subscription");

  // Generate and set request ID
  String rqi = generateRqi("req_sub_platform");
  strncpy(requestIds.subscription.platform, rqi.c_str(), MAX_STRING_LENGTH - 1);

  char payload[JSON_BUFFER_SIZE];
  int result = PlatformMessenger_Request_Create_Subscription_Platform(payload, sizeof(payload));

  if (result == 0)
  {
    Serial.println("Sending:");
    Serial.println(payload);

    mqttClient.publish(topic_pub_with_aeid.c_str(), payload);

    currentState = STATE_WAIT_SUB_PLATFORM;
    waitingForResponse = true;
    lastActionTime = millis();
  }
  else
  {
    Serial.printf("Failed: %d\n", result);
  }
}

void step7_CreateApplicationSubscription()
{

  Serial.println("STEP 7: Creating Application Subscription");

  // Generate and set request ID
  String rqi = generateRqi("req_sub_app");
  strncpy(requestIds.subscription.application, rqi.c_str(), MAX_STRING_LENGTH - 1);

  char payload[JSON_BUFFER_SIZE];
  int result = PlatformMessenger_Request_Create_Subscription_Application(payload, sizeof(payload));

  if (result == 0)
  {
    Serial.println("Sending:");
    Serial.println(payload);

    mqttClient.publish(topic_pub_with_aeid.c_str(), payload);

    currentState = STATE_WAIT_SUB_APPLICATION;
    waitingForResponse = true;
    lastActionTime = millis();
  }
  else
  {
    Serial.printf("Failed: %d\n", result);
  }
}

void step8_SendTelemetry()
{
  if (millis() - lastTelemetryTime < TELEMETRY_INTERVAL)
  {
    return;
  }

  Serial.printf("STEP 8: Telemetry #%d\n", ++telemetryCount);

  // Generate sensor data
  float temp = 15.0 + random(0, 200) / 10.0;
  float humid = 40.0 + random(0, 400) / 10.0;
  float pm25 = random(5, 150);
  float pm10 = random(10, 200);
  int aqi = random(50, 200);
  float battery = 60.0 + random(0, 400) / 10.0;
  int signal = random(-80, -40);

  Serial.println("Sensor Data:");
  Serial.printf("  Temp: %.2f°C, Humidity: %.2f%%\n", temp, humid);
  Serial.printf("  PM2.5: %.2f, PM10: %.2f, AQI: %d\n", pm25, pm10, aqi);

  // Create telemetry JSON string
  char telemetryData[512];
  snprintf(telemetryData, sizeof(telemetryData),
           "{\"temperature\":%.2f,\"humidity\":%.2f,\"pm25\":%.2f,"
           "\"pm10\":%.2f,\"aqi\":%d,\"battery\":%.1f,"
           "\"signal\":%d,\"timestamp\":%lu}",
           temp, humid, pm25, pm10, aqi, battery, signal, millis());

  char payload[JSON_BUFFER_SIZE];
  char rqi[64];
  snprintf(rqi, sizeof(rqi), "telemetry_%lu", millis());

  int result = PlatformMessenger_Send_Content_Instance_Telemetry(
      telemetryData, rqi, payload, sizeof(payload));

  if (result == 0)
  {
    Serial.println("\nSending telemetry:");
    Serial.println(payload);

    mqttClient.publish(topic_pub_with_aeid.c_str(), payload);
    Serial.println(" Sent!");
  }
  else
  {
    Serial.printf("Failed: %d\n", result);
  }

  lastTelemetryTime = millis();
}

// ==================== SETUP & LOOP ====================
void setup()
{
  Serial.begin(115200);
  delay(1000);

  Serial.println("OneIoT Platform - ESP32 Agent (C + cJSON)");

  // Initialize C library
  PlatformMessenger_Init();

  // Configure device
  PlatformMessenger_Set_Device_Config(
      DEVICE_ID,
      DEVICE_NAME,
      ACCESS_TOKEN,
      CSE_ID,
      CSE_NAME);

  // Set resource names
  strncpy(resourceNames.container.platform, CNT_PLATFORM, MAX_STRING_LENGTH - 1);
  strncpy(resourceNames.container.application, CNT_APPLICATION, MAX_STRING_LENGTH - 1);

  Serial.println("\n[CONFIG] Device:");
  Serial.printf("  ID: %s\n", DEVICE_ID);
  Serial.printf("  Name: %s\n", DEVICE_NAME);

  // Build initial topics
  topic_pub = "/oneM2M/req/" + String(DEVICE_ID) + CSE_ID + "/json";
  topic_sub = "/oneM2M/resp/" + String(DEVICE_ID) + CSE_ID + "/json";

  Serial.println("\n[MQTT] Topics:");
  Serial.printf("  Pub: %s\n", topic_pub.c_str());
  Serial.printf("  Sub: %s\n", topic_sub.c_str());

  currentState = STATE_WIFI_CONNECTING;
}

void loop()
{
  // Check WiFi
  if (WiFi.status() != WL_CONNECTED)
  {
    Serial.println("WiFi lost. Reconnecting...");
    connectWiFi();
    return;
  }

  // Check MQTT
  if (!mqttClient.connected())
  {
    if (currentState >= STATE_MQTT_CONNECTING)
    {
      Serial.println("MQTT lost. Reconnecting...");
      connectMQTT();
    }
    return;
  }

  mqttClient.loop();

  // Timeout check
  if (waitingForResponse && (millis() - lastActionTime > ACTION_TIMEOUT))
  {
    Serial.println("\nTimeout! Retrying...");
    waitingForResponse = false;

    switch (currentState)
    {
    case STATE_WAIT_AE_RESPONSE:
      currentState = STATE_CREATE_AE;
      break;
    case STATE_WAIT_CNT_PLATFORM:
      currentState = STATE_CREATE_CNT_PLATFORM;
      break;
    case STATE_WAIT_CNT_APPLICATION:
      currentState = STATE_CREATE_CNT_APPLICATION;
      break;
    case STATE_WAIT_SUB_PLATFORM:
      currentState = STATE_CREATE_SUB_PLATFORM;
      break;
    case STATE_WAIT_SUB_APPLICATION:
      currentState = STATE_CREATE_SUB_APPLICATION;
      break;
    default:
      break;
    }
  }

  // State machine
  if (!waitingForResponse)
  {
    switch (currentState)
    {
    case STATE_WIFI_CONNECTING:
      connectWiFi();
      break;
    case STATE_MQTT_CONNECTING:
      connectMQTT();
      break;
    case STATE_CREATE_AE:
      step3_CreateAE();
      delay(1000);
      break;
    case STATE_CREATE_CNT_PLATFORM:
      step4_CreatePlatformContainer();
      delay(1000);
      break;
    case STATE_CREATE_CNT_APPLICATION:
      step5_CreateApplicationContainer();
      delay(1000);
      break;
    case STATE_CREATE_SUB_PLATFORM:
      step6_CreatePlatformSubscription();
      delay(1000);
      break;
    case STATE_CREATE_SUB_APPLICATION:
      step7_CreateApplicationSubscription();
      delay(1000);
      break;
    case STATE_READY:

      Serial.println("INITIALIZATION COMPLETE!");
      Serial.println("Starting telemetry...");

      currentState = STATE_RUNNING;
      lastTelemetryTime = millis();
      break;
    case STATE_RUNNING:
      step8_SendTelemetry();
      break;
    default:
      break;
    }
  }

  delay(100);
}
