/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "connectivity_manager.hpp"

#include <cstring>

#include "hal_nvs.h"
#include "hal_wifi.h"
#include "hal_zigbee.h"
#include "service_runtime.hpp"

#include "log_tags.h"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

namespace service {

namespace {

#ifdef ESP_PLATFORM
constexpr const char* kTag = LOG_TAG_SERVICE_RUNTIME;
#define CM_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#define CM_LOGW(...) ESP_LOGW(kTag, __VA_ARGS__)
#else
#define CM_LOGI(...) ((void)0)
#define CM_LOGW(...) ((void)0)
#endif

constexpr uint32_t kServiceZigbeePrimaryChannelMask = (1UL << 13);
constexpr uint8_t kServiceZigbeeMaxChildren = 16U;
constexpr uint8_t kAutoconnectRetryLimit = 5U;
constexpr char kWifiCredentialsKey[] = "wifi_creds_v1";
constexpr char kHotspotPasswordKey[] = "ap_password_v1";
constexpr char kDefaultHotspotPassword[] = "bluenote";

bool valid_hotspot_password(const char* password) noexcept {
    const std::size_t size = strnlen(password, kHotspotPasswordCapacity);
    if (size < 8 || size >= kHotspotPasswordCapacity) {
        return false;
    }
    for (std::size_t i = 0; i < size; ++i) {
        if (password[i] < ' ' || password[i] > '~') {
            return false;
        }
    }
    return true;
}

bool is_deadline_reached(uint32_t now_ms, uint32_t deadline_ms) noexcept {
    return static_cast<int32_t>(now_ms - deadline_ms) >= 0;
}

}  // namespace

bool ConnectivityManager::ensure_wifi_mode_for_scan() noexcept {
    hal_wifi_mode_t mode = HAL_WIFI_MODE_NULL;
    if (hal_wifi_get_mode(&mode) != HAL_WIFI_STATUS_OK) {
        return false;
    }

    switch (mode) {
        case HAL_WIFI_MODE_STA:
        case HAL_WIFI_MODE_APSTA:
        case HAL_WIFI_MODE_AP:
            // Keep provisioning AP session stable during scan.
            // Switching AP -> APSTA can drop connected browser clients.
            return true;
        case HAL_WIFI_MODE_NULL:
            return hal_wifi_set_mode(HAL_WIFI_MODE_STA) == HAL_WIFI_STATUS_OK;
        default:
            return false;
    }
}

bool ConnectivityManager::ensure_wifi_mode_for_sta_connect() noexcept {
    hal_wifi_mode_t mode = HAL_WIFI_MODE_NULL;
    if (hal_wifi_get_mode(&mode) != HAL_WIFI_STATUS_OK) {
        return false;
    }

    switch (mode) {
        case HAL_WIFI_MODE_STA:
        case HAL_WIFI_MODE_APSTA:
            return true;
        case HAL_WIFI_MODE_AP:
            return hal_wifi_set_mode(HAL_WIFI_MODE_APSTA) == HAL_WIFI_STATUS_OK;
        case HAL_WIFI_MODE_NULL:
            return hal_wifi_set_mode(HAL_WIFI_MODE_STA) == HAL_WIFI_STATUS_OK;
        default:
            return false;
    }
}

bool ConnectivityManager::start_provisioning_ap(const char* ssid, const char* password) noexcept {
    if (ssid == nullptr || password == nullptr || ssid[0] == '\0') {
        return false;
    }
    return hal_wifi_start_ap(ssid, password) == HAL_WIFI_STATUS_OK;
}

bool ConnectivityManager::save_wifi_credentials(const WifiCredentials& credentials) noexcept {
    return hal_nvs_set_blob(kWifiCredentialsKey, &credentials, sizeof(credentials)) == HAL_NVS_STATUS_OK;
}

bool ConnectivityManager::load_hotspot_password(char (&password)[kHotspotPasswordCapacity]) noexcept {
    const auto status = hal_nvs_get_str(kHotspotPasswordKey, password, sizeof(password));
    if (status == HAL_NVS_STATUS_NOT_FOUND) {
        std::memcpy(password, kDefaultHotspotPassword, sizeof(kDefaultHotspotPassword));
        return true;
    }
    return status == HAL_NVS_STATUS_OK && valid_hotspot_password(password);
}

HotspotPasswordResult ConnectivityManager::change_hotspot_password(const char* current, const char* replacement) noexcept {
    if (!valid_hotspot_password(current) || !valid_hotspot_password(replacement)) {
        return HotspotPasswordResult::kInvalid;
    }
    char saved[kHotspotPasswordCapacity]{};
    if (!load_hotspot_password(saved)) {
        return HotspotPasswordResult::kStorageError;
    }
    if (std::strcmp(current, saved) != 0) {
        return HotspotPasswordResult::kIncorrect;
    }
    return hal_nvs_set_str(kHotspotPasswordKey, replacement) == HAL_NVS_STATUS_OK
        ? HotspotPasswordResult::kSaved : HotspotPasswordResult::kStorageError;
}

bool ConnectivityManager::load_wifi_credentials(WifiCredentials& credentials) noexcept {
    uint32_t size = 0;
    const auto status = hal_nvs_get_blob(kWifiCredentialsKey, &credentials, sizeof(credentials), &size);
    if (status == HAL_NVS_STATUS_NOT_FOUND) {
        // Older firmware wrote two keys, including an empty password for open Wi-Fi.
        return hal_nvs_get_str("wifi_ssid", credentials.ssid, sizeof(credentials.ssid)) == HAL_NVS_STATUS_OK &&
               credentials.ssid[0] != '\0' &&
               hal_nvs_get_str("wifi_password", credentials.password, sizeof(credentials.password)) == HAL_NVS_STATUS_OK;
    }
    return status == HAL_NVS_STATUS_OK && size == sizeof(credentials) && credentials.ssid[0] != '\0' &&
           std::memchr(credentials.ssid, '\0', sizeof(credentials.ssid)) != nullptr &&
           std::memchr(credentials.password, '\0', sizeof(credentials.password)) != nullptr;
}

ConnectivityAutoconnectResult ConnectivityManager::autoconnect_from_saved_credentials(ServiceRuntime& runtime) noexcept {
    const uint32_t now = runtime.monotonic_now_ms();
    if (next_autoconnect_attempt_ms_ != 0 && !is_deadline_reached(now, next_autoconnect_attempt_ms_)) {
        return ConnectivityAutoconnectResult::kConnectFailed;
    }

    if (autoconnect_retry_count_ >= kAutoconnectRetryLimit) {
        CM_LOGW("Auto-connect suppressed: reached max retries (%u)", kAutoconnectRetryLimit);
        runtime.stats_.current_backoff_ms.store(0U, std::memory_order_relaxed);
        return ConnectivityAutoconnectResult::kConnectFailed;
    }

    WifiCredentials credentials{};
    if (!load_wifi_credentials(credentials)) {
        CM_LOGI("Auto-connect skipped: no complete Wi-Fi credentials saved");
        autoconnect_retry_count_ = kAutoconnectRetryLimit;
        runtime.stats_.current_backoff_ms.store(0U, std::memory_order_relaxed);
        return ConnectivityAutoconnectResult::kCredentialsMissing;
    }

    // For the boot-time autoconnect experiment we must explicitly normalize the
    // driver back to STA-only. Otherwise persisted Wi-Fi driver state can keep
    // the device in APSTA even when app_main skips provisioning AP startup.
    if (hal_wifi_set_mode(HAL_WIFI_MODE_STA) != HAL_WIFI_STATUS_OK) {
        CM_LOGI("Auto-connect failed: unable to force Wi-Fi mode to STA before connect");
        return ConnectivityAutoconnectResult::kConnectFailed;
    }

    // Keep provisioning UI stable on softAP. Background autoconnect attempts in
    // AP/APSTA can disrupt active HTTP sessions due to channel/mode transitions.
    hal_wifi_mode_t mode = HAL_WIFI_MODE_NULL;
    if (hal_wifi_get_mode(&mode) != HAL_WIFI_STATUS_OK) {
        CM_LOGW("Auto-connect skipped: unable to read Wi-Fi mode");
        return ConnectivityAutoconnectResult::kConnectFailed;
    }
    if (mode == HAL_WIFI_MODE_AP || mode == HAL_WIFI_MODE_APSTA) {
        size_t ap_client_count = 0U;
        const hal_wifi_status_t ap_client_status = hal_wifi_get_ap_client_count(&ap_client_count);
        if (ap_client_status != HAL_WIFI_STATUS_OK) {
            CM_LOGW("Auto-connect deferred in AP/APSTA: unable to read softAP station count");
            return ConnectivityAutoconnectResult::kConnectFailed;
        }
        if (ap_client_count > 0U) {
            CM_LOGI(
                "Auto-connect deferred in AP/APSTA while %u softAP client(s) are connected",
                static_cast<unsigned>(ap_client_count));
            return ConnectivityAutoconnectResult::kConnectFailed;
        }
    }

    if (hal_wifi_connect_sta(credentials.ssid, credentials.password) != HAL_WIFI_STATUS_OK) {
        const uint32_t delay_ms = (1UL << autoconnect_retry_count_) * 1000U;
        next_autoconnect_attempt_ms_ = now + delay_ms;
        runtime.stats_.current_backoff_ms.store(delay_ms, std::memory_order_relaxed);

        ++autoconnect_retry_count_;
        (void)runtime.stats_.autoconnect_failures.fetch_add(1, std::memory_order_relaxed);
        CM_LOGW(
            "Auto-connect failed (attempt %u), next retry in %lu ms",
            autoconnect_retry_count_,
            static_cast<unsigned long>(delay_ms));
        return ConnectivityAutoconnectResult::kConnectFailed;
    }

    autoconnect_retry_count_ = 0;
    next_autoconnect_attempt_ms_ = 0;
    runtime.stats_.current_backoff_ms.store(0U, std::memory_order_relaxed);
    mark_wifi_credentials_available();
#ifdef ESP_PLATFORM
    CM_LOGI("Auto-connect: Wi-Fi connect requested, Zigbee start deferred until network up");
#endif

    return ConnectivityAutoconnectResult::kConnectStarted;
}

bool ConnectivityManager::has_saved_wifi_credentials() noexcept {
    WifiCredentials credentials{};
    return load_wifi_credentials(credentials);
}

void ConnectivityManager::mark_wifi_credentials_available() noexcept {
    zigbee_start_allowed_ = true;
}

bool ConnectivityManager::ensure_zigbee_started(ServiceRuntime& runtime) noexcept {
    if (zigbee_started_) {
        return true;
    }

    if (!zigbee_start_allowed_ && !runtime.capabilities().standalone_wifi) {
        return false;
    }

    const hal_zigbee_status_t channel_status =
        hal_zigbee_set_primary_channel_mask(kServiceZigbeePrimaryChannelMask);
    if (channel_status != HAL_ZIGBEE_STATUS_OK) {
        CM_LOGW(
            "Failed to apply Zigbee primary channel policy from service runtime (status=%d)",
            static_cast<int>(channel_status));
        return false;
    }
    const hal_zigbee_status_t children_status = hal_zigbee_set_max_children(kServiceZigbeeMaxChildren);
    if (children_status != HAL_ZIGBEE_STATUS_OK) {
        CM_LOGW(
            "Failed to apply Zigbee max-children policy from service runtime (status=%d)",
            static_cast<int>(children_status));
        return false;
    }

    const hal_zigbee_status_t init_status = hal_zigbee_init();
    if (init_status != HAL_ZIGBEE_STATUS_OK) {
        CM_LOGW("Failed to initialize Zigbee HAL from service runtime (status=%d)", static_cast<int>(init_status));
        return false;
    }

    zigbee_started_ = true;
    runtime.network_policy_manager_.on_zigbee_started(runtime, runtime.monotonic_now_ms());
    return true;
}

bool ConnectivityManager::zigbee_started() const noexcept {
    return zigbee_started_;
}

bool ConnectivityManager::can_attempt_autoconnect(uint32_t now_ms, uint8_t max_retries) const noexcept {
    if (autoconnect_retry_count_ >= max_retries) {
        return false;
    }

    if (next_autoconnect_attempt_ms_ == 0U) {
        return false;
    }

    return is_deadline_reached(now_ms, next_autoconnect_attempt_ms_);
}

void ConnectivityManager::clear_autoconnect_backoff(ServiceRuntime& runtime) noexcept {
    autoconnect_retry_count_ = 0;
    next_autoconnect_attempt_ms_ = 0U;
    runtime.stats_.current_backoff_ms.store(0U, std::memory_order_relaxed);
}

}  // namespace service
