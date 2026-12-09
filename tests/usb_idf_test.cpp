#include "usb_wake.h"
#include "fake_usb_idf.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>

namespace {
unsigned checks = 0;
void check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        std::exit(1);
    }
}
#define CHECK(condition) check((condition), #condition, __LINE__)

void poll(uint32_t now) {
    fake_idf::now = now;
    wakepc::pollUsbWake(now);
}
void mount() { fake_idf::event(TINYUSB_EVENT_ATTACHED); }
void suspend(bool armed) { fake_idf::event(TINYUSB_EVENT_SUSPENDED, armed); }
void resume() { fake_idf::event(TINYUSB_EVENT_RESUMED); }
bool empty(const fake_idf::Report& report) {
    return std::all_of(report.begin(), report.end(), [](uint8_t b) { return b == 0; });
}
void noResult() {
    wakepc::WakeResult result{};
    CHECK(!wakepc::takeUsbWakeResult(result));
}
void result(bool ok, const char* code) {
    wakepc::WakeResult result{};
    CHECK(wakepc::takeUsbWakeResult(result));
    CHECK(result.ok == ok);
    CHECK(std::strcmp(result.code, code) == 0);
    noResult();
}
void start(uint32_t now, const wakepc::Config& config = wakepc::Config{}) {
    fake_idf::now = now;
    wakepc::WakeResult error{};
    CHECK(wakepc::startUsbWake(config, now, error));
}
void startPressAndHold(uint32_t now) {
    start(now);
    poll(now);
    CHECK(wakepc::usbKeyTransitionActive());
    fake_idf::complete();
    poll(now + 1);
    poll(now + 101);
}

void startup() {
    CHECK(fake_idf::installCalls == 1);
    CHECK(!wakepc::beginUsbKeyboard("second-init"));
    CHECK(fake_idf::installCalls == 1);
    const auto& d = fake_idf::configuration.descriptor;
    CHECK(d.device->bDeviceClass == 0);
    CHECK(d.device->bNumConfigurations == 1);
    CHECK(std::strcmp(d.string[3], "native-idf-test-device") == 0);
    CHECK(d.full_speed_config[7] & TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP);
    CHECK(!(d.full_speed_config[7] & TUSB_DESC_CONFIG_ATT_SELF_POWERED));
    CHECK(d.full_speed_config[8] == 250);
    CHECK(d.full_speed_config[9 + 6] == 1);  // HID boot subclass.
    CHECK(d.full_speed_config[9 + 7] == HID_ITF_PROTOCOL_KEYBOARD);
    CHECK(!fake_idf::configuration.phy.self_powered);
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 0, error));
    CHECK(std::strcmp(error.code, "usb_not_mounted") == 0);
    CHECK(!wakepc::usbWakeBusy());
    CHECK(fake_idf::reports.empty());
}

void rawState() {
    mount();
    fake_idf::mounted = false;  // No wrapper event: raw stack still wins.
    const auto d = wakepc::usbDiagnostics();
    CHECK(d.initialized && d.eventMounted && !d.mounted);
    CHECK(d.mountCount == 1);
    CHECK(std::strcmp(d.lastEvent, "mounted") == 0);
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 0, error));
    CHECK(std::strcmp(error.code, "usb_not_mounted") == 0);
    CHECK(fake_idf::remoteCalls == 0);
}

void unarmed() {
    mount();
    suspend(false);
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 0, error));
    CHECK(std::strcmp(error.code, "wake_not_armed") == 0);
    CHECK(fake_idf::remoteCalls == 0);
    CHECK(fake_idf::reports.empty());
}

void resumeSuccess() {
    mount();
    fake_idf::now = 100;
    suspend(true);
    start(100);
    poll(104);
    CHECK(fake_idf::remoteCalls == 0);
    poll(105);
    CHECK(fake_idf::remoteCalls == 1);
    CHECK(!wakepc::usbRemoteWakeEnabled());
    poll(200);
    CHECK(fake_idf::reports.empty());
    fake_idf::now = 300;
    resume();
    poll(300);
    poll(549);
    CHECK(fake_idf::reports.empty());
    poll(550);
    poll(551);
    CHECK(fake_idf::reports.size() == 1);
    CHECK(!empty(fake_idf::reports.back()));
    noResult();
    fake_idf::complete();
    poll(552);
    poll(651);
    CHECK(fake_idf::reports.size() == 1);
    poll(652);
    poll(653);
    CHECK(fake_idf::reports.size() == 2);
    CHECK(empty(fake_idf::reports.back()));
    noResult();  // Queueing key-up is not success until its callback.
    fake_idf::complete();
    poll(654);
    CHECK(!wakepc::usbWakeBusy());
    result(true, "key_sent");
    const auto d = wakepc::usbDiagnostics();
    CHECK(d.mountCount == 1 && d.suspendCount == 1 && d.resumeCount == 1);
    CHECK(d.reportCompleteCount == 2 && d.reportFailureCount == 0);
    CHECK(d.lastEventMs == 300);
    CHECK(std::strcmp(d.lastEvent, "resumed") == 0);
}

void resumeTimeout() {
    mount(); suspend(true); start(0); poll(5);
    poll(30004); noResult();
    poll(30005);
    result(false, "resume_timeout");
    CHECK(!wakepc::usbWakeBusy());
    CHECK(fake_idf::reports.empty());
}

void wakeRejected() {
    mount(); suspend(true);
    fake_idf::acceptWake = false;
    start(0); poll(5);
    result(false, "remote_wake_failed");
    CHECK(fake_idf::remoteCalls == 1);
    CHECK(fake_idf::reports.empty());
}

void allKeys() {
    mount();
    const char* keys[] = {"SHIFT", "CTRL", "ALT", "SPACE", "ENTER", "F13"};
    const uint8_t mods[] = {2, 1, 4, 0, 0, 0};
    const uint8_t usages[] = {0, 0, 0, HID_KEY_SPACE, HID_KEY_ENTER, HID_KEY_F13};
    for (unsigned i = 0; i < 6; ++i) {
        wakepc::Config config{};
        config.wakeKey = keys[i];
        const uint32_t t = i * 1000;
        start(t, config); poll(t);
        CHECK(fake_idf::reports.size() == i * 2 + 1);
        CHECK(fake_idf::reports.back()[0] == mods[i]);
        CHECK(fake_idf::reports.back()[2] == usages[i]);
        poll(t + 99);
        CHECK(fake_idf::reports.size() == i * 2 + 1);  // Wait for completion first.
        fake_idf::complete(); poll(t + 100); poll(t + 200); poll(t + 201);
        CHECK(empty(fake_idf::reports.back()));
        noResult();
        fake_idf::complete(); poll(t + 202);
        result(true, "key_sent");
    }
    CHECK(fake_idf::remoteCalls == 0);
    wakepc::Config config{};
    config.wakeKey = "A";
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(config, 7000, error));
    CHECK(std::strcmp(error.code, "invalid_key") == 0);
}

void endpointTimeout() {
    mount();
    fake_idf::endpointReady = false;
    start(0); poll(1999); noResult(); poll(2000);
    result(false, "keyboard_not_ready");
    CHECK(fake_idf::reports.empty());
}

void failedPress() {
    mount(); start(0); poll(0);
    fake_idf::fail();
    poll(1); poll(2);
    CHECK(fake_idf::reports.size() == 2);
    CHECK(empty(fake_idf::reports.back()));
    noResult();
    fake_idf::complete(); poll(3);
    result(false, "key_transfer_failed");
    CHECK(wakepc::usbDiagnostics().reportFailureCount == 1);
    CHECK(!wakepc::usbWakeBusy());
}

void releasePendingScenario() {
    mount(); startPressAndHold(0); poll(102);
    CHECK(fake_idf::reports.size() == 2);
    poll(2101);
    result(false, "release_pending");
    CHECK(wakepc::usbWakeBusy());
    CHECK(!wakepc::usbKeyTransitionActive());
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 2102, error));
    CHECK(std::strcmp(error.code, "usb_busy") == 0);
    fake_idf::event(TINYUSB_EVENT_DETACHED);
    poll(2200);
    mount(); suspend(true); poll(2300);
    CHECK(fake_idf::reports.size() == 2);
    CHECK(fake_idf::remoteCalls == 0);  // Releasing keys must not wake a PC.
    resume(); poll(2400);
    CHECK(fake_idf::reports.size() == 3);
    CHECK(empty(fake_idf::reports.back()));
    fake_idf::complete(); poll(2401);
    CHECK(!wakepc::usbWakeBusy());
    CHECK(!wakepc::usbDiagnostics().releasePending);
    noResult();
    for (size_t i = 1; i < fake_idf::reports.size(); ++i) CHECK(empty(fake_idf::reports[i]));
}

void lateCompletion() {
    mount(); start(0); poll(0);
    const auto press = fake_idf::reports.front();
    poll(2000);  // Key-down completion timed out; retain endpoint ownership.
    fake_idf::endpointReady = true;  // Simulate a callback not yet dispatched.
    poll(2001);
    CHECK(fake_idf::reports.size() == 1);
    fake_idf::complete();  // The old press now completes.
    poll(2051);
    CHECK(fake_idf::reports.size() == 2);
    CHECK(empty(fake_idf::reports.back()));
    fake_idf::lateComplete(press);  // Must not acknowledge the queued release.
    poll(2052); noResult();
    CHECK(wakepc::usbWakeBusy());
    fake_idf::complete(); poll(2053);
    result(false, "key_transfer_failed");
    CHECK(!wakepc::usbWakeBusy());
}

void synchronousCompletion() {
    mount(); fake_idf::autoComplete = true;
    start(0); poll(0); poll(1); poll(101); poll(102); poll(103);
    CHECK(fake_idf::reports.size() == 2);
    result(true, "key_sent");
    CHECK(!wakepc::usbWakeBusy());
}

void rollover() {
    mount();
    const uint32_t t = std::numeric_limits<uint32_t>::max() - 30;
    startPressAndHold(t); poll(t + 102);
    CHECK(fake_idf::reports.size() == 2);
    CHECK(empty(fake_idf::reports.back()));
    fake_idf::complete(); poll(t + 103);
    result(true, "key_sent");
}

void hidControl() {
    CHECK(tud_hid_descriptor_report_cb(0));
    CHECK(!tud_hid_descriptor_report_cb(1));
    uint8_t buf[8]{};
    CHECK(tud_hid_get_report_cb(0, 0, HID_REPORT_TYPE_INPUT, buf, 8) == 8);
    CHECK(buf[0] == 0 && buf[2] == 0);
    const uint8_t leds = 3;
    tud_hid_set_report_cb(0, 0, HID_REPORT_TYPE_OUTPUT, &leds, 1);
    CHECK(tud_hid_get_report_cb(0, 0, HID_REPORT_TYPE_OUTPUT, buf, 1) == 1);
    CHECK(buf[0] == 3);
    CHECK(tud_hid_get_report_cb(0, 1, HID_REPORT_TYPE_INPUT, buf, 8) == 0);
    mount(); start(0); poll(0); fake_idf::complete();
    CHECK(tud_hid_get_report_cb(0, 0, HID_REPORT_TYPE_INPUT, buf, 2) == 2);
    CHECK(buf[0] == KEYBOARD_MODIFIER_LEFTSHIFT);
}

void restartPendingRelease() {
    mount(); startPressAndHold(0); poll(102); poll(2101);
    result(false, "release_pending");
    CHECK(wakepc::usbDiagnostics().releasePending);
    const size_t reportsBefore = fake_idf::reports.size();
    const auto oldPress = fake_idf::reports.front();

    fake_idf::acceptDisconnect = false;
    CHECK(!wakepc::disconnectUsbForRestart());
    CHECK(wakepc::usbDiagnostics().releasePending);  // Failed detach keeps obligation.
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 2200, error));
    CHECK(std::strcmp(error.code, "restarting") == 0);

    fake_idf::acceptDisconnect = true;
    CHECK(wakepc::disconnectUsbForRestart());
    CHECK(fake_idf::disconnectCalls == 2);
    CHECK(!wakepc::usbWakeBusy());
    CHECK(!wakepc::usbDiagnostics().initialized);
    CHECK(std::strcmp(wakepc::usbDiagnostics().lastEvent, "shutdown") == 0);
    CHECK(!wakepc::beginUsbKeyboard("must-not-reinitialize"));
    CHECK(wakepc::disconnectUsbForRestart());  // Idempotent, no driver call after detach.
    CHECK(fake_idf::disconnectCalls == 2);

    mount(); fake_idf::lateComplete(oldPress); poll(3000);
    CHECK(!wakepc::usbMounted());
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 3000, error));
    CHECK(std::strcmp(error.code, "restarting") == 0);
    CHECK(fake_idf::reports.size() == reportsBefore);
    CHECK(!wakepc::usbDiagnostics().eventMounted);
    CHECK(std::strcmp(wakepc::usbDiagnostics().lastEvent, "shutdown") == 0);
}

void staleSuspendTimestamp() {
    mount();
    fake_idf::now = 100;
    suspend(true);
    start(100);
    // The coordinator sampled 99 ms; USB suspended at 100 ms on the other core.
    wakepc::pollUsbWake(99);
    CHECK(fake_idf::remoteCalls == 0);
    fake_idf::now = 104;
    wakepc::pollUsbWake(99);
    CHECK(fake_idf::remoteCalls == 0);
    fake_idf::now = 105;
    wakepc::pollUsbWake(99);
    CHECK(fake_idf::remoteCalls == 1);
}
}  // namespace

int main(int argc, char** argv) {
    CHECK(argc == 2);
    CHECK(wakepc::beginUsbKeyboard("native-idf-test-device"));
    const std::string scenario = argv[1];
    if (scenario == "startup") startup();
    else if (scenario == "raw_state") rawState();
    else if (scenario == "unarmed") unarmed();
    else if (scenario == "resume_success") resumeSuccess();
    else if (scenario == "resume_timeout") resumeTimeout();
    else if (scenario == "wake_rejected") wakeRejected();
    else if (scenario == "all_keys") allKeys();
    else if (scenario == "endpoint_timeout") endpointTimeout();
    else if (scenario == "failed_press") failedPress();
    else if (scenario == "release_pending") releasePendingScenario();
    else if (scenario == "late_completion") lateCompletion();
    else if (scenario == "synchronous_completion") synchronousCompletion();
    else if (scenario == "rollover") rollover();
    else if (scenario == "hid_control") hidControl();
    else if (scenario == "restart_pending_release") restartPendingRelease();
    else if (scenario == "stale_suspend_timestamp") staleSuspendTimestamp();
    else CHECK(false);
    std::cout << "PASS: ESP-IDF USB " << scenario << " (" << checks << " checks)\n";
}
