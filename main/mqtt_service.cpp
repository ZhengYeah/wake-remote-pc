#include "mqtt_service.h"

#include <atomic>
#include <cstring>
#include <ctime>
#include <string>

#include "cJSON.h"
#include "esp_log.h"
#include "mqtt_client.h"
#include "freertos/task.h"

#include "mqtt_command.h"
#include "network.h"
#include "runtime.h"

namespace wakepc {
namespace {
constexpr char kTag[] = "wake_mqtt";
enum class State { Disabled, WaitingWifi, WaitingClock, Connecting, Online, Backoff, Stopped, Failed };
std::atomic<State> state{State::Disabled};
std::atomic<bool> connected{false};
std::atomic<bool> transportConnected{false};
std::atomic<bool> connectionLost{false};
std::atomic<bool> stopping{false};
std::atomic<int> errorCode{0};
std::atomic<int> subscriptionAck{-1};
std::atomic<bool> subscriptionGranted{false};
const Config* settings = nullptr;
std::string clientId;
std::string commandTopic;
std::string statusTopic;
std::string resultTopic;
QueueHandle_t wakeRequests = nullptr;
QueueHandle_t wakeResults = nullptr;

// Only the MQTT task touches this assembler. 
// ESP-MQTT supplies topic and retain metadata on the first fragment; 
// no broker-controlled allocation is needed because the sole valid command is exactly four bytes long.
MqttCommandAssembler commandAssembler;

void reject(const char* code, const char* message) {
    WakeResult result{};
    setWakeResult(result, false, code, message);
    // Best effort feedback: never block callbacks, and never retry a command.
    xQueueSend(wakeResults, &result, 0);
}

void receiveFragment(const esp_mqtt_event_t& event) {
    const bool matches = event.topic && event.topic_len == static_cast<int>(commandTopic.size()) &&
                         std::memcmp(event.topic, commandTopic.data(), commandTopic.size()) == 0;
    const CommandParseResult outcome = commandAssembler.consume(
        matches, event.retain, subscriptionGranted.load(),
        reinterpret_cast<const uint8_t*>(event.data), event.data_len,
        event.total_data_len, event.current_data_offset, millisNow());
    if (outcome == CommandParseResult::Rejected) {
        reject("ignored_command", "Expected a non-retained payload containing exactly: wake");
        return;
    }
    if (outcome != CommandParseResult::Ready) return;
    const WakeRequest request{commandAssembler.receivedAt(), true};
    if (stopping.load()) {
        reject("restarting", "Device is restarting.");
    } else if (xQueueSend(wakeRequests, &request, 0) != pdTRUE) {
        reject("busy", "Another wake command is pending.");
    }
}

void mqttEvent(void*, esp_event_base_t, int32_t id, void* data) {
    const auto* event = static_cast<const esp_mqtt_event_t*>(data);
    if (!event) return;
    switch (id) {
    case MQTT_EVENT_CONNECTED:
        commandAssembler.reset();
        transportConnected.store(true);
        break;
    case MQTT_EVENT_DISCONNECTED:
        connected.store(false);
        transportConnected.store(false);
        subscriptionGranted.store(false);
        connectionLost.store(true);
        commandAssembler.reset();
        break;
    case MQTT_EVENT_SUBSCRIBED: {
        // One QoS 0 subscription is requested. 
        // Never announce online on a refused/malformed SUBACK, or on an unexpected granted QoS.
        const bool accepted = event->data && event->data_len == 1 &&
                              static_cast<uint8_t>(event->data[0]) == 0;
        subscriptionGranted.store(accepted);
        subscriptionAck.store(event->msg_id);
        if (!accepted) {
            errorCode.store(-3);
            connectionLost.store(true);
        }
        break;
    }
    case MQTT_EVENT_DATA:
        receiveFragment(*event);
        break;
    case MQTT_EVENT_ERROR:
        if (event->error_handle) {
            const auto& error = *event->error_handle;
            if (error.connect_return_code != MQTT_CONNECTION_ACCEPTED) {
                errorCode.store(static_cast<int>(error.connect_return_code));
            } else if (error.esp_tls_last_esp_err) {
                errorCode.store(error.esp_tls_last_esp_err);
            } else if (error.esp_tls_stack_err) {
                errorCode.store(error.esp_tls_stack_err);
            } else if (error.esp_transport_sock_errno) {
                errorCode.store(error.esp_transport_sock_errno);
            } else {
                errorCode.store(-1);
            }
        } else {
            errorCode.store(-1);
        }
        connectionLost.store(true);
        break;
    default:
        break;
    }
}

bool publish(esp_mqtt_client_handle_t client, const std::string& topic,
             const char* payload, bool retained) {
    return transportConnected.load() &&
           esp_mqtt_client_publish(client, topic.c_str(), payload,
                                   static_cast<int>(std::strlen(payload)), 0, retained ? 1 : 0) >= 0;
}

bool publishResult(esp_mqtt_client_handle_t client, const WakeResult& result) {
    cJSON* document = cJSON_CreateObject();
    if (!document) return false;
    const bool complete = cJSON_AddBoolToObject(document, "ok", result.ok) &&
                          cJSON_AddStringToObject(document, "code", result.code) &&
                          cJSON_AddStringToObject(document, "message", result.message);
    char payload[768];
    const bool serialized = complete && cJSON_PrintPreallocated(document, payload, sizeof(payload), false);
    cJSON_Delete(document);
    return serialized && publish(client, resultTopic, payload, false);
}

void drainResults() {
    WakeResult result;
    while (xQueueReceive(wakeResults, &result, 0) == pdTRUE) {}
}

void closeClient(esp_mqtt_client_handle_t& client) {
    connected.store(false);
    if (client) {
        // Explicitly publish offline before graceful stop. 
        // On a lost network the transport is gone and the broker's retained LWT supplies offline.
        if (transportConnected.load() && wifiConnected()) publish(client, statusTopic, "offline", true);
        esp_mqtt_client_stop(client);
        esp_mqtt_client_destroy(client);
        client = nullptr;
    }
    transportConnected.store(false);
    subscriptionGranted.store(false);
    subscriptionAck.store(-1);
    connectionLost.store(false);
    commandAssembler.reset();  // The MQTT event task has stopped, so this is race free.
}

esp_mqtt_client_handle_t createClient() {
    esp_mqtt_client_config_t options{};
    options.broker.address.hostname = settings->mqttHost.c_str();
    options.broker.address.port = settings->mqttPort;
    options.broker.address.transport = settings->mqttTls ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP;
    if (settings->mqttTls) {
        options.broker.verification.certificate = settings->mqttCa.c_str();
        options.broker.verification.certificate_len = 0;  // NUL-terminated PEM.
        options.broker.verification.skip_cert_common_name_check = false;
    }
    options.credentials.client_id = clientId.c_str();
    if (!settings->mqttUsername.empty()) {
        options.credentials.username = settings->mqttUsername.c_str();
        options.credentials.authentication.password = settings->mqttPassword.c_str();
    }
    options.session.protocol_ver = MQTT_PROTOCOL_V_3_1_1;
    options.session.disable_clean_session = false;
    options.session.keepalive = 15;
    options.session.last_will.topic = statusTopic.c_str();
    options.session.last_will.msg = "offline";
    options.session.last_will.msg_len = 7;
    options.session.last_will.qos = 0;
    options.session.last_will.retain = 1;
    options.network.disable_auto_reconnect = true;  // Worker enforces Wi-Fi/time gates.
    options.network.timeout_ms = 5000;
    options.task.priority = 2;
    options.task.stack_size = 6144;
    options.buffer.size = 1024;
    options.buffer.out_size = 1024;
    options.outbox.limit = 2048;
    esp_mqtt_client_handle_t client = esp_mqtt_client_init(&options);
    if (!client) return nullptr;
    if (esp_mqtt_client_register_event(client, MQTT_EVENT_ANY, mqttEvent, nullptr) != ESP_OK ||
        esp_mqtt_client_start(client) != ESP_OK) {
        esp_mqtt_client_destroy(client);
        return nullptr;
    }
    return client;
}

void mqttWorker(void*) {
    esp_mqtt_client_handle_t client = nullptr;
    bool attempted = false;
    uint32_t lastAttemptAt = 0;
    uint32_t attemptStartedAt = 0;
    uint32_t retryDelay = 2000;
    int subscriptionId = -1;
    for (;;) {
        const uint32_t now = millisNow();
        if (stopping.load()) {
            closeClient(client);
            drainResults();
            state.store(State::Stopped);
            vTaskDelete(nullptr);
            return;
        }
        if (!wifiConnected() || (settings->mqttTls && std::time(nullptr) < 1704067200)) {
            closeClient(client);
            drainResults();
            attempted = false;
            retryDelay = 2000;
            state.store(wifiConnected() ? State::WaitingClock : State::WaitingWifi);
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        if (client && (connectionLost.load() ||
                       (!connected.load() && elapsed(now, attemptStartedAt, 15000)))) {
            if (!connectionLost.load()) errorCode.store(-5);  // Connect/SUBACK deadline.
            closeClient(client);
            drainResults();
            lastAttemptAt = millisNow();
            retryDelay = retryDelay < 30000 ? retryDelay * 2 : 60000;
            state.store(State::Backoff);
        }
        if (!client) {
            drainResults();
            if (attempted && !elapsed(millisNow(), lastAttemptAt, retryDelay)) {
                state.store(State::Backoff);
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }
            attempted = true;
            subscriptionId = -1;
            subscriptionAck.store(-1);
            subscriptionGranted.store(false);
            transportConnected.store(false);
            connectionLost.store(false);
            state.store(State::Connecting);
            attemptStartedAt = millisNow();
            client = createClient();
            if (!client) {
                errorCode.store(-2);
                lastAttemptAt = millisNow();
                state.store(State::Backoff);
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }
        }
        if (transportConnected.load() && subscriptionId < 0) {
            subscriptionId = esp_mqtt_client_subscribe_single(client, commandTopic.c_str(), 0);
            if (subscriptionId < 0) {
                errorCode.store(-3);
                connectionLost.store(true);
            }
        }
        if (!connected.load() && subscriptionId >= 0 && subscriptionAck.load() == subscriptionId &&
            subscriptionGranted.load() && !connectionLost.load()) {
            if (publish(client, statusTopic, "online", true)) {
                connected.store(true);
                state.store(State::Online);
                retryDelay = 2000;
                errorCode.store(0);
                ESP_LOGI(kTag, "Subscribed to %s", commandTopic.c_str());
            } else {
                errorCode.store(-4);
                connectionLost.store(true);
            }
        }
        WakeResult result;
        while (connected.load() && xQueueReceive(wakeResults, &result, 0) == pdTRUE) {
            if (!publishResult(client, result)) {
                errorCode.store(-4);
                connectionLost.store(true);
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
}  // namespace

bool beginMqttService(const Config& config, const char* deviceId,
                      QueueHandle_t requests, QueueHandle_t results) {
    if (config.mqttHost.empty()) return true;
    if (!requests || !results) return false;
    settings = &config;
    clientId = std::string("wakepc-") + deviceId;
    commandTopic = config.topicPrefix + "/command";
    statusTopic = config.topicPrefix + "/status";
    resultTopic = config.topicPrefix + "/result";
    wakeRequests = requests;
    wakeResults = results;
    stopping.store(false);
    if (xTaskCreate(mqttWorker, "mqtt_manager", 6144, nullptr, 2, nullptr) != pdPASS) {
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
