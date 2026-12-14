/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#include "hal_spiffs.h"

#ifdef ESP_PLATFORM
#include <stdbool.h>

#include "esp_err.h"
#include "esp_partition.h"
#include "esp_spiffs.h"
#endif

int hal_spiffs_mount(void) {
#ifdef ESP_PLATFORM
    static bool s_spiffs_mounted = false;

    if (s_spiffs_mounted) {
        return 0;
    }

    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = 0,
        .max_files = 4,
        .format_if_mount_failed = false,
    };

    const esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        s_spiffs_mounted = true;
        return 0;
    }

    return -1;
#else
    return 0;
#endif
}

int hal_spiffs_mount_telemetry(void) {
#ifdef ESP_PLATFORM
    esp_vfs_spiffs_conf_t conf = {
        .base_path = HAL_TELEMETRY_MOUNT_PATH,
        .partition_label = "telemetry",
        .max_files = 3,
        .format_if_mount_failed = false,
    };
    if (esp_spiffs_mounted(conf.partition_label) || esp_vfs_spiffs_register(&conf) == ESP_OK) {
        return 0;
    }

    // Initialise new flash only. A mount error on used flash must preserve the log.
    const esp_partition_t* partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, conf.partition_label);
    if (partition == NULL) {
        return -1;
    }
    uint32_t words[64];
    for (size_t offset = 0; offset < partition->size; offset += sizeof(words)) {
        if (esp_partition_read(partition, offset, words, sizeof(words)) != ESP_OK) {
            return -1;
        }
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
            if (words[i] != UINT32_MAX) {
                return -1;
            }
        }
    }
    conf.format_if_mount_failed = true;
    return esp_vfs_spiffs_register(&conf) == ESP_OK ? 0 : -1;
#else
    return -1;
#endif
}
