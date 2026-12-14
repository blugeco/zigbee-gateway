<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Set up an ESP32-C6 gateway with two temperature and humidity sensors

Start at a desk with both sensors close to the ESP32-C6. Flash the gateway, connect it to Wi-Fi, and verify temperature and humidity from each sensor in the built-in web UI. Once both work there, move them to their final positions and add Home Assistant if you want it.

## What you need

| Item | What to check |
|---|---|
| ESP32-C6 development board | Verify **at least 16 MB of flash**. The current firmware uses the upper 8 MiB for telemetry. |
| Two Zigbee temperature and humidity sensors | Check the model number, have the right batteries, and keep the pairing instructions handy. This gateway expects standard Zigbee temperature (`0x0402`) and relative humidity (`0x0405`) reports. A device that only uses Bluetooth, Wi-Fi, or wired GPIO/I²C needs a different setup. |
| USB data cable and power | Use a cable that carries data to flash the board. For everyday use, power the board continuously from a stable 5 V USB supply through its USB connector. |
| Computer and ESP-IDF | Use ESP-IDF `v5.5.3`, the version recorded in the dependency lock. See [Install the ESP-IDF toolchain](Install_IDF_Py.md). The first build may need internet access to download dependencies. |
| Home Wi-Fi | Use a router or access point with 2.4 GHz Wi-Fi enabled and a phone or computer that can reach the gateway on the local network. See the [ESP32-C6 hardware guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32c6/get-started/index.html). |

The ESP32-C6 acts as the Zigbee coordinator using its built-in radio. The sensors send readings wirelessly to the C6, and your browser reads them from the C6 over Wi-Fi. The development board is the only hub this setup needs, with no sensor wiring or separate Zigbee USB stick. The computer can be disconnected once the board has its own USB power.

## 1. Build and flash the gateway

Plug the board into your computer. From the repository root, run the following commands in order. The `source` path is an example for a manual ESP-IDF installation. On Linux, use the port that appears when you plug in your board, commonly `/dev/ttyACM0` or `/dev/ttyUSB0`.

```bash
source ~/esp/esp-idf/export.sh
idf.py --version
idf.py set-target esp32c6
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Run `set-target` once on a fresh checkout. It regenerates `sdkconfig`, so do any `menuconfig` changes afterwards. If you only want the local web UI, you can open `idf.py menuconfig` before building and turn off **Zigbee Gateway → Enable MQTT transport adapter**. The repository enables MQTT by default and points it at `homeassistant.local`, so disabling it avoids retries when you have no broker.

Leave the serial monitor open while setting up the gateway. Look for `Wi-Fi AP started` on a fresh board and allow about 15 seconds after boot for Zigbee startup. Exit the monitor with `Ctrl+]`. If flashing cannot connect, check the data cable and selected port. For Espressif dev kits, hold **BOOT**, press **RESET**, then release **BOOT** and try again. [Espressif DevKitC-1 flashing controls](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32c6/esp32-c6-devkitc-1/user_guide.html#description-of-components)

## 2. Connect the gateway to your home network

1. On your phone or computer, join the gateway's temporary Wi-Fi network **`zigbee-gateway`** with password **`12345678`**. Stay connected if your device says this network has no internet access.
2. Open `http://192.168.4.1` in a browser. This is the ESP-IDF default address while you are connected to the gateway's access point. [ESP-IDF access point defaults](https://github.com/espressif/esp-idf/blob/v5.5.2/components/esp_netif/esp_netif_defaults.c)
3. In the **Network** card, select **Scan Wi-Fi**, pick your home network, enter its password, leave **Save credentials in NVS** checked, and click **Connect Wi-Fi**.
4. Switch your phone or computer back to your home network. Open `http://zigbee-gateway.local`. If that name fails to resolve, find the ESP32-C6's assigned IP address in your router's connected-device list and open `http://<gateway-ip>`.

If the provisioning network is missing on a previously used board, check whether the gateway already joined a Wi-Fi network using saved credentials. Keep the gateway's web UI on your local network.

## 3. Pair and verify one sensor at a time

1. Put the first sensor near the gateway. In the **Devices** card, set **Join Window (seconds)** to `60` and click **Join Device**.
2. Put the sensor into pairing mode using its model-specific instructions. If it already belongs to another Zigbee network, follow the sensor's reset procedure so it can join this one.
3. Wait for a new device row. Note its short address and which physical sensor it belongs to. Give it a few minutes to interview and send its first readings. Verify that the row shows **T** in °C and **H** in percent relative humidity.
4. Open a new join window for the second sensor. The gateway closes the window automatically after the first successful join. Repeat the pairing and check that a second row displays both measurements.

For an API check, run `curl -fsS http://zigbee-gateway.local/api/devices` or substitute the gateway's LAN IP. Look for two device records, each with numeric `temperature_c` and `humidity_percent` fields. A `null` value means that measurement is unavailable, which can happen before the first valid report. The default reporting profile requests a maximum interval of 300 seconds for both measurements. Actual timing depends on how the sensor handles reporting configuration. See [Using the gateway](Using_The_Gateway.md#what-happens-behind-the-scenes).

## 4. Check the final locations and a restart

Move the sensors to their intended locations and confirm that each continues to send new readings. Restart the gateway once and check that it reconnects to Wi-Fi and that both sensors resume reporting without pairing again. If a sensor works near the gateway and stops updating in its final location, try moving the gateway closer. If placement alone does not resolve it, consider a mains-powered Zigbee router, such as a Zigbee smart plug that supports routing.

| Symptom | What to try |
|---|---|
| No device row appears | Open the join window first, check the battery, and use the sensor's documented pairing or reset procedure while it is close to the gateway. |
| Device appears but a reading stays blank | Wait for an initial report or wake the sensor using its documented method. If the reading is still missing, check the model's supported Zigbee measurement clusters and inspect the serial monitor for interview, bind, or reporting errors. |
| Both sensors disappear from the browser | Confirm the gateway still has USB power and find its current IP address in your router. |

## Local telemetry and Raspberry Pi collection

```mermaid
flowchart LR
    S1["Temperature and humidity sensor 1"] -->|Zigbee reports| ESP
    S2["Temperature and humidity sensor 2"] -->|Zigbee reports| ESP
    ESP["ESP32-C6<br/>Sample latest values every 5 minutes"] --> FLASH["8 MiB telemetry partition<br/>Active log and pending export"]
    subgraph Private["Private 2.4 GHz Wi-Fi"]
        ESP
        FLASH
        PI["Raspberry Pi collector"]
        FLASH -->|"Download CSV batch"| PI
        PI -->|"Acknowledge after saving"| ESP
    end
    PI --> DB["SQLite on the Pi"]
    DB --> LAN["Dashboard or files on the home network"]
```

The ESP32 samples the latest temperature and humidity for each identified sensor every **five minutes**, starting five minutes after the logger starts. This cadence is independent of the sensors' Zigbee reporting intervals. Each row carries the sensor's EUI-64, a boot ID, uptime in milliseconds, and a stale flag. Temperature and humidity are stored as integers in hundredths of °C and %RH. A missing measurement has an empty field. Unix time is also empty until a clock source is available.

The log has a 6 MiB limit across the active file and pending export. For two sensors at five-minute intervals, 64 bytes per row would yield about 170 days before that limit. Actual capacity depends on row length and filesystem overhead. When the log fills, new samples are skipped until an acknowledged export frees space. [ESP-IDF SPIFFS capacity guidance](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32c6/api-reference/storage/spiffs.html#notes)

### Configure and flash

1. In an existing checkout, open `idf.py menuconfig` and set **Serial flasher config → Flash size** to **16 MB**. New ESP32-C6 configurations already use this setting.
2. Under **Zigbee Gateway → Telemetry log**, set a unique bearer token with 32 to 128 characters. `openssl rand -hex 32` generates a suitable token. Set **Local NTP server for telemetry timestamps** to the Pi's private address if it runs an NTP server. Local sampling starts even if these fields are blank.
3. Run `idf.py build` and `idf.py -p /dev/ttyACM0 flash monitor` to update both firmware and the partition table. This layout preserves the existing partition offsets, so a full flash erase is unnecessary. For this first layout change, flash over USB so the partition table is updated. Look for `Telemetry log ready` in the serial monitor. Initialising a blank partition can take longer than subsequent boots.
4. Put the gateway on the Pi's private WPA2-protected 2.4 GHz access point. Use the Pi's second interface for its home-network connection. Keep the interfaces unbridged and block forwarding between them. Expose any dashboard from the Pi's home-facing interface. The ESP32 uses HTTP, so keep the export requests and their token on the private Wi-Fi link.

### Export and acknowledge a batch

Run the following from the Pi or another authorised device on the private network. Use the gateway's private IP address and the bearer token configured in the firmware.

```bash
gateway=http://192.168.50.2
read -r -s -p 'Telemetry token: ' telemetry_token
printf '\n'
curl --fail-with-body --header "Authorization: Bearer $telemetry_token" \
  --dump-header telemetry.headers --output telemetry.csv "$gateway/api/telemetry/export"
```

`GET /api/telemetry/export` returns `200` with CSV and an `X-Telemetry-Batch` header, or `204` if there are no readings. While a batch awaits acknowledgement, subsequent downloads return that same batch and new readings go to the active log. Download retries can therefore use the batch ID to avoid duplicate imports.

After the Pi has durably saved the entire batch, use the value from the `X-Telemetry-Batch` response header to acknowledge it. A successful acknowledgement returns `204` and frees only that batch. `409` means the ID is no longer pending or differs from the pending batch. Keep the active and exported files on the ESP32 until the Pi confirms the transfer.

```bash
batch_id=$(awk 'tolower($1) == "x-telemetry-batch:" { sub(/\r$/, "", $2); print $2 }' telemetry.headers)
if [ -n "$batch_id" ]; then
  curl --fail-with-body --request POST --header "Authorization: Bearer $telemetry_token" \
    --header "X-Telemetry-Batch: $batch_id" "$gateway/api/telemetry/ack"
fi
```

## Optional Home Assistant integration

When both sensors work locally, run an MQTT broker such as Mosquitto on a machine the gateway can reach. In `idf.py menuconfig`, open **Zigbee Gateway**, enable **Enable MQTT transport adapter**, and enter the broker URI and any required credentials. Rebuild and flash, then check **MQTT Connected** in the gateway's **Network** card. Connect Home Assistant's MQTT integration to the same broker to receive automatic discovery for the temperature and humidity entities. If you only need current readings in the browser, the gateway's web UI is sufficient. [Gateway MQTT and Home Assistant setup](Using_The_Gateway.md#mqtt)
