#include "wifi_trust.h"

#include <atomic>
#include <mutex>
#include <utility>

#include "esp_crt_bundle.h"
#include "esp_eap_client.h"
#include "esp_log.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"

#include "app_state.h"
#include "config_store.h"

#if !CONFIG_ESP_WIFI_MBEDTLS_TLS_CLIENT || !CONFIG_MBEDTLS_CERTIFICATE_BUNDLE || CONFIG_ESP_WIFI_DISABLE_KEY_USAGE_CHECK
#error "Enterprise Wi-Fi requires the mbedTLS EAP client, certificate bundle and key usage checks"
#endif

// ESP-IDF 5.5 exposes this EAP-only TLS configuration hook in the supplicant's private eap_peer/eap.h. 
// Recheck the hook when upgrading the IDF dependency.
extern "C" int (*esp_crt_bundle_attach_fn)(void*);

namespace wakepc {
namespace {
std::mutex trustMutex;
WifiServerTrust trust;
std::string presentedFingerprint;
std::atomic<bool> savePending{false};

int verifyServer(void*, mbedtls_x509_crt* cert, int depth, uint32_t* flags) {
    // The leaf fingerprint supplies trust for this network. 
    // Preserve the other verification flags, including unsupported keys.
    *flags &= ~MBEDTLS_X509_BADCERT_NOT_TRUSTED;
    if (depth != 0) return 0;

    uint8_t digest[32];
    if (mbedtls_sha256(cert->raw.p, cert->raw.len, digest, 0) != 0) {
        return MBEDTLS_ERR_X509_FATAL_ERROR;
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string fingerprint;
    fingerprint.reserve(64);
    for (uint8_t byte : digest) {
        fingerprint += hex[byte >> 4];
        fingerprint += hex[byte & 15];
    }

    std::lock_guard<std::mutex> lock(trustMutex);
    if (trust.fingerprint.empty()) {
        // A failed handshake or bad password must never establish a pin.
        presentedFingerprint = std::move(fingerprint);
    } else if (fingerprint != trust.fingerprint) {
        trust.changed = true;
        *flags |= MBEDTLS_X509_BADCERT_OTHER;
    }
    return 0;
}

int attachVerifier(void* config) {
    // Use the bundle's CA-chain setup and replace its public-root verifier only on this PEAP session. 
    // The supplicant requires verification.
    const esp_err_t result = esp_crt_bundle_attach(config);
    if (result != ESP_OK) return result;
    mbedtls_ssl_conf_verify(static_cast<mbedtls_ssl_config*>(config), verifyServer, nullptr);
    return ESP_OK;
}
}  // namespace

bool configureWifiTrust(const Config& config) {
    if (!config.wifiCa.empty()) {
        // Existing CA-based profiles retain their original verification policy.
        const auto* ca = reinterpret_cast<const uint8_t*>(config.wifiCa.c_str());
        return esp_eap_client_set_ca_cert(ca, config.wifiCa.size() + 1) == ESP_OK;
    }
    trust.fingerprint = config.wifiServerPin;
    trust.saved = !trust.fingerprint.empty();
    if (esp_eap_client_use_default_cert_bundle(true) != ESP_OK) return false;
    esp_crt_bundle_attach_fn = attachVerifier;
    return true;
}

WifiServerTrust wifiServerTrust() {
    std::lock_guard<std::mutex> lock(trustMutex);
    return trust;
}

void confirmWifiServer() {
    std::lock_guard<std::mutex> lock(trustMutex);
    trust.changed = false;
    if (!trust.fingerprint.empty() || presentedFingerprint.empty()) return;
    trust.fingerprint = std::move(presentedFingerprint);
    savePending.store(true);
}

void persistWifiServer(uint32_t now) {
    static uint32_t lastAttempt = 0;
    if (!savePending.load() || (lastAttempt && !elapsed(now, lastAttempt, 30000))) return;
    if (!beginSettingsChange()) return;
    lastAttempt = now;
    Config updated = appConfig();
    updated.wifiServerPin = wifiServerTrust().fingerprint;
    if (saveConfig(updated)) {
        std::lock_guard<std::mutex> lock(trustMutex);
        trust.saved = true;
        savePending.store(false);
    } else {
        ESP_LOGW("network", "Could not save the Wi-Fi server fingerprint. Retrying in 30 seconds.");
    }
    endSettingsChange();
}
}  // namespace wakepc
