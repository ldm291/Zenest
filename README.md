# Zenest firmware

Firmware for the Waveshare ESP32-S3 Touch AMOLED 2.16, based on [TamaNest](https://github.com/WavieGotchi/TamaNest).

The current build is **Zenest 1.19.1** for the Waveshare ESP32-S3 Touch AMOLED 2.16. If your board already trusts the Zenest signing key, open **Settings → Update → Online**. The same [signed image](web/firmware/tamanest.bin) works for SD updates. A board that still trusts the upstream TamaNest key needs one USB installation of a build with the Zenest public key before it can update over Wi-Fi.

## File Transfer

Open **File Transfer → Wi-Fi** and connect your phone or computer to the same network. Enter the underlined address in a browser and use the six-digit code on the board. Press **B: QR** to scan the link instead. **B: Link** returns to the address without restarting the server. **C** stops sharing.

## Library and saves

- Open **Library → Saves** to browse by game. Zenest creates a game folder and a metadata label when it recognises a ROM. The first save creates `state.sav`.
- Select a backup in the game's `backups/` folder or a supported previous save beside `state.sav`. Check the game, filename and size, then press **B: Overwrite** to restore or **C: Back** to cancel. Restoring requires an existing compatible save. Zenest keeps the previous save as `backups/before-restore-001.sav` or the next free number.
- Place shell images in `skins/shells/` and menu themes in `skins/themes/`. Open a supported image in **Library → Files** to preview it and press **B: Apply** to choose where to use it.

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

Run the host UI and save tests with Python 3 and Clang:

```sh
python3 tools/test_zenest_ui.py
```

## Credits and license

Zenest builds on TamaNest, [TamaEmu](https://github.com/maragotchi/tamaemu), [Paramix Studio](https://github.com/mameise/Paramix-Studio), and other components credited in [NOTICE.md](NOTICE.md). See [LICENSE](LICENSE) and the component licenses before redistributing a build. This project is not affiliated with Bandai.
