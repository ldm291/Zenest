# Zenest

Firmware for playing Tamagotchi and Digimon on the **Waveshare ESP32-S3 Touch AMOLED 2.16**. Based on TamaNest.

**1.19.3** adds Digimon Bank, longer ROM names, faster scene changes for Meets/On/Some, and fixes for the Wi-Fi transfer QR and missing pet icons.

## On the device

| Home | Tamagotchi On library | On Magic with a custom shell |
| :--: | :--: | :--: |
| <img src="docs/images/home.png" alt="Zenest Home menu on the AMOLED board" width="220"> | <img src="docs/images/pet-list.png" alt="On library with pet portraits, ages and generations" width="220"> | <img src="docs/images/on-magic.png" alt="On Magic running with a custom shell and pet status bars" width="220"> |

| Menu settings | Wi-Fi keyboard | On Magic at compact size |
| :--: | :--: | :--: |
| <img src="docs/images/menu-settings.png" alt="Menu theme and loading settings" width="220"> | <img src="docs/images/wifi-keyboard.png" alt="Zenest touch keyboard for Wi-Fi setup" width="220"> | <img src="docs/images/on-magic-small.png" alt="On Magic in the compact picture layout with a custom shell" width="220"> |

## Install over USB

Use USB for a first install, recovery, or switching from TamaNest. Back up your microSD card first. This build is for the **AMOLED 2.16** board only.

1. Download [bootloader.bin](https://raw.githubusercontent.com/ldm291/Zenest/main/web/firmware/bootloader.bin), [partition-table.bin](https://raw.githubusercontent.com/ldm291/Zenest/main/web/firmware/partition-table.bin), [ota_data_initial.bin](https://raw.githubusercontent.com/ldm291/Zenest/main/web/firmware/ota_data_initial.bin), and [tamanest.bin](https://raw.githubusercontent.com/ldm291/Zenest/main/web/firmware/tamanest.bin). Save all four in the same folder.
2. Install esptool with `python -m pip install esptool`. Connect the board with a USB-C data cable. If the serial port does not appear, hold **BOOT** while connecting the cable.
3. Open a terminal in the download folder and run the command. Replace `PORT` with your board's port, such as `COM5` or `/dev/cu.usbmodem1101`.

```sh
python -m esptool --chip esp32s3 --port PORT write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x610000 ota_data_initial.bin 0x10000 tamanest.bin
```

4. Let the board restart. Insert a FAT32 microSD card with your own ROM dumps in `roms/`. Digimon Color and Pendulum Color also need their matching internal ROM in `bios/`. Game ROMs are supplied separately by the user.

## Update Zenest

- **Wi-Fi** — Go to **Settings → General → Update → Online**.
- **SD card** — Download the [signed `tamanest.bin`](https://raw.githubusercontent.com/ldm291/Zenest/main/web/firmware/tamanest.bin), copy it to `update/tamanest.bin` on the card, and choose **Settings → General → Update → SD Card**.

Save your game and return to Home before updating. Wi-Fi and SD updates require a firmware build that already carries the Zenest public key.

## Credits

Based on [TamaNest](https://github.com/WavieGotchi/TamaNest), with Digimon Bank and Meets/On/Some improvements from Rurounik. See [component credits](NOTICE.md) and the [license](LICENSE). Build with ESP-IDF 6.1 using `idf.py set-target esp32s3` and `idf.py build`.
