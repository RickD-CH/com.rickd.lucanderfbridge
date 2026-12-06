<!-- Live text of the community thread https://community.homey.app/t/163138 (post 1), prepared 2026-12-06. Keep this file in sync with the forum: read the live post first, then edit. -->

# [APP][Pro] Lucande RF Bridge – Lucande/LUQOM ceiling light (remote LC001-08) via self-built ESP32 bridge

Controls a Lucande / LUQOM ceiling light that comes with the 2.4 GHz remote **LC001-08** from Homey Pro. This is a hobby project: it needs a **self-built bridge** (ESP32 for Wi-Fi plus an Arduino Nano 33 BLE for the radio). It only works with this one remote type and is **not** compatible with other lights. Without the bridge the app does nothing. Local only, no cloud, no account. Not affiliated with Lucande or LUQOM.

The idea and the radio protocol come from the Home Assistant community thread 401280 and the Velua project; the Homey app and the bridge firmware are my own work on top of that.

```
Homey --Wi-Fi/HTTP--> ESP32 --UART--> Arduino Nano 33 BLE --2.4 GHz--> light
                                           ^---- reads the original remote
```

**Test version (1.0.0):** [install the test version](https://homey.app/a/com.rickd.lucanderfbridge/test/)

## What can it do?

**Device (one Homey light)**

* On/off, dimming and colour temperature. The colour temperature uses the three presets of the remote (warm white / neutral white / cool white)
* The light gives no feedback, so the app remembers its state. It follows the original remote and shows the keys you press there
* Buttons *Flip state* and *Re-sync* for the case that the remembered state drifts
* Bridge found automatically via mDNS, follows IP changes
* Energy estimate from a configurable wattage

**Flow cards**

* Trigger: key of the original remote pressed
* Condition: light is on
* Actions: night light, white tone preset, switch off in 60 s, brighter/darker/warmer/cooler by %, set a scene (brightness + colour temperature), fade over time, sleep timer (switch off after minutes, or dim slowly then off), toggle lowest/highest brightness, re-sync, set remembered state

**Bridge firmware**

* Status page, settings page (network, password) and update over Wi-Fi in the browser or via OTA

## Good to know

* Power is a toggle on the light. If you also switch it at the mains (for example with a dimmer), the remembered state can differ. The action *Set remembered state* and the *Re-sync* button bring it back in line.
* Reaching 0 % or 100 % always plays the full recorded sequence, which re-syncs the remembered brightness.
* Wall button idea: a double click on a dimmer button runs *Toggle brightness: lowest / highest*. I use this with a Fibaro Dimmer 2.

## Setup

Short version, the full guide with wiring and FAQ is in the next post.

1. Build and flash the bridge (`firmware/esp32` and `firmware/nano` in the GitHub repo, PlatformIO).
2. Install the app and add the device **«Lucande LC001-08»** (the bridge is discovered automatically; otherwise enter the IP).
3. Optional: in the device settings adjust the packet counts for the full range per direction (defaults 20 / 13 / 19 / 18).

## About this app

Developed and tested in my own home with one light and one remote. Free and open source: [GitHub](https://github.com/RickD-CH/com.rickd.lucanderfbridge).

## Problems

Please describe what you did and what the light did, and add the status page of the bridge (`http://<ip>/status`) if possible.

## Support the development

If you like the project: [PayPal](https://paypal.me/RickDch) · [Buy me a coffee](https://buymeacoffee.com/4PbyFwTpqD)
