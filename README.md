# Zenest firmware

Firmware for the Waveshare ESP32-S3 Touch AMOLED 2.16, based on [TamaNest](https://github.com/WavieGotchi/TamaNest). The source also includes support for the Waveshare ESP32-S3 LCD 1.54.

This repository contains Zenest's UI work and selected upstream changes. It is a development snapshot; the version in `CMakeLists.txt` is 1.16.3. The web installer files remain from an earlier release and do not include these source changes.

## Use

- Prepare a FAT32 microSD card and put ROM dumps from toys you own in `roms/`.
- Digimon Color and Pendulum Color also need their own internal ROM in `bios/`.
- Connect the board over USB and flash a build made for the correct display.
- The board does not include commercial game ROMs or saves.

## Build

Install ESP-IDF 6.1, then from the project root run:

```sh
idf.py set-target esp32s3
idf.py build
```

For the LCD 1.54, use the board configuration in `bsp/sdkconfig.defaults.lcd154`. See the ESP-IDF project files for build options.

## Credits and license

Zenest builds on TamaNest, [TamaEmu](https://github.com/maragotchi/tamaemu), [Paramix Studio](https://github.com/mameise/Paramix-Studio), and other components credited in [NOTICE.md](NOTICE.md). See [LICENSE](LICENSE) and the component licenses before redistributing a build. This project is not affiliated with Bandai.
