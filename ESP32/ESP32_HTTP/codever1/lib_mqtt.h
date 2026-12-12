#ifndef __MQTT_H__
#define __MQTT_H__

#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <WiFiClient.h>
#include "message_json.h"

// ================== CONFIG ==================
struct MQTT_Config
{
    String wifi_ssid;
    String wifi_password;
    String topic_sub;
    String topic_pub;
    String server;
    uint16_t port;
    String device_id;    // Added for MQTT authentication
    String access_token; // Added for MQTT authentication
};

// ================== REQUEST TRACKING ==================
struct RequestTracker
{
    bool waitingForResponse;
    String currentRqi;
    unsigned long lastRequestTime;
    const unsigned long RESPONSE_TIMEOUT = 5000; // 5 seconds

    RequestTracker() : waitingForResponse(false), lastRequestTime(0) {}

    void startTracking(const String &rqi)
    {
        waitingForResponse = true;
        currentRqi = rqi;
        lastRequestTime = millis();
    }

    void stopTracking()
    {
        waitingForResponse = false;
    }

    bool isTimeout() const
    {
        return waitingForResponse && (millis() - lastRequestTime > RESPONSE_TIMEOUT);
    }

    bool isWaiting() const
    {
        return waitingForResponse && !isTimeout();
    }
};

// ================== CLIENT ==================
class MQTTClient
{
public:
    MQTTClient(const MQTT_Config &cfg);
    void WiFi_Connect(unsigned long timeoutMs = 15000);
    void MQTT_Connect();
    void MQTT_Reconnect();
    void MQTT_Publish(const char *topic, const char *message);
    String Get_Message();
    void Loop();

    // ================== REQUEST TRACKING ==================
    void Send_Tracked_Request(const char *stepName, const String &payload, const String &rqi);
    RequestTracker &Get_Tracker();

    // ================== TOPIC MANAGEMENT ==================
    void Update_Topics_With_AEID(const String &aeid);
    String Get_Topic_Pub() const { return config.topic_pub; }
    String Get_Topic_Sub() const { return config.topic_sub; }

private:
    WiFiClient espClient;
    PubSubClient client;
    String message;
    MQTT_Config config;
    bool useBackupBroker;
    RequestTracker tracker;
    static void callback(char *topic, byte *payload, unsigned int length);
    static MQTTClient *instance;
};

#endif
