/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#include <atomic>
#include <cstdint>
#include <type_traits>

#include "core_registry.hpp"

namespace service {

class StatePersistenceCoordinator {
public:
    enum class FlushResult : uint8_t {
        kNoop = 0,
        kFlushed,
        kFailed,
    };

    explicit StatePersistenceCoordinator(core::CoreRegistry& registry) noexcept;

    void mark_restore_pending() noexcept;
    bool consume_restore_pending() noexcept;
    void note_persist_state_requested() noexcept;
    FlushResult flush_if_needed() noexcept;
    bool persist_current_core_state() noexcept;
    bool restore_persisted_core_state() noexcept;

private:
    struct PersistedCoreStateV1 {
        uint32_t magic{0};
        uint32_t version{0};
        core::CoreState state{};
    };
    static_assert(std::is_trivially_copyable_v<PersistedCoreStateV1>);
    static_assert(sizeof(PersistedCoreStateV1) == sizeof(core::CoreState) + sizeof(uint32_t) * 2U);

    core::CoreRegistry* registry_{nullptr};
    PersistedCoreStateV1 persisted_core_state_{};
    std::atomic<bool> restore_core_state_pending_{false};
    std::atomic<bool> persist_core_state_pending_{false};
};

}  // namespace service
