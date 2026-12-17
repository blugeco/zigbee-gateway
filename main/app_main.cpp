/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "core_registry.hpp"
#include <ctime>
#include <inttypes.h>
#include "effect_executor.hpp"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal_matter.h"
#include "hal_mdns.h"
#include "hal_spiffs.h"
#include "hal_wifi.h"
#include "log_tags.h"
#include "matter_bridge.hpp"
#include "mqtt_bridge.hpp"
#include "ota_bootstrap.hpp"
#include "sdkconfig.h"
#include "service_runtime.hpp"
#include "telemetry_log.hpp"
#include "web_server.hpp"

namespace {

constexpr const char* kTag = LOG_TAG_APP_MAIN;
constexpr const char* kGatewayHostName = "zigbee-gateway";
#ifdef CONFIG_ZGW_STANDALONE_WIFI
constexpr bool kStandaloneWifi = true;
#else
constexpr bool kStandaloneWifi = false;
#endif
constexpr gpio_num_t kBootButton = GPIO_NUM_9;
constexpr int64_t kHotspotIdleUs = 10LL * 60 * 1000000;
constexpr int64_t kBootHoldUs = 2LL * 1000000;
constexpr TickType_t kDeferredZigbeeStartDelayTicks = pdMS_TO_TICKS(15000);
constexpr const char* kDeferredZigbeeTaskName = "zigbee_start";
constexpr uint32_t kDeferredZigbeeTaskStackSize = 4096U;
constexpr UBaseType_t kDeferredZigbeeTaskPriority = 4U;
constexpr TickType_t kTelemetrySamplePeriod = pdMS_TO_TICKS(5U * 60U * 1000U);
constexpr int64_t kEarliestTelemetryUnixTime = 1704067200;  // 2024-01-01 UTC.

core::CoreRegistry g_registry;
service::EffectExecutor g_effect_executor;
service::ServiceRuntime g_runtime(g_registry, g_effect_executor);
service::TelemetryLog g_telemetry_log(HAL_TELEMETRY_MOUNT_PATH "/active", HAL_TELEMETRY_MOUNT_PATH "/export");
web_ui::WebServer g_web_server(g_runtime, &g_telemetry_log);
mqtt_bridge::MqttBridge g_mqtt;
matter_bridge::MatterBridge g_matter;

bool start_gateway_hotspot() {
    char password[service::kHotspotPasswordCapacity]{};
    if (!service::ConnectivityManager::load_hotspot_password(password) ||
        !g_runtime.start_provisioning_ap(service::kGatewayHotspotSsid, password)) {
        ESP_LOGE(kTag, "Wi-Fi AP start failed");
        return false;
    }
    ESP_LOGI(kTag, "Wi-Fi AP started (SSID=%s)", service::kGatewayHotspotSsid);
    return true;
}

void manage_gateway_hotspot(bool active, int64_t idle_since) {
    gpio_config_t button{};
    button.pin_bit_mask = 1ULL << kBootButton;
    button.mode = GPIO_MODE_INPUT;
    button.pull_up_en = GPIO_PULLUP_ENABLE;
    if (gpio_config(&button) != ESP_OK) {
        ESP_LOGE(kTag, "Unable to configure the BOOT button for Wi-Fi");
        return;
    }

    int64_t pressed_since = -1;
    bool button_armed = false;
    for (;;) {
        const int64_t now = esp_timer_get_time();
        if (gpio_get_level(kBootButton) != 0) {
            button_armed = true;
            pressed_since = -1;
        } else if (button_armed && pressed_since < 0) {
            pressed_since = now;
        }

        if (active) {
            size_t clients = 0;
            if (hal_wifi_get_ap_client_count(&clients) != HAL_WIFI_STATUS_OK || clients > 0) {
                idle_since = -1;
            } else if (idle_since < 0) {
                idle_since = now;
            } else if (now - idle_since >= kHotspotIdleUs &&
                       hal_wifi_set_mode(HAL_WIFI_MODE_NULL) == HAL_WIFI_STATUS_OK) {
                active = false;
                button_armed = false;
                pressed_since = -1;
                ESP_LOGI(kTag, "Wi-Fi AP stopped after ten minutes with no clients");
            }
        } else if (pressed_since >= 0 && now - pressed_since >= kBootHoldUs) {
            button_armed = false;
            pressed_since = -1;
            active = start_gateway_hotspot();
            idle_since = esp_timer_get_time();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void telemetry_task(void*) {
    if (hal_spiffs_mount_telemetry() != 0) {
        ESP_LOGE(kTag, "Telemetry partition could not be mounted");
        vTaskDelete(nullptr);
        return;
    }
    const uint64_t boot_id_high = esp_random();
    g_telemetry_log.start((boot_id_high << 32U) | esp_random());
    ESP_LOGI(kTag, "Telemetry log ready, sampling every five minutes");

    static char ntp_server[] = CONFIG_ZGW_TELEMETRY_NTP_SERVER;
    if (ntp_server[0] != '\0') {
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, ntp_server);
        esp_sntp_init();
    }

    TickType_t last_sample = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&last_sample, kTelemetrySamplePeriod);
        const int64_t now = std::time(nullptr);
        const uint64_t uptime_ms = static_cast<uint64_t>(esp_timer_get_time()) / 1000U;
        const auto result = g_telemetry_log.sample(g_registry, uptime_ms, now >= kEarliestTelemetryUnixTime ? now : 0);
        if (result == service::TelemetryLog::Result::kFull) {
            ESP_LOGW(kTag, "Telemetry log full. Export and acknowledge the pending readings to free space");
        } else if (result != service::TelemetryLog::Result::kOk && result != service::TelemetryLog::Result::kEmpty) {
            ESP_LOGW(kTag, "Telemetry sample could not be saved");
        }
    }
}

void deferred_zigbee_start_task(void* arg) {
    auto* runtime = static_cast<service::ServiceRuntime*>(arg);
    if (runtime == nullptr) {
        vTaskDelete(nullptr);
        return;
    }

    vTaskDelay(kDeferredZigbeeStartDelayTicks);
    const bool started = runtime->ensure_zigbee_started();
    ESP_LOGI(kTag, "Deferred Zigbee start after bootstrap window, started=%s", started ? "yes" : "no");
    vTaskDelete(nullptr);
}

}  // namespace

extern "C" void app_main(void) {
    // Capabilities are computed once from Kconfig/HAL truth sources and handed
    // to the service-owned RuntimeCapabilities projection before anything else
    // starts. Adapters/UI must consult g_runtime.capabilities() rather than
    // reading Kconfig or probing HAL weak symbols themselves.
    service::RuntimeCapabilities caps{};
    caps.standalone_wifi = kStandaloneWifi;
#if CONFIG_ZGW_ZIGBEE_ENABLED
    caps.zigbee_available = true;
#endif
#if CONFIG_ZGW_MQTT_TRANSPORT_ENABLED
    caps.mqtt_available = !kStandaloneWifi;
#endif
    caps.matter_target_available = hal_matter_available();
#if CONFIG_ZGW_OTA_ENABLED
    caps.ota_available = true;
#endif
#if CONFIG_ZGW_RCP_TARGET_BACKEND_UART
    caps.rcp_update_available = true;
#endif
    g_runtime.set_capabilities(caps);

    if (!g_runtime.initialize_hal_adapter()) {
        ESP_LOGE(kTag, "HAL adapter init failed");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    const auto autoconnect_result =
        g_runtime.autoconnect_from_saved_credentials();

    const bool should_start_provisioning_ap = kStandaloneWifi ||
        autoconnect_result == service::ServiceRuntime::BootAutoconnectResult::kCredentialsMissing ||
        autoconnect_result == service::ServiceRuntime::BootAutoconnectResult::kConnectFailed;
    bool hotspot_started = false;
    int64_t hotspot_started_at = 0;
    if (should_start_provisioning_ap) {
        hotspot_started = start_gateway_hotspot();
        hotspot_started_at = esp_timer_get_time();
        if (!hotspot_started && !kStandaloneWifi) {
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
    } else {
        ESP_LOGI(kTag, "Wi-Fi AP skipped: saved credentials available and autoconnect started");
    }

    if (hal_mdns_start(kGatewayHostName) != 0) {
        ESP_LOGE(kTag, "mDNS start failed for host '%s'", kGatewayHostName);
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    ESP_LOGI(kTag, "mDNS started: http://%s.local", kGatewayHostName);

    switch (autoconnect_result) {
        case service::ServiceRuntime::BootAutoconnectResult::kCredentialsMissing:
            ESP_LOGI(kTag, "%s", kStandaloneWifi ? "Standalone Wi-Fi mode" : "No saved Wi-Fi credentials, AP-only mode");
            break;
        case service::ServiceRuntime::BootAutoconnectResult::kConnectStarted:
            ESP_LOGI(kTag, "Auto-connect started from saved credentials");
            break;
        case service::ServiceRuntime::BootAutoconnectResult::kConnectFailed:
        default:
            ESP_LOGW(kTag, "Auto-connect failed from saved credentials");
            break;
    }

    if (!g_runtime.start()) {
        const service::ConfigManager::LoadReport& config_report = g_runtime.config_load_report();
        ESP_LOGE(
            kTag,
            "Service runtime start failed (config bootstrap status=%u from_schema=%" PRIu32 " to_schema=%" PRIu32 ")",
            static_cast<unsigned>(config_report.status),
            config_report.from_schema_version,
            config_report.to_schema_version);
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    const service::ConfigManager::LoadReport& config_report = g_runtime.config_load_report();
    if (config_report.status == service::ConfigManager::LoadStatus::kMigrated) {
        ESP_LOGI(
            kTag,
            "Config schema migration applied (%" PRIu32 " -> %" PRIu32 ")",
            config_report.from_schema_version,
            config_report.to_schema_version);
    } else if (config_report.status == service::ConfigManager::LoadStatus::kFreshInstall) {
        ESP_LOGI(kTag, "Config schema initialized for fresh install (%" PRIu32 ")", config_report.to_schema_version);
    }
    if (config_report.schema_repair_persist_failed) {
        ESP_LOGW(
            kTag,
            "Config schema repair could not be persisted (from_schema=%" PRIu32 " to_schema=%" PRIu32 ")",
            config_report.from_schema_version,
            config_report.to_schema_version);
    }

    if (xTaskCreate(&telemetry_task, "telemetry", 6144U, nullptr, 3U, nullptr) != pdPASS) {
        ESP_LOGE(kTag, "Telemetry task creation failed");
    }

    if (!caps.mqtt_available) {
        ESP_LOGI(kTag, "MQTT bridge unavailable in this Wi-Fi mode or build");
    } else {
        g_mqtt.attach_runtime(&g_runtime);
        if (!g_mqtt.start()) {
            ESP_LOGE(kTag, "MQTT bridge start failed");
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
    }

    if (!g_web_server.start()) {
        ESP_LOGE(kTag, "Web server start failed");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    if (!caps.matter_target_available) {
        ESP_LOGI(kTag, "Matter bridge not started: capability unavailable (target adapter not linked)");
    } else {
        g_matter.attach_runtime(&g_runtime);
        if (!g_matter.start()) {
            ESP_LOGE(kTag, "Matter bridge start failed");
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
    }

    if (!caps.zigbee_available) {
        ESP_LOGW(kTag, "Zigbee not started: capability unavailable (CONFIG_ZGW_ZIGBEE_ENABLED=n)");
    } else {
        TaskHandle_t deferred_zigbee_task = nullptr;
        if (xTaskCreate(
                &deferred_zigbee_start_task,
                kDeferredZigbeeTaskName,
                kDeferredZigbeeTaskStackSize,
                &g_runtime,
                kDeferredZigbeeTaskPriority,
                &deferred_zigbee_task) != pdPASS) {
            ESP_LOGE(kTag, "Deferred Zigbee start task creation failed");
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
    }

#if CONFIG_ZGW_OTA_ENABLED && CONFIG_ZGW_OTA_BOOT_CONFIRM_ENABLED
    switch (service::confirm_pending_ota_image()) {
        case service::OtaBootConfirmResult::kNotRequired:
            break;
        case service::OtaBootConfirmResult::kConfirmed:
            ESP_LOGI(kTag, "OTA image confirmation completed");
            break;
        case service::OtaBootConfirmResult::kFailed:
        default:
            ESP_LOGE(kTag, "OTA boot confirmation failed");
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
            break;
    }
#endif
    if (kStandaloneWifi) {
        manage_gateway_hotspot(hotspot_started, hotspot_started_at);
    }
}
