# ESP32 Smart Desk Panel (3.5" CYD)

![ESP32 Smart Desk Panel](images/00_cover.jpg)

Turn a 3.5" "Cheap Yellow Display" into a desk companion: clock, weather, smart home, Spotify remote and more.

**3D print files:** on MakerWorld, [ESP32 Smart Desk Panel 3.5" CYD + Tilt Stand](https://makerworld.com/en/models/4008181-esp32-smart-desk-panel-3-5-cyd-tilt-stand).

| | | |
|---|---|---|
| ![Clock](images/01_clock.jpg) | ![Menu](images/02_menu.jpg) | ![Spotify](images/03_spotify.jpg) |
| ![Air quality](images/04_air_quality.jpg) | ![Breathing](images/05_breathing.jpg) | ![Settings](images/06_settings.jpg) |
| ![USB side](images/07_side_usb.jpg) | ![Back with stand](images/08_back_stand.jpg) | ![Back](images/09_back.jpg) |
| ![SD slot](images/10_sd_slot.jpg) | ![Profile](images/11_profile.jpg) | |

*Photos show the Turkish interface; background replaced and lightly retouched; network details and album art replaced. The English build compiles but has not been tried on the board yet.*

## Features
- 4 home screens: menu, analog clock, big clock, weather summary
- Indoor temperature/humidity (Blynk), outdoor weather, air quality and pollen (Open-Meteo)
- Home Assistant control; brightness, color, white tone and effects for lights
- Spotify remote: cover art, volume, play/pause, previous/next, ±10 s
- Ask Gemini a question and hear the answer
- MJPEG videos from microSD, upload from your phone
- Breathing exercise, on-board RGB light modes
- Toothed, lockable tilt hinge (0–50°, 10° steps): it stays put when you tap the screen

The firmware in this repository has an **English** interface.

## Hardware
- ESP32-3248S035 3.5" CYD, resistive touch (this exact board was tested; CYD revisions differ)
- 6 × M3x12 screws (case + hinge), 4 × M3x5 screws (hinge arm)
- 18 mm speaker, USB-C cable (no battery)
- Optional: microSD card

## Assembly
1. Put the board into the front shell; place the speaker in the back cover and plug it in.
2. Fix the hinge arm from inside the back cover with 4 × M3x5.
3. Close the case with 4 × M3x12.
4. Mount the arm to the base with 2 × M3x12. To change the angle, loosen half a turn.

## Firmware
1. Arduino IDE, esp32 board package 3.3.x. Board: ESP32 Dev Module, partition: Huge APP.
2. Libraries: TFT_eSPI 2.5.43 (enable `Setup77_ST7796U_ESP32_32E`), JPEGDEC, ArduinoJson 7.
3. Upload the `CYD_PANEL` folder.
4. First boot: join the `CYD-Panel` Wi-Fi (password `cydpanel`), open `192.168.4.1`, enter your Wi-Fi and optional keys.
5. Pick Home Assistant devices at `panel-address/ha`.

Spotify needs the Home Assistant Spotify integration and Premium; spoken answers need Google Translate TTS in Home Assistant.
Keys are stored only on the board. The settings page has no password, so use it on a trusted home network.

Set your time zone in `configTzTime` (default is UTC+3).

## License – personal, non-commercial use only
Free to build for yourself. **Selling prints, devices, files or the firmware requires a paid commercial license from me.** Re-uploading is not allowed. See [LICENSE](LICENSE).
