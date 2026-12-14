/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "telemetry_log.hpp"

#include <array>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

#include "core_registry.hpp"

namespace service {
namespace {

constexpr long kLogLimitBytes = 6L * 1024 * 1024;
constexpr std::size_t kRowSize = 112;
constexpr long kBatchHeaderSize = TelemetryLog::kBatchIdLength + 1;
constexpr char kColumns[] =
    "device_id,boot_id,uptime_ms,unix_time,temperature_centi_c,humidity_centi_percent,stale\n";

struct FileCloser {
    void operator()(std::FILE* file) const noexcept { (void)std::fclose(file); }
};

using File = std::unique_ptr<std::FILE, FileCloser>;

struct Reading {
    core::DeviceId id;
    int16_t temperature;
    int16_t humidity;
    bool has_temperature;
    bool has_humidity;
    bool stale;
};

bool file_size(const char* path, long& size) noexcept {
    struct stat info{};
    if (stat(path, &info) == 0) {
        size = static_cast<long>(info.st_size);
        return true;
    }
    size = 0;
    return errno == ENOENT;
}

// Recover a partial last line after a write failure or power interruption.
bool find_append_offset(std::FILE* file, long& size) noexcept {
    if (std::fseek(file, 0, SEEK_END) != 0) {
        return false;
    }
    const long end = std::ftell(file);
    if (end < 0) {
        return false;
    }
    size = end;
    while (size > 0 && end - size < static_cast<long>(kRowSize)) {
        if (std::fseek(file, size - 1, SEEK_SET) != 0) {
            return false;
        }
        const int byte = std::fgetc(file);
        if (byte == '\n') {
            break;
        }
        if (byte == EOF) {
            return false;
        }
        --size;
    }
    if (end - size == static_cast<long>(kRowSize)) {
        return false;
    }
    if (size != end && ftruncate(fileno(file), size) != 0) {
        return false;
    }
    return std::fseek(file, size, SEEK_SET) == 0;
}

bool read_batch_id(std::FILE* file, char (&id)[TelemetryLog::kBatchIdLength + 2]) noexcept {
    if (std::fread(id, 1, kBatchHeaderSize, file) != kBatchHeaderSize || id[TelemetryLog::kBatchIdLength] != '\n') {
        return false;
    }
    id[TelemetryLog::kBatchIdLength] = '\0';
    return std::strspn(id, "0123456789abcdef") == TelemetryLog::kBatchIdLength;
}

bool append_reading(std::FILE* file, const Reading& reading, uint64_t boot_id, uint64_t uptime_ms,
                    int64_t unix_time) noexcept {
    char id[core::DeviceId::kHexLength + 1]{};
    (void)reading.id.format(id, sizeof(id));
    char utc[24]{};
    char temperature[8]{};
    char humidity[8]{};
    if (unix_time > 0) {
        std::snprintf(utc, sizeof(utc), "%" PRId64, unix_time);
    }
    if (reading.has_temperature) {
        std::snprintf(temperature, sizeof(temperature), "%d", static_cast<int>(reading.temperature));
    }
    if (reading.has_humidity) {
        std::snprintf(humidity, sizeof(humidity), "%d", static_cast<int>(reading.humidity));
    }
    return std::fprintf(file, "%s,%016" PRIx64 ",%" PRIu64 ",%s,%s,%s,%d\n",
                        id, boot_id, uptime_ms, utc, temperature, humidity, reading.stale ? 1 : 0) > 0;
}

}  // namespace

TelemetryLog::TelemetryLog(const char* active_path, const char* export_path) noexcept
    : active_path_(active_path), export_path_(export_path) {}

void TelemetryLog::start(uint64_t boot_id) noexcept {
    const std::lock_guard<std::mutex> lock(storage_mutex_);
    boot_id_ = boot_id;
    ready_ = true;
}

TelemetryLog::Result TelemetryLog::sample(const core::CoreRegistry& registry, uint64_t uptime_ms,
                                          int64_t unix_time) noexcept {
    std::array<Reading, core::kMaxDevices> readings{};
    std::size_t count = 0;
    core::CoreRegistry::SnapshotRef snapshot{};
    if (!registry.pin_current(&snapshot)) {
        return Result::kUnavailable;
    }
    for (const auto& device : snapshot.state->devices) {
        if (device.device_id.valid() && (device.has_temperature || device.has_humidity)) {
            readings[count++] = {device.device_id, device.temperature_centi_c, device.humidity_centi_percent,
                                 device.has_temperature, device.has_humidity, device.stale || !device.online};
        }
    }
    registry.release_snapshot(&snapshot);
    if (count == 0) {
        return Result::kEmpty;
    }

    const std::lock_guard<std::mutex> lock(storage_mutex_);
    if (!ready_) {
        return Result::kUnavailable;
    }
    long export_size = 0;
    long active_size = 0;
    if (!file_size(export_path_, export_size) || !file_size(active_path_, active_size)) {
        return Result::kIoError;
    }
    if (active_size + export_size + kBatchHeaderSize + static_cast<long>(count * kRowSize) > kLogLimitBytes) {
        return Result::kFull;
    }
    File file(std::fopen(active_path_, "a+b"));
    if (!file || !find_append_offset(file.get(), active_size)) {
        return Result::kIoError;
    }
    if (active_size == 0 && std::fprintf(file.get(), "%016" PRIx64 "%08" PRIx32 "\n", boot_id_, ++next_batch_) !=
                                kBatchHeaderSize) {
        return Result::kIoError;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!append_reading(file.get(), readings[i], boot_id_, uptime_ms, unix_time)) {
            return Result::kIoError;
        }
    }
    if (std::fflush(file.get()) != 0 || fsync(fileno(file.get())) != 0) {
        return Result::kIoError;
    }
    return std::fclose(file.release()) == 0 ? Result::kOk : Result::kIoError;
}

TelemetryLog::Result TelemetryLog::download(void* context, BeginDownload begin, WriteChunk write) noexcept {
    const std::lock_guard<std::mutex> export_lock(export_mutex_);
    File file;
    {
        const std::lock_guard<std::mutex> lock(storage_mutex_);
        if (!ready_) {
            return Result::kUnavailable;
        }
        file.reset(std::fopen(export_path_, "rb"));
        if (!file) {
            if (errno != ENOENT) {
                return Result::kIoError;
            }
            File active(std::fopen(active_path_, "r+b"));
            if (!active) {
                return errno == ENOENT ? Result::kEmpty : Result::kIoError;
            }
            long size = 0;
            if (!find_append_offset(active.get(), size)) {
                return Result::kIoError;
            }
            if (size <= kBatchHeaderSize) {
                return Result::kEmpty;
            }
            if (fsync(fileno(active.get())) != 0 || std::fclose(active.release()) != 0 ||
                std::rename(active_path_, export_path_) != 0) {
                return Result::kIoError;
            }
            file.reset(std::fopen(export_path_, "rb"));
        }
    }
    char id[kBatchIdLength + 2]{};
    if (!file || !read_batch_id(file.get(), id)) {
        return Result::kIoError;
    }
    if (!begin(context, id) || !write(context, kColumns, sizeof(kColumns) - 1)) {
        return Result::kTransferFailed;
    }
    char chunk[1024];
    while (const std::size_t size = std::fread(chunk, 1, sizeof(chunk), file.get())) {
        if (!write(context, chunk, size)) {
            return Result::kTransferFailed;
        }
    }
    return std::ferror(file.get()) ? Result::kTransferFailed : Result::kOk;
}

TelemetryLog::Result TelemetryLog::acknowledge(const char* batch_id) noexcept {
    const std::lock_guard<std::mutex> export_lock(export_mutex_);
    const std::lock_guard<std::mutex> lock(storage_mutex_);
    if (!ready_) {
        return Result::kUnavailable;
    }
    File file(std::fopen(export_path_, "rb"));
    if (!file) {
        return errno == ENOENT ? Result::kConflict : Result::kIoError;
    }
    char id[kBatchIdLength + 2]{};
    if (!read_batch_id(file.get(), id)) {
        return Result::kIoError;
    }
    if (std::strcmp(batch_id, id) != 0) {
        return Result::kConflict;
    }
    if (std::fclose(file.release()) != 0 || std::remove(export_path_) != 0) {
        return Result::kIoError;
    }
    return Result::kOk;
}

}  // namespace service
