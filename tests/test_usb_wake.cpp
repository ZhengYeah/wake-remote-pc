#include "usb_wake.h"
#include "USB.h"
#include "USBHID.h"
#include "tusb.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>

// The runner starts a fresh process per scenario, matching a fresh firmware boot
// without exposing private state or adding test-only reset APIs to production.
namespace {
unsigned int checks = 0;

void check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        std::exit(EXIT_FAILURE);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

bool emptyReport(const fake_usb::Report& report) {
    return report.bytes.size() == sizeof(hid_keyboard_report_t) &&
        std::all_of(report.bytes.begin(), report.bytes.end(), [](uint8_t byte) { return byte == 0; });
}

void expectResult(bool ok, const char* code) {
    wakepc::WakeResult result{};
    CHECK(wakepc::takeUsbWakeResult(result));
    CHECK(result.ok == ok);
    CHECK(std::strcmp(result.code, code) == 0);
    CHECK(!wakepc::takeUsbWakeResult(result));
}

void mount() {
    fake_usb::event(ARDUINO_USB_STARTED_EVENT);
    CHECK(wakepc::usbMounted());
    CHECK(!wakepc::usbSuspended());
}

void suspend(bool armed) {
    fake_usb::event(ARDUINO_USB_SUSPEND_EVENT, armed);
    CHECK(wakepc::usbSuspended());
    CHECK(wakepc::usbRemoteWakeEnabled() == armed);
}

void scenarioStartup() {
    CHECK(fake_usb::began);
    CHECK(fake_usb::descriptorBegan);
    CHECK(fake_usb::attributesSetBeforeBegin);
    CHECK((fake_usb::attributes & TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP) != 0);
    CHECK((fake_usb::attributes & TUSB_DESC_CONFIG_ATT_SELF_POWERED) != 0);
    CHECK(fake_usb::serialNumber == "native-test-device");
    CHECK(!wakepc::usbMounted());
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 0, error));
    CHECK(std::strcmp(error.code, "usb_not_mounted") == 0);
    CHECK(!wakepc::usbWakeBusy());
    CHECK(!wakepc::usbKeyTransitionActive());
    CHECK(fake_usb::reports.empty());
}

void scenarioUnarmed() {
    mount();
    suspend(false);
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 0, error));
    CHECK(std::strcmp(error.code, "wake_not_armed") == 0);
    CHECK(fake_usb::remoteWakeCalls == 0);
    CHECK(fake_usb::reports.empty());
    CHECK(!wakepc::usbWakeBusy());
}

void scenarioRemoteRejected() {
    mount();
    suspend(true);
    fake_usb::remoteWakeSucceeds = false;
    wakepc::WakeResult error{};
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 0, error));
    CHECK(std::strcmp(error.code, "remote_wake_failed") == 0);
    CHECK(fake_usb::remoteWakeCalls == 1);
    CHECK(fake_usb::reports.empty());
    CHECK(!wakepc::usbWakeBusy());
}

void scenarioResumeSuccess() {
    mount();
    suspend(true);
    wakepc::WakeResult error{};
    CHECK(wakepc::startUsbWake(wakepc::Config{}, 100, error));
    CHECK(!wakepc::usbKeyTransitionActive());  // Waiting for remote resume permits HTTP.
    CHECK(fake_usb::remoteWakeCalls == 1);
    wakepc::pollUsbWake(200);
    CHECK(fake_usb::reports.empty());
    fake_usb::event(ARDUINO_USB_RESUME_EVENT);
    CHECK(!wakepc::usbSuspended());
    CHECK(!wakepc::usbRemoteWakeEnabled());
    wakepc::pollUsbWake(1000);  // Resume detected: settle for 250 ms.
    wakepc::pollUsbWake(1249);
    CHECK(fake_usb::reports.empty());
    wakepc::pollUsbWake(1250);
    wakepc::pollUsbWake(1251);  // Exactly one key-down after settling.
    CHECK(fake_usb::reports.size() == 1);
    CHECK(wakepc::usbKeyTransitionActive());
    CHECK(fake_usb::reports[0].bytes[0] == KEYBOARD_MODIFIER_LEFTSHIFT);
    wakepc::pollUsbWake(1351);
    wakepc::pollUsbWake(1352);
    CHECK(fake_usb::reports.size() == 2);
    CHECK(emptyReport(fake_usb::reports.back()));
    CHECK(!wakepc::usbWakeBusy());
    expectResult(true, "key_sent");
}

void scenarioResumeTimeout() {
    mount();
    suspend(true);
    wakepc::WakeResult error{};
    CHECK(wakepc::startUsbWake(wakepc::Config{}, 500, error));
    wakepc::pollUsbWake(10499);
    CHECK(wakepc::usbWakeBusy());
    wakepc::pollUsbWake(10500);
    CHECK(!wakepc::usbWakeBusy());
    CHECK(fake_usb::reports.empty());
    expectResult(false, "resume_timeout");
}

void scenarioNormalKeys() {
    mount();
    const char* keys[] = {"SHIFT", "CTRL", "ALT", "SPACE", "ENTER", "F13"};
    const uint8_t modifiers[] = {KEYBOARD_MODIFIER_LEFTSHIFT, KEYBOARD_MODIFIER_LEFTCTRL,
                                KEYBOARD_MODIFIER_LEFTALT, 0, 0, 0};
    const uint8_t usages[] = {0, 0, 0, HID_KEY_SPACE, HID_KEY_ENTER, HID_KEY_F13};
    wakepc::WakeResult error{};
    for (size_t index = 0; index < 6; ++index) {
        wakepc::Config config;
        config.wakeKey = keys[index];
        const uint32_t start = static_cast<uint32_t>(index * 1000);
        CHECK(wakepc::startUsbWake(config, start, error));
        CHECK(!wakepc::usbKeyTransitionActive());  // No key-down has been attempted yet.
        CHECK(!wakepc::startUsbWake(config, start + 1, error));
        CHECK(std::strcmp(error.code, "usb_busy") == 0);
        wakepc::pollUsbWake(start);
        CHECK(fake_usb::reports.size() == index * 2 + 1);
        CHECK(wakepc::usbKeyTransitionActive());
        const auto& down = fake_usb::reports.back();
        CHECK(down.id == HID_REPORT_ID_KEYBOARD);
        CHECK(down.bytes.size() == 8);
        CHECK(down.bytes[0] == modifiers[index]);
        CHECK(down.bytes[2] == usages[index]);
        wakepc::pollUsbWake(start + 25);
        wakepc::pollUsbWake(start + 99);
        CHECK(fake_usb::reports.size() == index * 2 + 1);
        wakepc::pollUsbWake(start + 100);
        CHECK(wakepc::usbKeyTransitionActive());  // The release transfer is still pending.
        wakepc::pollUsbWake(start + 101);
        CHECK(fake_usb::reports.size() == index * 2 + 2);
        CHECK(emptyReport(fake_usb::reports.back()));
        CHECK(!wakepc::usbWakeBusy());
        CHECK(!wakepc::usbKeyTransitionActive());
        expectResult(true, "key_sent");
    }
    CHECK(fake_usb::remoteWakeCalls == 0);
    wakepc::Config invalid;
    invalid.wakeKey = "A";
    CHECK(!wakepc::startUsbWake(invalid, 99999, error));
    CHECK(std::strcmp(error.code, "invalid_key") == 0);
}

void scenarioNotReady() {
    mount();
    fake_usb::endpointReady = false;
    wakepc::WakeResult error{};
    CHECK(wakepc::startUsbWake(wakepc::Config{}, 0, error));
    wakepc::pollUsbWake(1999);
    CHECK(wakepc::usbWakeBusy());
    wakepc::pollUsbWake(2000);
    CHECK(!wakepc::usbWakeBusy());
    CHECK(fake_usb::reports.empty());
    expectResult(false, "keyboard_not_ready");
}

void scenarioPressFailed() {
    mount();
    fake_usb::sendSucceeds = false;
    wakepc::WakeResult error{};
    CHECK(wakepc::startUsbWake(wakepc::Config{}, 0, error));
    wakepc::pollUsbWake(0);  // The host may have received this failed/ambiguous transfer.
    CHECK(wakepc::usbKeyTransitionActive());
    CHECK(fake_usb::reports.size() == 1);
    CHECK(!emptyReport(fake_usb::reports[0]));
    fake_usb::sendSucceeds = true;
    wakepc::pollUsbWake(1);
    CHECK(fake_usb::reports.size() == 2);
    CHECK(emptyReport(fake_usb::reports[1]));
    CHECK(!wakepc::usbWakeBusy());
    CHECK(!wakepc::usbKeyTransitionActive());
    expectResult(false, "key_transfer_failed");
}

void scenarioReleasePending() {
    mount();
    wakepc::WakeResult error{};
    CHECK(wakepc::startUsbWake(wakepc::Config{}, 0, error));
    wakepc::pollUsbWake(0);
    CHECK(fake_usb::reports.size() == 1);
    fake_usb::sendSucceeds = false;
    wakepc::pollUsbWake(100);
    CHECK(wakepc::usbKeyTransitionActive());
    for (uint32_t now = 101; now < 2100; now += 50) wakepc::pollUsbWake(now);
    wakepc::pollUsbWake(2100);
    CHECK(wakepc::usbWakeBusy());  // Release obligation survives the bounded operation.
    CHECK(!wakepc::usbKeyTransitionActive());  // Don't lock out configuration indefinitely.
    expectResult(false, "release_pending");
    CHECK(!wakepc::startUsbWake(wakepc::Config{}, 2101, error));
    CHECK(std::strcmp(error.code, "usb_busy") == 0);

    const size_t beforeDisconnect = fake_usb::reports.size();
    fake_usb::event(ARDUINO_USB_STOPPED_EVENT);
    CHECK(!wakepc::usbMounted());
    wakepc::pollUsbWake(2200);
    CHECK(fake_usb::reports.size() == beforeDisconnect);
    mount();
    suspend(true);
    wakepc::pollUsbWake(2300);
    CHECK(fake_usb::reports.size() == beforeDisconnect);  // Don't wake just to release.
    fake_usb::event(ARDUINO_USB_RESUME_EVENT);
    fake_usb::sendSucceeds = true;
    wakepc::pollUsbWake(2400);
    CHECK(fake_usb::reports.size() == beforeDisconnect + 1);
    CHECK(!wakepc::usbWakeBusy());
    CHECK(!wakepc::usbKeyTransitionActive());
    for (size_t index = 1; index < fake_usb::reports.size(); ++index) {
        CHECK(emptyReport(fake_usb::reports[index]));  // No duplicate key-down.
    }
}

void scenarioRollover() {
    mount();
    const uint32_t start = std::numeric_limits<uint32_t>::max() - 40;
    wakepc::WakeResult error{};
    CHECK(wakepc::startUsbWake(wakepc::Config{}, start, error));
    wakepc::pollUsbWake(start);
    wakepc::pollUsbWake(static_cast<uint32_t>(start + 99));
    CHECK(fake_usb::reports.size() == 1);
    wakepc::pollUsbWake(static_cast<uint32_t>(start + 100));
    wakepc::pollUsbWake(static_cast<uint32_t>(start + 101));
    CHECK(fake_usb::reports.size() == 2);
    CHECK(emptyReport(fake_usb::reports.back()));
    CHECK(!wakepc::usbWakeBusy());
    expectResult(true, "key_sent");
}

}  // namespace

int main(int argc, char** argv) {
    CHECK(argc == 2);
    CHECK(wakepc::beginUsbKeyboard("native-test-device"));
    const std::string scenario = argv[1];
    if (scenario == "startup") scenarioStartup();
    else if (scenario == "unarmed") scenarioUnarmed();
    else if (scenario == "remote_rejected") scenarioRemoteRejected();
    else if (scenario == "resume_success") scenarioResumeSuccess();
    else if (scenario == "resume_timeout") scenarioResumeTimeout();
    else if (scenario == "normal_keys") scenarioNormalKeys();
    else if (scenario == "not_ready") scenarioNotReady();
    else if (scenario == "press_failed") scenarioPressFailed();
    else if (scenario == "release_pending") scenarioReleasePending();
    else if (scenario == "rollover") scenarioRollover();
    else CHECK(false);
    std::cout << "PASS: USB " << scenario << " (" << checks << " checks).\n";
    return EXIT_SUCCESS;
}
