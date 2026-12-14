/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Alex.K. */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

int hal_spiffs_mount(void);
#define HAL_TELEMETRY_MOUNT_PATH "/telemetry"
int hal_spiffs_mount_telemetry(void);

#ifdef __cplusplus
}
#endif
