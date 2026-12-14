/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cstring>

#include "esp_http_server.h"
#include "sdkconfig.h"
#include "telemetry_log.hpp"
#include "web_handler_common.hpp"
#include "web_routes.hpp"

namespace web_ui {
namespace {

using Result = service::TelemetryLog::Result;
constexpr char kBatchHeader[] = "X-Telemetry-Batch";
#ifdef CONFIG_ZGW_TELEMETRY_EXPORT_TOKEN
constexpr char kBearer[] = "Bearer " CONFIG_ZGW_TELEMETRY_EXPORT_TOKEN;
#else
constexpr char kBearer[] = "Bearer ";
#endif
constexpr std::size_t kTokenLength = sizeof(kBearer) - sizeof("Bearer ");

bool authorized(httpd_req_t* request) noexcept {
    if (kTokenLength < 32 || kTokenLength > 128) {
        (void)send_json_error(request, "503 Service Unavailable", "telemetry_token_not_configured");
        return false;
    }

    char header[sizeof(kBearer)]{};
    if (httpd_req_get_hdr_value_str(request, "Authorization", header, sizeof(header)) == ESP_OK) {
        unsigned char difference = 0;
        for (std::size_t i = 0; i < sizeof(kBearer); ++i) {
            difference |= static_cast<unsigned char>(header[i] ^ kBearer[i]);
        }
        if (difference == 0) {
            return true;
        }
    }
    (void)httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
    (void)send_json_error(request, "401 Unauthorized", "telemetry_unauthorized");
    return false;
}

bool begin_download(void* context, const char* id) noexcept {
    auto* request = static_cast<httpd_req_t*>(context);
    return httpd_resp_set_type(request, "text/csv; charset=utf-8") == ESP_OK &&
           httpd_resp_set_hdr(request, "Cache-Control", "no-store") == ESP_OK &&
           httpd_resp_set_hdr(request, "Content-Disposition", "attachment; filename=telemetry.csv") == ESP_OK &&
           httpd_resp_set_hdr(request, kBatchHeader, id) == ESP_OK;
}

bool send_chunk(void* context, const char* data, std::size_t length) noexcept {
    return httpd_resp_send_chunk(static_cast<httpd_req_t*>(context), data, length) == ESP_OK;
}

esp_err_t send_result(httpd_req_t* request, Result result) noexcept {
    switch (result) {
        case Result::kOk:
        case Result::kEmpty:
            (void)httpd_resp_set_hdr(request, "Cache-Control", "no-store");
            (void)httpd_resp_set_status(request, "204 No Content");
            return httpd_resp_send(request, nullptr, 0);
        case Result::kConflict:
            return send_json_error(request, "409 Conflict", "telemetry_batch_mismatch");
        case Result::kUnavailable:
            return send_json_error(request, "503 Service Unavailable", "telemetry_storage_unavailable");
        case Result::kTransferFailed:
            // An incomplete chunked response lets the client detect a truncated export.
            return ESP_FAIL;
        default:
            return send_json_error(request, "500 Internal Server Error", "telemetry_storage_error");
    }
}

esp_err_t download_handler(httpd_req_t* request) {
    if (!authorized(request)) {
        return ESP_OK;
    }
    auto* log = static_cast<WebRouteContext*>(request->user_ctx)->telemetry_log;
    const Result result = log->download(request, begin_download, send_chunk);
    return result == Result::kOk ? httpd_resp_send_chunk(request, nullptr, 0) : send_result(request, result);
}

esp_err_t acknowledge_handler(httpd_req_t* request) {
    if (!authorized(request)) {
        return ESP_OK;
    }
    char id[service::TelemetryLog::kBatchIdLength + 1]{};
    if (httpd_req_get_hdr_value_str(request, kBatchHeader, id, sizeof(id)) != ESP_OK ||
        std::strspn(id, "0123456789abcdef") != service::TelemetryLog::kBatchIdLength || request->content_len != 0) {
        return send_json_error(request, "400 Bad Request", "invalid_telemetry_batch");
    }
    auto* log = static_cast<WebRouteContext*>(request->user_ctx)->telemetry_log;
    return send_result(request, log->acknowledge(id));
}

}  // namespace

bool register_telemetry_routes(void* server_handle, WebRouteContext* context) noexcept {
    httpd_uri_t download{};
    download.uri = "/api/telemetry/export";
    download.method = HTTP_GET;
    download.handler = download_handler;
    download.user_ctx = context;

    httpd_uri_t acknowledge{};
    acknowledge.uri = "/api/telemetry/ack";
    acknowledge.method = HTTP_POST;
    acknowledge.handler = acknowledge_handler;
    acknowledge.user_ctx = context;

    auto handle = static_cast<httpd_handle_t>(server_handle);
    return httpd_register_uri_handler(handle, &download) == ESP_OK &&
           httpd_register_uri_handler(handle, &acknowledge) == ESP_OK;
}

}  // namespace web_ui
