# Số đo đầu qua đường AMOLED — 23/12/2026

Đã thử benchmark read-only với SD thật, session/core thật và scale/blit của firmware. PM khóa 240 MHz, light sleep tắt. Lượt đầu không mount SD do guard chặn CMD52 reset; đã rollback. Allowlist sau đó chỉ thêm đúng CMD52 arg 0x80000c08 (function 0, CCCR reset), test CMD52 khác vẫn bị chặn. Lượt kế đã mount SD và chạy workload.

## Flash startup

CONFIG_SPI_FLASH_ROM_IMPL tắt. esp_flash_api_funcs_patched_ptr trỏ hàm app. start_prog gọi spiflash_start_core, khóa qua os_func->start và dev_config; bản thân không phát chương trình flash. Brownout startup chỉ đặt cờ XMC. set_io_mode có thể ghi QE/status khi chưa đúng. Bản fixture kiểm read status và từ chối khi cần đổi QE; không gọi set_chip_write_protect hoặc WRSR. QE đúng, thiếu, lỗi read, nonquad và reentry qua test với writes=0. ELF định vị start_prog, set_io_mode và guard. Bản này đã boot tới app_main trên board với SD mount hoạt động. Điều này xác minh trạng thái phần cứng hiện tại, chưa chứng minh mọi loại chip/reset.

Generic/MXIC ghi/xóa trả lỗi; memspi/HAL ghi/xóa trap; common command đọc có allowlist; SD legacy và callback có allowlist; NVS open/init/erase bị chặn và app bỏ nvs_flash_init. Cả ROM guest mở rb, thay đổi guest giữ RAM. Save load chỉ đọc, không có save commit trong benchmark. Test FatFs 4 MiB trước/sau hash trùng. Đây chưa phải chứng minh VFS đầy đủ mọi ABI.

## Baseline qua hiển thị

Mỗi Pix/Smart giới hạn 9 giây wall, target 90/60 bước. complete=0 nghĩa không đạt target trong cửa sổ; vẫn giữ lượt, không loại. Paradise target khoảng 10 triệu guest cycles. Input replay tổng hợp, không phải thao tác vật lý. Load_us là mở ROM và restore save trước vòng chạy, chưa phải cảnh chơi được.

| ROM | Load | Wall đo | Guest/wall | Core inclusive | Scale | Blit wait | Bước / ảnh đổi |
|---|---:|---:|---:|---:|---:|---:|---:|
| Pix Party | 6,308 s | 9,044 s | 12,38% | 1,353 s | 3,097 s | 4,396 s | 84 / 3 |
| Pix V3 | 0,157 s | 9,072 s | 12,64% | 1,195 s | 3,166 s | 4,513 s | 86 / 8 |
| Smart ENG | 1,525 s | 9,051 s | 16,98% | 4,184 s | 1,952 s | 2,765 s | 53 / 13 |
| Smart Smacard ENG | 0,037 s | 9,502 s | 5,17% | 7,894 s | 0,626 s | 0,879 s | 17 / 1 |
| Paradise Glacier | 0,123 s | 2,804 s | 3,72% | 1,436 s | 0,037 s | 0,057 s | 1824 lát / 1 |

Smart cpu_inclusive/renderer tương ứng ENG 3,479/0,705 s và Smacard 7,863/0,031 s. ROM read nested lần lượt 0,672 s/226 miss và 0,005 s/2 miss. Smacard trong mẫu này chậm chủ yếu ở CPU thay vì SD hay PPU. Pix cpu_inclusive/renderer Party 1,329/0,011 s, V3 1,165/0,027 s. ROM read gồm giai đoạn mở game nên không cộng với thời gian vòng chơi.

Pix truyền 4032/4128 strip trong khi ảnh đổi rất ít. Shared scale và QSPI là bottleneck lớn của hai Pix. Smart ENG cũng tốn đáng kể ở hiển thị; Smacard cần profile CPU. Paradise còn khoảng chờ/yield, kiểm stats và profiler ngoài core; không quy toàn bộ chênh wall-core thành idle nếu chưa đo riêng.

GAMEPERF heap là snapshot cuối, chưa peak local. Internal còn 133223 byte cho Pix/Smart và 67587 cho Paradise. PSRAM cuối Party 2854900, V3 4458000, Smart 6003508, Smacard 6921908, Paradise 5678560 byte. Stack watermark 3208 byte. Firmware benchmark dead-strip nhiều chức năng production nên không suy heap production từ đây.

## Giới hạn

Chưa có input→QSPI percentiles, pixel sáng, first playable scene, profiler overhead, On, 20 vòng board hoặc A/B ba cặp. Ảnh đổi dùng memcmp đầy frame, không coi là FPS gameplay. Guard và RAM defaults khác production. Tốc độ guest Pix từ model clock, Smart cycles/48 MHz, Paradise cycles/96 MHz. Không so trực tiếp MHz các máy.

Dữ liệu thô ở outputs/tamanest-116-cores/gameplay-safe/1-safe-sdio.serial.log. Candidate Pix skip đang đo riêng. Production được restore/verify toàn OTA1 và otadata sau mỗi lượt. Báo cáo cuối phải kiểm log lượt cuối trước khi khẳng định board đã phục hồi.

## Candidate Pix skip — một lượt, chưa đủ ba cặp

Party hoàn thành 90 bước trong 1,903 s, guest/wall 63,06%, scale 0,111 s, blit 0,159 s, 144 strip. V3 hoàn thành 90 bước trong 2,188 s, guest/wall 54,84%, scale 0,332 s, blit 0,475 s, 432 strip. Baseline đã chạm giới hạn wall nên số bước khác nhau, không dùng tỉ lệ wall thô làm speedup cùng workload. So guest/wall cho thấy cải thiện khoảng 5,09× và 4,34× trong hai mẫu. Chưa bật mặc định vì mới một lượt và chưa kiểm overlay/touch/sleep trong gameplay dài. Smart và Paradise gần như không đổi, phù hợp candidate chỉ tác động Pix.

Cuối phiên 2-skip đã restore toàn OTA1 và otadata byte-identical backup, serial boot OTA1 ELF 8ea3fdc88. Không giữ candidate. Không có kết quả On hoặc latency trong phiên này.

[Paradise AMOLED, lịch chạy và dải ảnh, 3 cặp mỗi thử nghiệm](PARADISE_SCHEDULE_AB.md)
