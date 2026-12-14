/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>

namespace core {
class CoreRegistry;
}

namespace service {

class TelemetryLog {
public:
    enum class Result { kOk, kEmpty, kUnavailable, kFull, kConflict, kIoError, kTransferFailed };
    using BeginDownload = bool (*)(void* context, const char* batch_id);
    using WriteChunk = bool (*)(void* context, const char* data, std::size_t size);

    static constexpr std::size_t kBatchIdLength = 24;

    TelemetryLog(const char* active_path, const char* export_path) noexcept;
    void start(uint64_t boot_id) noexcept;
    Result sample(const core::CoreRegistry& registry, uint64_t uptime_ms, int64_t unix_time) noexcept;
    Result download(void* context, BeginDownload begin, WriteChunk write) noexcept;
    Result acknowledge(const char* batch_id) noexcept;

private:
    const char* active_path_;
    const char* export_path_;
    std::mutex storage_mutex_;
    std::mutex export_mutex_;
    uint64_t boot_id_{0};
    uint32_t next_batch_{0};
    bool ready_{false};
};

}  // namespace service
