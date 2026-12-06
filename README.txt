Control a Lucande / LUQOM ceiling light with the 2.4 GHz remote LC001-08 from Homey Pro. Local only: no cloud, no account.

REQUIRES A SELF-BUILT BRIDGE. You need an ESP32 (Wi-Fi) and an Arduino Nano 33 BLE (radio) that you build and flash yourself. Without it the app does nothing. Wiring and firmware are linked in the community topic and on GitHub. The bridge must be within radio range of the light, and the app finds it automatically in your network.

Developed and tested with one light and one remote of type LC001-08. Other Lucande / LUQOM lights or remotes are not supported. Not affiliated with Lucande or LUQOM.

The light is added as a normal Homey light: on/off, dimming and colour temperature. Colour temperature uses the three presets of the remote (warm white, neutral white, cool white). The app also follows the original remote, so changes you make there show up in Homey.

Good to know: the light gives no feedback, so the app remembers its state. If the light is also switched at the mains, or radio packets get lost, the remembered state can drift. Use the "Flip state" or "Re-sync" button, or reach 0 % / 100 % brightness, which always re-syncs.

Flow cards: remote key pressed (trigger), light is on (condition), and actions for night light, white tone preset, switch off in 60 seconds, brighter/darker/warmer/cooler by percent, set a scene, fade over time, sleep timer (switch off after minutes, or dim slowly then off), toggle lowest/highest brightness (handy for a double click on a wall button), re-sync and set remembered state.

Energy use is estimated from a configurable wattage. Based on the radio protocol work of the Home Assistant community and the Velua project.
