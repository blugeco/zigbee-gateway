/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include <cassert>
#include <cstring>

#include "mqtt_discovery.hpp"

int main() {
    service::MqttBridgeDeviceSnapshot device{};
    device.short_addr = 3105U;
    device.online = true;
    device.power_on = true;
    device.has_temperature = true;
    device.has_humidity = true;
    device.occupancy_state = service::DeviceOccupancyState::kOccupied;
    device.contact_state = service::DeviceContactState::kClosed;
    device.has_battery = true;

    mqtt_bridge::HomeAssistantDiscoveryMessage messages[mqtt_bridge::kMaxDiscoveryMessagesPerDevice]{};
    const std::size_t count =
        mqtt_bridge::build_homeassistant_discovery_messages(device, messages, mqtt_bridge::kMaxDiscoveryMessagesPerDevice);
    assert(count == 6U);

    bool saw_switch = false;
    bool saw_temperature = false;
    bool saw_humidity = false;
    bool saw_occupancy = false;
    bool saw_contact = false;
    bool saw_battery = false;

    for (std::size_t i = 0; i < count; ++i) {
        if (std::strstr(messages[i].topic, "homeassistant/switch/zigbee_gateway/zgw_3105_power/config") != nullptr) {
            saw_switch = true;
            assert(std::strstr(messages[i].payload, "\"command_topic\":\"zigbee-gateway/devices/3105/power/set\"") !=
                   nullptr);
        }
        if (std::strstr(messages[i].topic, "homeassistant/sensor/zigbee_gateway/zgw_3105_temperature/config") !=
            nullptr) {
            saw_temperature = true;
            assert(std::strstr(messages[i].payload, "\"device_class\":\"temperature\"") != nullptr);
        }
        if (std::strstr(messages[i].topic, "homeassistant/sensor/zigbee_gateway/zgw_3105_humidity/config") != nullptr) {
            saw_humidity = true;
            assert(std::strstr(messages[i].payload, "\"device_class\":\"humidity\"") != nullptr);
            assert(std::strstr(messages[i].payload, "\"value_template\":\"{{ value_json.humidity_percent }}\"") != nullptr);
            assert(std::strstr(messages[i].payload, "\"unit_of_measurement\":\"%\"") != nullptr);
            assert(std::strstr(messages[i].payload, "\"state_topic\":\"zigbee-gateway/devices/3105/telemetry\"") !=
                   nullptr);
        }
        if (std::strstr(messages[i].topic, "homeassistant/binary_sensor/zigbee_gateway/zgw_3105_occupancy/config") !=
            nullptr) {
            saw_occupancy = true;
            assert(std::strstr(messages[i].payload, "\"payload_on\":\"occupied\"") != nullptr);
        }
        if (std::strstr(messages[i].topic, "homeassistant/binary_sensor/zigbee_gateway/zgw_3105_contact/config") !=
            nullptr) {
            saw_contact = true;
            assert(std::strstr(messages[i].payload, "\"device_class\":\"door\"") != nullptr);
        }
        if (std::strstr(messages[i].topic, "homeassistant/sensor/zigbee_gateway/zgw_3105_battery/config") != nullptr) {
            saw_battery = true;
            assert(std::strstr(messages[i].payload, "\"device_class\":\"battery\"") != nullptr);
        }
    }

    assert(saw_switch);
    assert(saw_temperature);
    assert(saw_humidity);
    assert(saw_occupancy);
    assert(saw_contact);
    assert(saw_battery);

    service::MqttBridgeDeviceSnapshot previous = device;
    service::MqttBridgeDeviceSnapshot current = device;
    assert(!mqtt_bridge::discovery_schema_changed(previous, current));

    current.has_temperature = false;
    assert(mqtt_bridge::discovery_schema_changed(previous, current));

    current = device;
    current.has_humidity = false;
    assert(mqtt_bridge::discovery_schema_changed(previous, current));

    // A device without a humidity sensor must publish no humidity entity.
    service::MqttBridgeDeviceSnapshot temperature_only = device;
    temperature_only.has_humidity = false;
    const std::size_t temperature_only_count = mqtt_bridge::build_homeassistant_discovery_messages(
        temperature_only,
        messages,
        mqtt_bridge::kMaxDiscoveryMessagesPerDevice);
    assert(temperature_only_count == 5U);
    for (std::size_t i = 0; i < temperature_only_count; ++i) {
        assert(std::strstr(messages[i].topic, "zgw_3105_humidity") == nullptr);
    }

    // A humidity-only device (no temperature) publishes humidity but no
    // temperature entity.
    service::MqttBridgeDeviceSnapshot humidity_only = device;
    humidity_only.has_temperature = false;
    const std::size_t humidity_only_count = mqtt_bridge::build_homeassistant_discovery_messages(
        humidity_only,
        messages,
        mqtt_bridge::kMaxDiscoveryMessagesPerDevice);
    assert(humidity_only_count == 5U);
    bool humidity_only_saw_humidity = false;
    for (std::size_t i = 0; i < humidity_only_count; ++i) {
        assert(std::strstr(messages[i].topic, "zgw_3105_temperature") == nullptr);
        if (std::strstr(messages[i].topic, "homeassistant/sensor/zigbee_gateway/zgw_3105_humidity/config") != nullptr) {
            humidity_only_saw_humidity = true;
        }
    }
    assert(humidity_only_saw_humidity);

    // A capacity smaller than the full entity set must not overflow.
    const std::size_t capped_count =
        mqtt_bridge::build_homeassistant_discovery_messages(device, messages, 2U);
    assert(capped_count == 2U);

    return 0;
}
