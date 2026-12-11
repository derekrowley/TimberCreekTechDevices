# TimberCreekTech Devices

This repository contains all the Home Assistant devices used by the TimberCreekTech
ecosystem.

## Smart Coop Hub (smart-coop-hub)
This device is the smart chicken coop light designed to maximize egg laying production
while minimize avian stress.

### Manually Creating YAML Config

You can manually create a yaml file for a new Smart Coop Hub Light using the following yaml code.

Optionally, uncomment the use_address line and set it to the IP address of the corresponding bulb to initially flash the bulb.  Delete the use_address line after flashing once.

```
substitutions:
  name: coop-light-hub
  friendly_name: "TimberCreek Smart Coop Hub"

packages:
  timbercreek_coop_hub: github://derekrowley/TimberCreekTechDevices/timbercreek-coop-hub/coop-light-hub.yaml

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password

  # use_address: 192.168.x.x
```

Add `coop_api_key` to `secrets.yaml` as a quoted C++ string literal. For example:

```yaml
coop_api_key: '"replace-with-a-long-random-key"'
```

REST mutation endpoints require this key in the `X-Coop-Api-Key` header.