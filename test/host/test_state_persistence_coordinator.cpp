/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>

#include "core_registry.hpp"
#include "state_persistence_coordinator.hpp"

int main() {
    core::CoreRegistry registry;
    service::StatePersistenceCoordinator persistence(registry);

    persistence.mark_restore_pending();
    assert(persistence.consume_restore_pending());
    assert(!persistence.consume_restore_pending());

    core::CoreState state{};
    state.device_count = 1U;
    state.revision = 1U;
    state.network_connected = true;
    state.last_command_status = 1U;
    state.devices[0].online = true;
    state.devices[0].short_addr = 0x4411;
    state.devices[0].temperature_centi_c = 2150;
    state.devices[0].has_temperature = true;
    state.devices[0].humidity_centi_percent = 4750;
    state.devices[0].has_humidity = true;
    assert(registry.publish(state));
    persistence.note_persist_state_requested();
    assert(persistence.flush_if_needed() == service::StatePersistenceCoordinator::FlushResult::kFlushed);
    assert(persistence.flush_if_needed() == service::StatePersistenceCoordinator::FlushResult::kNoop);

    core::CoreRegistry restored_registry;
    service::StatePersistenceCoordinator restored_persistence(restored_registry);
    assert(restored_persistence.restore_persisted_core_state());
    const core::CoreState restored = restored_registry.snapshot_copy();
    assert(restored.device_count == 1U);
    assert(restored.devices[0].short_addr == 0x4411);
    assert(restored.devices[0].has_temperature && restored.devices[0].temperature_centi_c == 2150);
    assert(restored.devices[0].has_humidity && restored.devices[0].humidity_centi_percent == 4750);
    assert(!restored.network_connected);
    assert(restored.last_command_status == 0U);
    return 0;
}
