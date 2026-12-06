#include "fake_usb_idf.h"
#include <algorithm>
#include <cassert>

namespace fake_idf {
bool mounted = false, suspended = false, endpointReady = true;
bool acceptReports = true, acceptWake = true, autoComplete = false;
bool acceptDisconnect = true;
uint32_t now = 0, remoteCalls = 0, installCalls = 0;
uint32_t disconnectCalls = 0;
tinyusb_config_t configuration{};
std::vector<Report> reports;
bool queued = false;
Report queuedReport{};

void event(tinyusb_event_id_t id, bool armed) {
    switch (id) {
        case TINYUSB_EVENT_ATTACHED:
            mounted = true; suspended = false; endpointReady = true; queued = false; break;
        case TINYUSB_EVENT_DETACHED:
            mounted = false; suspended = false; endpointReady = false; queued = false; break;
        case TINYUSB_EVENT_SUSPENDED: suspended = true; break;
        case TINYUSB_EVENT_RESUMED: suspended = false; break;
    }
    tinyusb_event_t e{};
    e.id = id;
    e.suspended.remote_wakeup = armed;
    configuration.event_cb(&e, configuration.event_arg);
}
void complete() {
    assert(queued);
    const Report bytes = queuedReport;
    queued = false;
    endpointReady = true;
    tud_hid_report_complete_cb(0, bytes.data(), bytes.size());
}
void fail() {
    assert(queued);
    queued = false;
    endpointReady = true;
    tud_hid_report_failed_cb(0, HID_REPORT_TYPE_INPUT, queuedReport.data(), 0);
}
void lateComplete(const Report& report) {
    tud_hid_report_complete_cb(0, report.data(), report.size());
}
}  // namespace fake_idf

int64_t esp_timer_get_time() { return int64_t(fake_idf::now) * 1000; }
bool tud_mounted() { return fake_idf::mounted; }
bool tud_suspended() { return fake_idf::suspended; }
bool tud_disconnect() {
    ++fake_idf::disconnectCalls;
    if (!fake_idf::acceptDisconnect) return false;
    fake_idf::mounted = false;
    fake_idf::suspended = false;
    fake_idf::endpointReady = false;
    fake_idf::queued = false;
    return true;
}
bool tud_hid_ready() {
    return fake_idf::mounted && !fake_idf::suspended && fake_idf::endpointReady;
}
bool tud_hid_keyboard_report(uint8_t reportId, uint8_t modifier, const uint8_t keys[6]) {
    assert(reportId == 0);
    if (!tud_hid_ready() || !fake_idf::acceptReports || fake_idf::queued) return false;
    fake_idf::Report report{};
    report[0] = modifier;
    std::copy(keys, keys + 6, report.data() + 2);
    fake_idf::reports.push_back(report);
    fake_idf::queuedReport = report;
    fake_idf::queued = true;
    fake_idf::endpointReady = false;
    if (fake_idf::autoComplete) fake_idf::complete();
    return true;
}
esp_err_t tinyusb_driver_install(const tinyusb_config_t* config) {
    ++fake_idf::installCalls;
    fake_idf::configuration = *config;
    return ESP_OK;
}
esp_err_t tinyusb_remote_wakeup() {
    ++fake_idf::remoteCalls;
    return fake_idf::mounted && fake_idf::suspended && fake_idf::acceptWake ? ESP_OK : ESP_FAIL;
}
