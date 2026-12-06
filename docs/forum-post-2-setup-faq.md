<!-- Live text of the community thread https://community.homey.app/t/163138 (post 2), prepared 2026-12-06. Uses Discourse [details] blocks. Keep this file in sync with the forum. -->

# Setup guide and FAQ

[details="What you need"]

* Lucande / LUQOM ceiling light with the 2.4 GHz remote **LC001-08**
* ESP32 board (I use a Joy-it NodeMCU-ESP32) and an **Arduino Nano 33 BLE**
* Dupont wires, USB cables for flashing, PlatformIO
* The bridge must be in radio range of the light (a few metres, like the original remote)

[/details]

[details="1. Wiring"]

```
ESP32 GPIO17 (TX2) --> Nano D0 (RX)
ESP32 GPIO16 (RX2) <-- Nano D1 (TX)
ESP32 GND          ---  Nano GND
```

Power both boards (USB, or one supply to the Nano VIN and to the ESP32).

[/details]

[details="2. Flash the firmware"]

Get the sources from [GitHub](https://github.com/RickD-CH/com.rickd.lucanderfbridge) (`firmware/esp32` and `firmware/nano`).

1. Flash `firmware/nano` to the Arduino Nano 33 BLE with PlatformIO.
2. Flash `firmware/esp32` to the ESP32.
3. First start of the ESP32: it opens a Wi-Fi network for setup (WiFiManager). Join it and enter your Wi-Fi.
4. Open `http://lucande.local/` or the IP shown in your router. The page has buttons for every key; the **Status** and **Settings** pages are linked in the menu.

Later firmware updates work over Wi-Fi: on the settings page (upload a file in the browser) or with the `esp32ota` environment of PlatformIO.

[/details]

[details="3. Add the device in Homey"]

1. Install the app, then **Add device → Lucande RF Bridge → Lucande LC001-08**.
2. The bridge is found automatically via mDNS. If not, enter its IP address.
3. Switch the light **on** and press **Re-sync** once (it drives to full brightness and warm white). From then on the app knows the state.

Give the bridge a fixed IP (DHCP reservation in the router). The app follows IP changes via mDNS anyway.

[/details]

[details="Settings"]

| Setting | Meaning |
|---|---|
| IP address | Address of the ESP32 bridge |
| Follow the original remote | Keeps Homey in sync when you use the remote (needs Nano firmware 2.0) |
| Packets for the full range | Brighter 20, darker 13, warmer 19, cooler 18. Only change them if the light does not reach the end stop |
| Power when on | Watts for the energy estimate |

[/details]

[details="Useful flows"]

* **Wall button double click:** action *Toggle brightness: lowest / highest*. Dims all the way down, or all the way up if it is already at the bottom.
* **Sleep timer:** *Keep brightness, switch off after X minutes*, or *dim slowly, then off*.
* **React to the remote:** trigger *A key of the original remote was pressed*.

[/details]

## FAQ

[details="Why do I need a bridge?"]
The light only listens to its own 2.4 GHz remote. The bridge sends the same radio packets and also reads the remote.
[/details]

[details="Does it work with other Lucande / LUQOM lights?"]
Not known. It was developed with one light and the remote LC001-08. The packets of this remote are stored in the Nano firmware.
[/details]

[details="The light does not give feedback. Is the state in Homey reliable?"]
The app remembers it and follows the original remote. Power is a toggle, so the state can drift (for example if the light is also switched at the mains). Press *Re-sync* or *Flip state*, or go to 0 % / 100 % brightness, which always plays the full sequence and corrects the value.
[/details]

[details="The light flashes instead of dimming"]
The light blinks when a dim command is sent although it is already at the end stop. If this happens the remembered state is probably wrong: press *Re-sync*.
[/details]

[details="Colour temperature in Homey vs. the three presets?"]
The remote has warm white (WW), neutral white (NW) and cool white (CW). The slider snaps to the nearest of the three. The *Warmer / Cooler by %* actions use the stepless keys.
[/details]

[details="I switch the light with a Fibaro dimmer at the mains"]
The dimmer must not dim the light itself (the light does not like that), so switch its dimming function off. If the dimmer is off, the light has no power. A flow can switch the dimmer on whenever the light is turned on.
[/details]

[details="Can I use several lights?"]
Not yet. One bridge controls one light.
[/details]

[details="Is it safe on my network?"]
It only talks locally. You can set a password for the settings page, the update and OTA on the bridge's settings page.
[/details]

## Problems

Please describe what you did and what the light did, and add the bridge status page (`http://<ip>/status`).

## Support the development

If you like the project: [PayPal](https://paypal.me/RickDch) · [Buy me a coffee](https://buymeacoffee.com/4PbyFwTpqD)
