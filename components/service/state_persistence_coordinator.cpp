/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "state_persistence_coordinator.hpp"

#include "hal_nvs.h"
#include "log_tags.h"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

namespace service {

namespace {

#ifdef ESP_PLATFORM
constexpr const char* kTag = LOG_TAG_SERVICE_RUNTIME;
#define SPC_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#define SPC_LOGW(...) ESP_LOGW(kTag, __VA_ARGS__)
#else
#define SPC_LOGI(...) ((void)0)
#define SPC_LOGW(...) ((void)0)
#endif

constexpr const char* kPersistedCoreStateKey = "core_state_v1";
constexpr uint32_t kPersistedCoreStateMagic = 0x43535445U;  // "CSTE"
constexpr uint32_t kPersistedCoreStateVersion = 1U;

}  // namespace

StatePersistenceCoordinator::StatePersistenceCoordinator(core::CoreRegistry& registry) noexcept : registry_(&registry) {}

void StatePersistenceCoordinator::mark_restore_pending() noexcept {
    restore_core_state_pending_.store(true, std::memory_order_release);
}

bool StatePersistenceCoordinator::consume_restore_pending() noexcept {
    return restore_core_state_pending_.exchange(false, std::memory_order_acq_rel);
}

void StatePersistenceCoordinator::note_persist_state_requested() noexcept {
    persist_core_state_pending_.store(true, std::memory_order_release);
}

StatePersistenceCoordinator::FlushResult StatePersistenceCoordinator::flush_if_needed() noexcept {
    if (!persist_core_state_pending_.exchange(false, std::memory_order_acq_rel)) {
        return FlushResult::kNoop;
    }
    return persist_current_core_state() ? FlushResult::kFlushed : FlushResult::kFailed;
}

bool StatePersistenceCoordinator::persist_current_core_state() noexcept {
    core::CoreRegistry::SnapshotRef snapshot{};
    if (!registry_->pin_current(&snapshot)) {
        return false;
    }

    persisted_core_state_.magic = kPersistedCoreStateMagic;
    persisted_core_state_.version = kPersistedCoreStateVersion;
    persisted_core_state_.state = *snapshot.state;
    registry_->release_snapshot(&snapshot);

    return hal_nvs_set_blob(kPersistedCoreStateKey, &persisted_core_state_, sizeof(persisted_core_state_)) == HAL_NVS_STATUS_OK;
}

bool StatePersistenceCoordinator::restore_persisted_core_state() noexcept {
    uint32_t persisted_len = 0U;
    const hal_nvs_status_t status = hal_nvs_get_blob(
        kPersistedCoreStateKey, &persisted_core_state_, sizeof(persisted_core_state_), &persisted_len);
    if (status == HAL_NVS_STATUS_NOT_FOUND) {
        return false;
    }
    if (status != HAL_NVS_STATUS_OK || persisted_len != sizeof(persisted_core_state_) ||
        persisted_core_state_.magic != kPersistedCoreStateMagic || persisted_core_state_.version != kPersistedCoreStateVersion) {
        SPC_LOGW("Persisted CoreState restore skipped: status=%d len=%u", static_cast<int>(status), persisted_len);
        return false;
    }

    core::CoreState& restored = persisted_core_state_.state;
    if (restored.device_count == 0U) {
        return false;
    }
    restored.network_connected = false;
    restored.last_command_status = 0U;

    if (!registry_->publish(restored)) {
        SPC_LOGW("Persisted CoreState restore failed: registry publish rejected");
        return false;
    }

    SPC_LOGI(
        "Restored persisted CoreState devices=%u revision=%lu",
        static_cast<unsigned>(restored.device_count),
        static_cast<unsigned long>(restored.revision));
    return true;
}

}  // namespace service
