# TimberCreekTech Devices

This repository contains all the Home Assistant devices used by the TimberCreekTech
ecosystem.

## Smart Coop Hub (smart-coop-hub)
This device is the smart chicken coop light designed to maximize egg laying production
while minimize avian stress.

### Creating a New Hub in ESPHome Builder

When creating a new device in ESPHome Builder, paste the following YAML into
the device configuration:

```yaml
substitutions:
  name: coop-light-hub
  friendly_name: "TimberCreek Smart Coop Hub"

packages:
  timbercreek_coop_hub:
    url: https://github.com/derekrowley/TimberCreekTechDevices
    files:
      - timbercreek-coop-hub/coop-light-hub.yaml
    ref: main
    refresh: always

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password

  # For the first flash only, uncomment and set this to the Hub's IP address.
  # use_address: 192.168.x.x
```

Configure `wifi_ssid` and `wifi_password` in ESPHome Builder's secrets before
installing. Remove the `use_address` line after the initial flash.

When the schedule turns on the light, the Hub writes a schedule-start entry to
Home Assistant Activity, including the ramping step when applicable. In the
ESPHome integration settings for the Hub, enable **Allow the device to perform
Home Assistant actions**.

When compiling from this workspace, use the local package instead so the
firmware includes the files in this checkout:

```yaml
packages:
  timbercreek_coop_hub: !include timbercreek-coop-hub/coop-light-hub.yaml

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password

  # use_address: 192.168.x.x
```

The repository includes a public default API key so a Hub can compile without
additional configuration:

```yaml
coop_api_key: '"coop-light-default-api-key"'
```

For a secure installation, replace it in `secrets.yaml` with a long random key,
using a quoted C++ string literal:

```yaml
coop_api_key: '"replace-with-a-long-random-key"'
```

The app is preconfigured with the default key. When you change the key in
`secrets.yaml`, update the Hub API key in the app's Setup page and reflash the
Hub. REST mutation endpoints require this key in the `X-Coop-Api-Key` header.

### Coop Light App

The app in `../coop-light-app` uses Bluetooth for first-time setup and the local
HTTP API for normal operation.

For a new Hub:

1. Power on the Hub. Its RGBCCT panel flashes dim blue and its encrypted custom
   GATT setup service becomes available.
2. Bring the phone near the Hub and tap **Start Bluetooth setup**.
3. Press the Hub button if the app asks for authorization.
4. Scan and select a Wi-Fi network, enter its password, and save it over BLE.
   The app receives the Hub API key from the authorized BLE session.
5. For a completely off-grid Hub, skip Wi-Fi and use the location/flock baseline
   step over BLE.

The BLE setup service is available for 10 minutes after boot. Press and hold the
Hub button for 1.5–5 seconds to re-enable it for another 10 minutes. The app does
not require the user to join the `CoopLight-Setup` hotspot.

The app uses:

- `GET /api/v1/status` for health, schedule, preset, sensor, and clock information.
- `POST /api/v1/provision` for location, UTC time, and flock baseline setup.
- `POST /api/v1/config` for schedule, rest, and manual-off settings.
- `POST /api/v1/wifi/scan` and `GET /api/v1/wifi/networks` for SSID discovery.
- `POST /api/v1/preset`, `/api/v1/pair`, and `/api/v1/sync` for controls.

All HTTP mutation endpoints require `X-Coop-Api-Key`. The app stores the key on
the device and sends it only to the configured hub address. The native app uses
Capacitor HTTP so local HTTP hubs can be reached without browser CORS or
mixed-content restrictions; Android cleartext access is enabled in the
Capacitor configuration.

The `Coop RGBCCT Light` entity supports a temporary manual override. Turning it
on captures its RGB, brightness, and color-temperature settings and keeps them
active for the configured **Manual Override Duration** (1–480 minutes). Turning
it off activates manual-off mode. Use **Resume schedule** in the app or Home
Assistant to clear either state and return to automatic photoperiod control.

For a new Hub, the app first presents the `CoopLight-Setup` captive portal as the
preferred Wi-Fi setup method. Bluetooth remains an alternate method for a new
Hub. Once Wi-Fi is configured, the app connects to the Hub through its local REST
API; Bluetooth setup is not shown for an already configured Hub.