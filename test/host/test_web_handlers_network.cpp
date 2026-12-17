/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>
#include <algorithm>

#include "core_registry.hpp"
#include "effect_executor.hpp"
#include "service_runtime.hpp"
#include "web_handler_common.hpp"

// Mocks for ESP-IDF components not available on host
#ifndef ESP_PLATFORM
#define ESP_LOGI(tag, fmt, ...) printf("I (%s) " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) printf("W (%s) " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) printf("E (%s) " fmt "\n", tag, ##__VA_ARGS__)

extern "C" int64_t esp_timer_get_time() {
    return 1000000LL; // 1 second in microseconds
}
#endif

std::string g_last_response;
std::vector<std::string> g_chunks;
std::string g_query_string;
std::string g_request_body;
std::string g_last_status;
std::string g_content_type;

extern "C" esp_err_t httpd_req_get_hdr_value_str(httpd_req_t*, const char* name, char* out, size_t size) {
    if (std::strcmp(name, "Content-Type") != 0 || g_content_type.empty() || g_content_type.size() >= size) {
        return ESP_FAIL;
    }
    std::memcpy(out, g_content_type.c_str(), g_content_type.size() + 1);
    return ESP_OK;
}

extern "C" esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *type) {
    (void)r; (void)type;
    return ESP_OK;
}

extern "C" esp_err_t httpd_resp_send(httpd_req_t *r, const char *buf, ssize_t len) {
    (void)r;
    g_last_response = (len == HTTPD_RESP_USE_STRLEN) ? buf : std::string(buf, len);
    return ESP_OK;
}

extern "C" esp_err_t httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t *uri_handler) {
    (void)handle; (void)uri_handler;
    return ESP_OK;
}

extern "C" esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *status) {
    (void)r; (void)status;
    g_last_status = status ? status : "";
    return ESP_OK;
}

extern "C" int httpd_req_recv(httpd_req_t *r, char *buf, size_t len) {
    (void)r;
    if (g_request_body.empty()) return 0;
    size_t to_copy = std::min(len, g_request_body.length());
    std::memcpy(buf, g_request_body.c_str(), to_copy);
    g_request_body.erase(0, to_copy);
    return (int)to_copy;
}

extern "C" esp_err_t httpd_resp_send_chunk(httpd_req_t *r, const char *buf, ssize_t len) {
    (void)r;
    if (buf == nullptr) return ESP_OK;
    g_chunks.push_back((len == HTTPD_RESP_USE_STRLEN) ? buf : std::string(buf, len));
    return ESP_OK;
}

extern "C" esp_err_t httpd_req_get_url_query_str(httpd_req_t *r, char *buf, size_t len) {
    (void)r;
    if (g_query_string.length() >= len) return ESP_FAIL;
    std::strncpy(buf, g_query_string.c_str(), len);
    return ESP_OK;
}

extern "C" esp_err_t httpd_query_key_value(const char *qry, const char *key, char *val, size_t len) {
    std::string q(qry);
    std::string k(key);
    size_t pos = q.find(k + "=");
    if (pos == std::string::npos) return ESP_FAIL;
    size_t start = pos + k.length() + 1;
    size_t end = q.find('&', start);
    std::string value = q.substr(start, end - start);
    if (value.length() >= len) return ESP_FAIL;
    std::strncpy(val, value.c_str(), len);
    return ESP_OK;
}

// Include implementation to access anonymous namespace
#include "../../components/web_ui/web_handlers_network.cpp"
#include "hal_wifi.h"
#include "hal_nvs.h"

namespace {

uint32_t extract_request_id(const std::string& response) {
    const std::string token = "\"request_id\":";
    const std::size_t pos = response.find(token);
    assert(pos != std::string::npos);
    const std::size_t start = pos + token.size();
    std::size_t end = start;
    while (end < response.size() && std::isdigit(static_cast<unsigned char>(response[end])) != 0) {
        ++end;
    }
    assert(end > start);
    return static_cast<uint32_t>(std::stoul(response.substr(start, end - start)));
}

}  // namespace

int main() {
    core::CoreRegistry registry;
    service::EffectExecutor effect_executor;
    service::ServiceRuntime runtime(registry, effect_executor);
    
    uint32_t current_time = 1000;
    runtime.tick(current_time);
    assert(runtime.initialize_hal_adapter());

    std::atomic<uint32_t> next_id{100};
    web_ui::WebRouteContext route_ctx;
    route_ctx.runtime = &runtime;
    route_ctx.next_correlation_id = &next_id;

    httpd_req_t req;
    req.user_ctx = &route_ctx;

    
    g_last_response.clear();
    esp_err_t err = web_ui::network_scan_get_handler(&req);
    assert(err == ESP_OK);
    const uint32_t scan_request_id = extract_request_id(g_last_response);
    assert(g_last_response.find("\"operation\":\"scan\"") != std::string::npos);

    
    runtime.process_pending();

    
    g_query_string = "request_id=" + std::to_string(scan_request_id);
    g_chunks.clear();
    err = web_ui::network_result_get_handler(&req);
    assert(err == ESP_OK);

    std::string full_response;
    for (const auto& chunk : g_chunks) full_response += chunk;
    
    assert(full_response.find("\"ready\":true") != std::string::npos);
    assert(full_response.find("\"ok\":true") != std::string::npos);
    assert(full_response.find("HomeWiFi") != std::string::npos);
    assert(full_response.find("OfficeWiFi") != std::string::npos);

    
    g_request_body = "{\"ssid\": \"\"}";
    assert(g_request_body.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
    req.content_len = static_cast<int>(g_request_body.size());
    g_last_response.clear();
    g_last_status.clear();
    
    err = web_ui::network_connect_post_handler(&req);
    assert(err == ESP_OK);
    assert(g_last_status == "400 Bad Request");
    assert(g_last_response.find("\"error\":\"invalid_ssid\"") != std::string::npos);

    
    const char* test_ssid = "TestWiFi";
    g_request_body = "{\"ssid\": \"TestWiFi\", \"password\": \"pass123\", \"save_credentials\": false}";
    assert(g_request_body.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
    req.content_len = static_cast<int>(g_request_body.size());
    g_last_response.clear();
    g_last_status.clear();
    
    
    err = web_ui::network_connect_post_handler(&req);
    assert(err == ESP_OK);
    assert(g_last_status == "202 Accepted");
    assert(g_last_response.find("\"accepted\":true") != std::string::npos);
    const uint32_t connect_request_id = extract_request_id(g_last_response);

    
    runtime.process_pending();
    runtime.tick(current_time + 1000);
    
    service::NetworkResult connect_result{};
    assert(runtime.take_network_result(connect_request_id, &connect_result));
    assert(connect_result.operation == service::NetworkOperationType::kConnect);
    assert(connect_result.status == service::NetworkOperationStatus::kOk);
    assert(std::strcmp(connect_result.ssid, test_ssid) == 0);

    
    assert(hal_nvs_init() == HAL_NVS_STATUS_OK); 
    
    (void)hal_nvs_set_str("wifi_ssid", "");
    (void)hal_nvs_set_str("wifi_password", "");
    g_last_response.clear();
    err = web_ui::network_credentials_status_get_handler(&req);
    assert(err == ESP_OK);
    const uint32_t credentials_request_id = extract_request_id(g_last_response);

    runtime.process_pending();

    g_query_string = "request_id=" + std::to_string(credentials_request_id);
    g_last_response.clear();
    err = web_ui::network_result_get_handler(&req);
    assert(err == ESP_OK);
    
    assert(g_last_response.find("\"operation\":\"credentials_status\"") != std::string::npos);
    assert(g_last_response.find("\"saved\":false") != std::string::npos);
    assert(g_last_response.find("\"has_password\":false") != std::string::npos);

    
    assert(hal_nvs_set_str("wifi_ssid", "SavedWiFi") == HAL_NVS_STATUS_OK);
    assert(hal_nvs_set_str("wifi_password", "secret123") == HAL_NVS_STATUS_OK);
    
    err = web_ui::network_credentials_status_get_handler(&req);
    assert(err == ESP_OK);
    const uint32_t saved_credentials_request_id = extract_request_id(g_last_response);

    runtime.process_pending();

    g_query_string = "request_id=" + std::to_string(saved_credentials_request_id);
    g_last_response.clear();
    err = web_ui::network_result_get_handler(&req);
    assert(err == ESP_OK);
    
    assert(g_last_response.find("\"saved\":true") != std::string::npos);
    assert(g_last_response.find("\"has_password\":true") != std::string::npos);
    assert(g_last_response.find("\"ssid\":\"SavedWiFi\"") != std::string::npos);

    
    g_query_string = "request_id=abc"; 
    g_last_response.clear();
    g_last_status.clear();
    err = web_ui::network_result_get_handler(&req);
    assert(err == ESP_OK);
    assert(g_last_status == "400 Bad Request");
    assert(g_last_response.find("\"error\":\"invalid_request_id\"") != std::string::npos);

    g_query_string = ""; 
    g_last_response.clear();
    g_last_status.clear();
    err = web_ui::network_result_get_handler(&req);
    assert(err == ESP_OK);
    assert(g_last_status == "400 Bad Request");
    assert(g_last_response.find("\"error\":\"invalid_request_id\"") != std::string::npos);

    assert(web_ui::network_mqtt_post_handler(&req) == ESP_OK);
    assert(g_last_status == "503 Service Unavailable");
    service::RuntimeCapabilities capabilities{};
    capabilities.mqtt_available = true;
    runtime.set_capabilities(capabilities);
    assert(runtime.mqtt_requested());

    g_request_body = "{\"enabled\":false}";
    req.content_len = static_cast<int>(g_request_body.size());
    assert(web_ui::network_mqtt_post_handler(&req) == ESP_OK);
    assert(g_last_status == "202 Accepted");
    const uint32_t mqtt_request_id = extract_request_id(g_last_response);
    runtime.process_pending();
    assert(!runtime.mqtt_requested());

    g_query_string = "request_id=" + std::to_string(mqtt_request_id);
    assert(web_ui::network_result_get_handler(&req) == ESP_OK);
    assert(g_last_response == "{\"ready\":true,\"ok\":true,\"operation\":\"set_mqtt_enabled\"}");
    assert(web_ui::network_get_handler(&req) == ESP_OK);
    assert(g_last_response.find("\"available\":true,\"requested\":false") != std::string::npos);

    service::ServiceRuntime restarted(registry, effect_executor);
    restarted.set_capabilities(capabilities);
    assert(restarted.initialize_hal_adapter());
    assert(!restarted.mqtt_requested());
    assert(restarted.post_network_mqtt_enabled(700, true));
    restarted.process_pending();
    assert(restarted.mqtt_requested());
    uint32_t saved_mqtt = 0;
    assert(hal_nvs_get_u32(service::NetworkManager::kMqttEnabledKey, &saved_mqtt) == HAL_NVS_STATUS_OK);
    assert(saved_mqtt == 1);

    capabilities.standalone_wifi = true;
    restarted.set_capabilities(capabilities);
    assert(restarted.initialize_hal_adapter());
    assert(restarted.ensure_zigbee_started());
    assert(!restarted.post_network_scan(701));
    assert(!restarted.post_network_connect(702, "TestWiFi", "secret123", true));
    assert(restarted.autoconnect_from_saved_credentials() == service::ConnectivityAutoconnectResult::kCredentialsMissing);
    route_ctx.runtime = &restarted;
    assert(web_ui::network_hotspot_password_post_handler(&req) == ESP_OK);
    assert(g_last_status == "415 Unsupported Media Type");
    g_content_type = "application/octet-stream";

    const auto change_password = [&](const char* body) {
        g_request_body = body;
        req.content_len = static_cast<int>(g_request_body.size());
        assert(web_ui::network_hotspot_password_post_handler(&req) == ESP_OK);
        assert(g_last_status == "202 Accepted");
        g_query_string = "request_id=" + std::to_string(extract_request_id(g_last_response));
        restarted.process_pending();
        assert(web_ui::network_result_get_handler(&req) == ESP_OK);
    };
    change_password("incorrect\nmy-new-password");
    assert(g_last_response.find("incorrect_hotspot_password") != std::string::npos);
    change_password("bluenote\nmy-new-password");
    assert(g_last_response.find("\"ok\":true") != std::string::npos);
    char hotspot_password[service::kHotspotPasswordCapacity]{};
    assert(service::ConnectivityManager::load_hotspot_password(hotspot_password));
    assert(std::strcmp(hotspot_password, "my-new-password") == 0);

    printf("All network handler tests passed!\n");
    return 0;
}
