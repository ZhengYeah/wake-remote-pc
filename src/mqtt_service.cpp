#include "mqtt_service.h"

#include <ArduinoJson.h>
#include <ArduinoMqttClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <atomic>
#include <ctime>

namespace wakepc {
namespace {
enum class State { Disabled, WaitingWifi, WaitingClock, Connecting, Online, Backoff, Stopped, Failed };
std::atomic<State> state{State::Disabled};
std::atomic<bool> connected{false};
std::atomic<int> errorCode{0};
std::atomic<bool> stopping{false};
const Config* settings = nullptr;  // Immutable after setup; saving restarts the device.
std::string clientId;
QueueHandle_t wakeRequests = nullptr;
QueueHandle_t wakeResults = nullptr;

bool publish(MqttClient& client, Client& transport, const std::string& topic,
             const char* value, bool retained) {
  const size_t length = strlen(value);
  if (client.beginMessage(topic.c_str(), static_cast<unsigned long>(length), retained, 0) &&
      client.print(value) == length && client.endMessage() == 1) return true;
  // A short streaming write leaves the MQTT packet incomplete. Abort TCP
  // directly: even an MQTT DISCONNECT header would be interpreted as payload.
  transport.stop();
  return false;
}

void publishResult(MqttClient& client, Client& transport, const std::string& topic,
                   const WakeResult& result) {
  StaticJsonDocument<512> document;
  document["ok"] = result.ok;
  document["code"] = result.code;
  document["message"] = result.message;
  char payload[512];
  serializeJson(document, payload, sizeof(payload));
  publish(client, transport, topic, payload, false);
}

void reject(MqttClient& client, Client& transport, const std::string& resultTopic,
            const char* code, const char* message) {
  WakeResult result{};
  setWakeResult(result, false, code, message);
  publishResult(client, transport, resultTopic, result);
}

void mqttTask(void*) {
  WiFiClient plain;
  WiFiClientSecure secure;
  if (settings->mqttTls) {
    // The persistent Config outlives this client and its CA pointer.
    secure.setCACert(settings->mqttCa.c_str());
    secure.setHandshakeTimeout(8);
  }
  Client& transport = settings->mqttTls ? static_cast<Client&>(secure) : static_cast<Client&>(plain);
  MqttClient client(transport);
  client.setId(clientId.c_str());
  if (!settings->mqttUsername.empty()) {
    client.setUsernamePassword(settings->mqttUsername.c_str(), settings->mqttPassword.c_str());
  }
  client.setCleanSession(true);  // No offline command backlog after reconnect.
  client.setKeepAliveInterval(15000);
  client.setConnectionTimeout(3000);
  client.setTimeout(1000);
  client.setTxPayloadSize(512);

  const std::string commandTopic = settings->topicPrefix + "/command";
  const std::string statusTopic = settings->topicPrefix + "/status";
  const std::string resultTopic = settings->topicPrefix + "/result";
  client.beginWill(statusTopic.c_str(), static_cast<unsigned short>(7), true, 0);
  client.print("offline");
  client.endWill();

  bool firstAttempt = true;
  uint32_t lastAttempt = 0;
  uint32_t retryDelay = 2000;
  for (;;) {
    if (stopping.load()) {
      if (client.connected()) publish(client, transport, statusTopic, "offline", true);
      client.stop();
      connected.store(false);
      state.store(State::Stopped);
      vTaskDelete(nullptr);
      return;
    }
    if (WiFi.status() != WL_CONNECTED) {
      // Close the transport without MQTT DISCONNECT so the broker's LWT applies.
      transport.stop();
      connected.store(false);
      state.store(State::WaitingWifi);
      firstAttempt = true;
      retryDelay = 2000;
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    if (!client.connected()) {
      connected.store(false);
      // Certificate validity dates require a reasonable SNTP-synchronized clock.
      if (settings->mqttTls && time(nullptr) < 1704067200) {
        state.store(State::WaitingClock);
        vTaskDelay(pdMS_TO_TICKS(250));
        continue;
      }
      if (!firstAttempt && !elapsed(millis(), lastAttempt, retryDelay)) {
        state.store(State::Backoff);
        vTaskDelay(pdMS_TO_TICKS(50));
        continue;
      }
      firstAttempt = false;
      state.store(State::Connecting);
      if (!client.connect(settings->mqttHost.c_str(), settings->mqttPort)) {
        errorCode.store(client.connectError());
        lastAttempt = millis();
        retryDelay = retryDelay < 30000 ? retryDelay * 2 : 60000;
        state.store(State::Backoff);
        vTaskDelay(pdMS_TO_TICKS(50));
        continue;
      }
      if (!client.subscribe(commandTopic.c_str(), 0) ||
          !publish(client, transport, statusTopic, "online", true)) {
        // Subscription failure is a real failure, not an apparently online device.
        transport.stop();
        errorCode.store(-3);
        lastAttempt = millis();
        state.store(State::Backoff);
        continue;
      }
      errorCode.store(0);
      connected.store(true);
      state.store(State::Online);
      retryDelay = 2000;
      lastAttempt = millis();
    }

    const int size = client.parseMessage();
    if (size > 0) {
      const bool retained = client.messageRetain() == 1;
      const bool correctTopic = client.messageTopic() == commandTopic.c_str();
      if (size > 32) {
        // Do not allocate or drain unbounded commands into RAM.
        transport.stop();
        errorCode.store(-4);
        lastAttempt = millis();
        continue;
      }
      uint8_t payload[32]{};
      const size_t received = client.readBytes(payload, static_cast<size_t>(size));
      if (correctTopic && !retained && received == static_cast<size_t>(size) &&
          isWakePayload(payload, received)) {
        const WakeRequest request{millis()};
        if (xQueueSend(wakeRequests, &request, 0) != pdTRUE) {
          reject(client, transport, resultTopic, "busy", "Another wake command is pending.");
        }
      } else if (correctTopic) {
        reject(client, transport, resultTopic, "ignored_command",
               "Expected a non-retained payload containing exactly: wake");
      }
    }
    WakeResult result;
    while (xQueueReceive(wakeResults, &result, 0) == pdTRUE) {
      if (client.connected()) publishResult(client, transport, resultTopic, result);
    }
    // parseMessage() already polls. A second poll() can pre-read a PUBLISH
    // which the next parseMessage() would discard as an unread old message.
    if (!client.connected()) connected.store(false);
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
}  // namespace

bool beginMqttService(const Config& config, const char* deviceId,
                      QueueHandle_t requests, QueueHandle_t results) {
  if (config.mqttHost.empty()) return true;  // No task or transports needed until configured.
  settings = &config;
  clientId = std::string("wakepc-") + deviceId;
  wakeRequests = requests;
  wakeResults = results;
  if (xTaskCreate(mqttTask, "mqtt", 12288, nullptr, 1, nullptr) != pdPASS) {
    state.store(State::Failed);
    return false;
  }
  return true;
}
bool mqttConnected() { return connected.load(); }
int mqttLastError() { return errorCode.load(); }
void requestMqttShutdown() {
  stopping.store(true);
  State disabled = State::Disabled;
  state.compare_exchange_strong(disabled, State::Stopped);
}

const char* mqttStateText() {
  switch (state.load()) {
    case State::Disabled: return "Not configured";
    case State::WaitingWifi: return "Waiting for Wi-Fi";
    case State::WaitingClock: return "Waiting for SNTP time to verify TLS certificate";
    case State::Connecting: return "Connecting";
    case State::Online: return "Connected";
    case State::Backoff: return "Connection failed; retrying automatically";
    case State::Stopped: return "Restarting";
    case State::Failed: return "Unable to start MQTT task";
  }
  return "Unknown";
}
}  // namespace wakepc
