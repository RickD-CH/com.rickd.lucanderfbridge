# Lucande RF Bridge (Homey app)

Controls a **Lucande / LUQOM ceiling light with the 2.4 GHz remote LC001-08** from Homey Pro.
This is a hobby project and needs a self-built bridge (ESP32 for Wi-Fi + Arduino Nano 33 BLE for the
radio). It is **not** compatible with other lights or remotes: the radio packets of one specific
remote are recorded in the Nano firmware.

```
Homey --Wi-Fi/HTTP--> ESP32 --UART--> Arduino Nano 33 BLE --2.4 GHz--> light
                                           ^---- reads the original remote
```

Community topic: https://community.homey.app/t/app-pro-lucande-rf-bridge/163138

## Features
- On/off, dimming and colour temperature (`light_temperature`) as one Homey light device
- The light gives no feedback, so the app remembers the state. It follows the original remote
  (read by the Nano), and offers *Flip remembered state* and *Re-sync* buttons
- Colour temperature uses the three remote presets (WW / NW / CW)
- Flow actions: night light, white tone preset, off in 60 s, brighter/darker/warmer/cooler by %,
  set brightness + colour temperature (scene), fade over time, sleep timers (off after minutes / dim slowly then off),
  toggle lowest/highest brightness (e.g. double click on a wall button), re-sync, set remembered state
- Flow trigger: key pressed on the original remote (with key and hold time)
- Flow condition: light is on
- Discovery of the bridge via mDNS (follows IP changes)
- Energy approximation (configurable watts)

## Setup
1. Build/flash the bridge firmware (`esp32/` and `nano/`, PlatformIO). Nano firmware 2.0 is required for
   *Follow the original remote*; the ESP32 firmware can be updated over Wi-Fi.
2. Install the app (`homey app install`), add the device *Lucande LC001-08*.
3. Calibration (device settings): packets for the full range per direction. Defaults 20 / 13 / 19 / 18.

The ESP32 also serves `http://<ip>/` (buttons) and `http://<ip>/settings` (network settings, firmware update,
password).

## Notes
- Power is a toggle on the light. If the light is switched at the mains (e.g. a Fibaro dimmer), set the
  remembered state with the flow action *Set remembered state*.
- Reaching 0 % or 100 % always plays the full recorded sequence, which re-syncs the remembered value.
