#include "lib_mqtt.h"

MQTTClient *MQTTClient::instance = nullptr;

/**
 * @brief Construct a new MQTTClient::MQTTClient object
 *
 * @param cfg
 */
MQTTClient::MQTTClient(const MQTT_Config &cfg)
    : client(espClient), message(""), config(cfg), useBackupBroker(false)
{
    instance = this;
}

/**
 * @brief Connect to WiFi
 *
 * @param timeoutMs
 */
void MQTTClient::WiFi_Connect(unsigned long timeoutMs)
{
    WiFi.begin(config.wifi_ssid.c_str(), config.wifi_password.c_str());
    unsigned long startAttempt = millis();

    // Wait for connection, but call ledDebug.update() frequently so LED patterns run
    unsigned long lastPrint = 0;
    while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < timeoutMs)
    {

        // Print connection attempt every 1 second to avoid flooding serial
        if (millis() - lastPrint >= 1000)
        {
            lastPrint = millis();
            Serial.println("[WIFI] Connecting to WiFi...");
        }
    }

    if (WiFi.status() == WL_CONNECTED)
    {
        Serial.println("[WIFI] Connected to WiFi");
        Serial.print("[WIFI] IP Address: ");
        Serial.println(WiFi.localIP());
    }
    else
    {
        Serial.println("[WIFI] WiFi connection failed (timeout).");
    }
}

/**
 * @brief Callback function for MQTT messages
 *
 * @param topic
 * @param payload
 * @param length
 */
void MQTTClient::callback(char *topic, byte *payload, unsigned int length)
{
    if (instance)
    {
        instance->message = "";
        for (unsigned int i = 0; i < length; i++)
        {
            instance->message += (char)payload[i];
        }
        // Serial.printf("[MQTT CALLBACK] Message arrived [%s]: %s\n", topic, instance->message.c_str());
    }
}

/**
 * @brief Connect to MQTT broker
 *
 */
void MQTTClient::MQTT_Connect()
{
    client.setServer(config.server.c_str(), config.port);
    client.setCallback(MQTTClient::callback);
    client.setKeepAlive(60);
    client.setBufferSize(1536);

    int attempt = 0;
    const int MAX_PRIMARY_ATTEMPTS = 3;
    bool useBackupBroker = false;

    while (!client.connected())
    {
        String client_id = "esp32-client-" + String(WiFi.macAddress());
        if (attempt >= MAX_PRIMARY_ATTEMPTS && !useBackupBroker)
        {
            useBackupBroker = true;
            client.setServer("test.mosquitto.org", 1883);
            Serial.println("[MQTT SETUP] Falling back to backup broker: test.mosquitto.org");
            attempt = 0;
        }

        String broker_name = useBackupBroker ? "backup (test.mosquitto.org)" : config.server;
        Serial.printf("[MQTT SETUP] Connecting to broker: %s [attempt %d]\n", broker_name.c_str(), attempt + 1);

        // IMPORTANT: Authenticate with username=device_id, password=access_token
        bool connected = false;
        if (useBackupBroker)
        {
            connected = client.connect(client_id.c_str());
        }
        else
        {
            Serial.printf("[MQTT AUTH] Username: %s\n", config.device_id.c_str());
            Serial.printf("[MQTT AUTH] Password: %s...\n", config.access_token.substring(0, 30).c_str());
            connected = client.connect(client_id.c_str(),
                                       config.device_id.c_str(),     // username
                                       config.access_token.c_str()); // password
        }

        if (connected)
        {
            Serial.printf("[MQTT SETUP] Connected to broker: %s\n", broker_name.c_str());
            client.subscribe(config.topic_sub.c_str());
            Serial.printf("[MQTT] Subscribed to: %s\n", config.topic_sub.c_str());
        }
        else
        {
            Serial.printf("[MQTT SETUP] Failed, state: %d - retrying...\n", client.state());
            attempt++;
            delay(2000);
        }
    }
}

/**
 * @brief Reconnect to MQTT broker
 *
 */
void MQTTClient::MQTT_Reconnect()
{
    if (!client.connected())
    {
        Serial.println("[MQTT] Attempting reconnection...");
        String client_id = "esp32-client-" + String(WiFi.macAddress());

        // Reconnect with authentication
        if (client.connect(client_id.c_str(),
                           config.device_id.c_str(),     // username
                           config.access_token.c_str())) // password
        {
            Serial.println("[MQTT] Reconnected successfully");
            client.subscribe(config.topic_sub.c_str());
            Serial.printf("[MQTT] Subscribed to: %s\n", config.topic_sub.c_str());
        }
        else
        {
            Serial.printf("[MQTT] Reconnect failed, state: %d\n", client.state());
            delay(5000);
        }
    }
}

/**
 * @brief Publish MQTT message
 *
 * @param topic
 * @param msg
 */
void MQTTClient::MQTT_Publish(const char *topic, const char *msg)
{
    client.publish(topic, msg);
}

/**
 * @brief function to get the last received MQTT message
 *
 * @return String
 */
String MQTTClient::Get_Message()
{
    String temp = message;
    message = "";
    return temp;
}

/**
 * @brief Loop function to maintain MQTT connection
 *
 */
void MQTTClient::Loop()
{
    client.loop();
}

/**
 * @brief Send a tracked request with logging
 *
 * @param stepName Description of the step for logging
 * @param payload JSON payload to send
 * @param rqi Request identifier for tracking
 */
void MQTTClient::Send_Tracked_Request(const char *stepName, const String &payload, const String &rqi)
{
    Serial.print("[SEND] ");
    Serial.println(stepName);

    MQTT_Publish(config.topic_pub.c_str(), payload.c_str());

    tracker.startTracking(rqi);
}

/**
 * @brief Get reference to request tracker
 *
 * @return RequestTracker&
 */
RequestTracker &MQTTClient::Get_Tracker()
{
    return tracker;
}

/**
 * @brief Update MQTT topics after receiving AEID
 * @details After AE creation, topics must switch from device_ID to AEID
 *          According to OneIoT flow:
 *          BEFORE: /oneM2M/req/{device_ID}/in-cse/json
 *          AFTER:  /oneM2M/req/{AEID}/in-cse/json
 *
 * @param aeid The AEID received from platform
 */
void MQTTClient::Update_Topics_With_AEID(const String &aeid)
{
    // Extract CSE ID from current topic (e.g., "/in-cse" from topic)
    String cse_id = "/in-cse";

    // Build new topics with AEID
    config.topic_pub = "/oneM2M/req/" + aeid + cse_id + "/json";
    config.topic_sub = "/oneM2M/resp/" + aeid + cse_id + "/json";

    // Subscribe to new response topic
    client.subscribe(config.topic_sub.c_str());

    // Also subscribe to notification topic (req from CSE to AEID)
    String notif_topic = "/oneM2M/req" + cse_id + "/" + aeid + "/json";
    client.subscribe(notif_topic.c_str());

    Serial.println("[MQTT] Topics updated with AEID:");
    Serial.printf("  Publish:  %s\n", config.topic_pub.c_str());
    Serial.printf("  Subscribe: %s\n", config.topic_sub.c_str());
    Serial.printf("  Notification: %s\n", notif_topic.c_str());
}
