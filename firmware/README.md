# Bridge firmware

- `esp32/`: Wi-Fi bridge (HTTP, status/settings pages, OTA). PlatformIO, board `esp32dev`.
- `nano/`: radio part for the Arduino Nano 33 BLE (sends and reads the 2.4 GHz packets of the remote LC001-08).

Build and upload with PlatformIO (`pio run -t upload` in each folder). After the first flash the ESP32 can be updated over Wi-Fi: change `upload_port` in `esp32/platformio.ini` to the bridge's IP and run `pio run -e esp32ota -t upload` (add `upload_flags = --auth=<password>` if you set a password on the settings page).
