/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

#include "core_registry.hpp"
#include "telemetry_log.hpp"

namespace {

struct Download {
    std::string id;
    std::string csv;
    bool fail{false};
};

bool begin(void* context, const char* id) {
    static_cast<Download*>(context)->id = id;
    return true;
}

bool write(void* context, const char* data, std::size_t length) {
    auto& download = *static_cast<Download*>(context);
    if (download.fail) {
        return false;
    }
    download.csv.append(data, length);
    return true;
}

}  // namespace

int main() {
    using Result = service::TelemetryLog::Result;
    char directory[] = "/tmp/zigbee-telemetry-test-XXXXXX";
    assert(mkdtemp(directory) != nullptr);
    const std::string active_path = std::string(directory) + "/active";
    const std::string export_path = std::string(directory) + "/export";
    service::TelemetryLog log(active_path.c_str(), export_path.c_str());
    Download empty{};
    assert(log.download(&empty, begin, write) == Result::kUnavailable);
    log.start(1U);
    assert(log.download(&empty, begin, write) == Result::kEmpty);

    core::CoreRegistry registry;
    assert(log.sample(registry, 300000, 0) == Result::kEmpty);
    core::CoreState state{};
    auto& sensor = state.devices[0];
    assert(core::DeviceId::parse("0123456789abcdef", 16, &sensor.device_id));
    sensor.has_temperature = true;
    sensor.temperature_centi_c = -125;
    sensor.has_humidity = true;
    sensor.humidity_centi_percent = 4750;
    sensor.online = true;
    assert(registry.publish(state));
    assert(log.sample(registry, 300000, 0) == Result::kOk);

    auto* file = std::fopen(active_path.c_str(), "ab");
    assert(file != nullptr);
    assert(std::fputs("interrupted", file) >= 0);
    assert(std::fclose(file) == 0);

    Download failed{};
    failed.fail = true;
    assert(log.download(&failed, begin, write) == Result::kTransferFailed);
    assert(failed.id.size() == service::TelemetryLog::kBatchIdLength);

    // A new boot can retry the same sealed export while appending new samples.
    service::TelemetryLog restarted(active_path.c_str(), export_path.c_str());
    restarted.start(2U);
    sensor.online = false;
    sensor.has_humidity = false;
    assert(registry.publish(state));
    assert(restarted.sample(registry, 300000, 1797242400) == Result::kOk);
    Download retry{};
    assert(restarted.download(&retry, begin, write) == Result::kOk);
    assert(retry.id == failed.id);
    assert(retry.csv.find("0123456789abcdef,0000000000000001,300000,,-125,4750,0\n") != std::string::npos);
    assert(retry.csv.find("interrupted") == std::string::npos);
    assert(retry.csv.find("1797242400") == std::string::npos);
    assert(restarted.acknowledge("wrong") == Result::kConflict);
    assert(restarted.acknowledge(retry.id.c_str()) == Result::kOk);

    Download second{};
    assert(restarted.download(&second, begin, write) == Result::kOk);
    assert(second.id != retry.id);
    assert(second.csv.find("0123456789abcdef,0000000000000002,300000,1797242400,-125,,1\n") != std::string::npos);
    assert(restarted.acknowledge(retry.id.c_str()) == Result::kConflict);
    assert(restarted.acknowledge(second.id.c_str()) == Result::kOk);
    assert(restarted.download(&empty, begin, write) == Result::kEmpty);
    assert(rmdir(directory) == 0);
}
