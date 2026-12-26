# A/B Smart và H717 trên AMOLED 2.16 — 23/12/2026

Kết quả là benchmark core từ source/flags của production 1.16.0, chạy trong app độc lập. App không mount SD hoặc khởi tạo NVS, không có LVGL/panel/QSPI. Dùng ROM thưa nhúng và checkpoint. Heap khác firmware đầy đủ. Chưa đo cải thiện tải cảnh hoặc input trong gameplay.

## Thiết lập và bảo vệ dữ liệu

MAC c4:9e:7e:1c:cf:78, CPU đọc thực 240 MHz, PM CPU_FREQ_MAX giữ trong benchmark, light sleep tắt. Partition 0x310000/0x300000 dành cho OTA1. Cả hai OTA record VALID giữ nguyên từng byte. Chỉ write-flash OTA1. Dải erase của ba ảnh benchmark là 0x310000–0x5ad000, tính từ kích thước ảnh và làm tròn 4096 byte.

Trước thử, full OTA1, partition và metadata khớp backup/readback gần nhất. Trước mỗi candidate kiểm partition, metadata và verify full OTA1. Sau mỗi lượt, kể cả lượt thất bại, finally phục hồi dải erase từ backup, đọc lại toàn 3 MiB OTA1 và 8 KiB metadata, so từng byte và xác minh production boot qua serial. Timeout mỗi benchmark 90 giây.

SD, ROM cache, OTA0 và eFuse không có trong lệnh ghi. Benchmark không có đường save. Production đã có trước phiên được phục hồi, không thay bằng ảnh full UI mới.

## Kết quả core board

H717 dùng cùng Glacier checkpoint, 10000204 chu kỳ guest, bỏ warmup 1000000 chu kỳ ở mỗi boot. Thời gian core là tổng thời gian h717_step, chưa gồm stats/hash/log/UI. Hai lệnh đọc timer nằm ngoài khoảng đo hàm, overhead toàn harness chưa được định lượng riêng.

| Cấu hình | Số lượt hợp lệ | Median core time | Median guest cycles/s | Min–max cycles/s |
|---|---:|---:|---:|---:|
| Flash, flags core production | 3 | 28.981939 s | 345,050.0 | 345,014–345,089 |
| h717_step + scheduler IRAM, Smart interpreter IRAM | 7 | 17.615832 s | 567,683.0 | 564,333–567,687 |
| IRAM + TE + renderer/native có deadline | 3 | 8.886580 s | 1,125,315.0 | 1,125,315–1,125,322 |

IRAM tăng throughput 64.52%. TE/native có deadline đạt 3.261× baseline core và 1.982× IRAM. Không quy đổi những tỷ lệ này thành tốc độ tải cảnh gameplay. Chưa bật AOT trong các ảnh này.

Thứ tự ba cặp đầu là A/B, B/A, A/B. Ba cặp tiếp theo có deadline là C/B, B/C, C/B. Lượt 6 IRAM thuộc cặp thử bị từ chối vẫn được giữ trong CSV và thống kê hợp lệ, không bỏ lượt chậm. Lượt 7 TE/native không deadline lệch PC/instructions với host nên bị loại về correctness và được rollback. Log lỗi vẫn được giữ.

| Lượt | Cấu hình | core_us | cycles/s | Smart run_us | Smart render_us |
|---|---|---:|---:|---:|---:|
| 1 | base | 28978633 | 345089 | 2369467 | 111626 |
| 1 | iram | 17615696 | 567687 | 2395972 | 111592 |
| 1 | iram | 17616151 | 567672 | 2395966 | 111593 |
| 1 | base | 28981939 | 345050 | 2369457 | 111633 |
| 1 | base | 28984930 | 345014 | 2369463 | 111629 |
| 1 | iram | 17616400 | 567664 | 2395967 | 111596 |
| 1 | iram | 17615832 | 567683 | 2395968 | 111591 |
| 1 | native | 8886530 | 1125322 | 2395972 | 111596 |
| 1 | iram | 17720405 | 564333 | 2395963 | 111592 |
| 1 | iram | 17615806 | 567684 | 2395973 | 111597 |
| 1 | native | 8886580 | 1125315 | 2395976 | 111597 |
| 1 | native | 8886580 | 1125315 | 2395970 | 111595 |
| 1 | iram | 17615794 | 567684 | 2395966 | 111594 |

Smart ENG dùng 60 bước từ cold boot, không dùng save thật. Guest cycles 83519931, PC cuối 0x7798b. Frame hash 8f6955bf94ec2325 và audio hash 48c677b5acf07aa8 khớp host. Chỉ có một ảnh đổi, nên chưa đủ dữ liệu đánh giá FPS/animation. Smart interpreter IRAM không có lợi ích trong mẫu này. Đây chưa phải guest/wall time của phiên chơi đầy đủ, vì chưa tính audio output, scale/QSPI, pacing và UI.

## RAM và vị trí mã

Ở app core benchmark, IRAM text tăng 22640 byte khi chuyển dispatcher/scheduler H717 và interpreter Smart. Internal free trong H717 giảm từ 301503 xuống 278975 byte. DMA largest từ 204800 xuống 184320 byte. Stack high-water mark thường 30432 byte. PSRAM minimum free 6913496 byte. Các số này không đại diện cho heap của full UI.

Full UI AMOLED với chỉ H717 IRAM tăng .iram0.text từ 138303 lên 146643 byte, thêm 8340 byte. .dram0.bss giữ 89520 byte. BIN 3136016 byte, còn 9712 byte trong OTA 3 MiB. Chưa kiểm heap/DMA/stack runtime của ảnh full UI này.

## Differential, sanitizer và thử nghiệm thất bại

C baseline và C TE/native khớp trace tham chiếu và checkpoint byte-identical trên countdown-replay, scene-long và readonly-fixture. Các trace có cả frame hash và IRQ. Rust runner batch cũ chạy qua Glacier 153 input và readonly-fixture. Nó từ chối lịch scene-long theo chu kỳ vì kiểm tọa độ batch. Runner mới liên kết Rust core không đổi, dùng cùng TE/deadline, chạy scene-long 50 event và checkpoint cuối byte-identical với C. Có 2360 exception, IRQ hash e7e3d19905208aa4. Runner mới không tiêu thụ framebuffer để giữ cùng display.dirty với harness C.

H717SAV1 roundtrip 8360 byte qua ASan/UBSan đạt. Host chạy 20 vòng Pix → Smart với mở/chạy ngắn/save/restore/đóng và file tạm qua ASan/UBSan. Chưa kiểm 20 vòng trên board hoặc qua On. LeakSanitizer không được hỗ trợ trên môi trường macOS này, nên không dùng test này để kết luận không leak.

Smart production so với interpreter UNSP_NOFAST khớp 300 frame, PC/cycle, audio và save ở cả hai ROM ENG. Smacard baseline cũng qua ASan/UBSan 300 bước và khớp trace.

Bật UNSP_FAST nguyên bản làm Smart ENG lệch từ frame 24 và Smacard crash. Sanitizer bắt index 0xffffffff vào mảng thanh ghi trong unsp_tr.h. Scratch thêm kiểm deadline vẫn chưa khớp, nên toàn bộ ứng viên fast bị loại. Bảng descriptor của đường này còn chiếm 2473984 byte và chưa có cleanup theo session trong source hiện tại. Không bật nó trong firmware production.

Lượt board TE/native đầu không deadline bị từ chối vì host tua tối đa 4096 còn ESP_PLATFORM dùng 800000 khi deadline là UINT64_MAX. Harness đã đặt deadline hữu hạn, sau đó board khớp PC/instructions với host. Việc sửa này chỉ ở benchmark. Dev phải quản lý deadline trước khi áp dụng chế độ đó vào gameplay.

## Source và artifact

- components/h717_cpu_c/CMakeLists.txt thêm hai tùy chọn IRAM mặc định OFF.
- CMakeLists.txt và main/CMakeLists.txt truyền lựa chọn board qua thuộc tính IDF để component chọn đúng BSP ở build offline.
- bsp/esp32_s3_touch_lcd_1_54/CMakeLists.txt khai báo dependency codec/LVGL có sẵn cho build offline.
- docs/H717_C_STATUS.md và tài liệu kiến trúc được cập nhật.
- Các bản thử Smart, harness board và Rust runner nằm trong outputs/tamanest-116-cores. Không sửa Rust core hoặc bật UNSP_FAST ở source production.

Build đầy đủ AMOLED và LCD 1.54 đạt. Map/ELF không có libh717_core.a hoặc Rust runtime symbols. LCD chưa thử trên phần cứng.

| Firmware full UI | Bytes | SHA-256 | Nạp board |
|---|---:|---|---|
| TamaNest-1.16.0-AMOLED-H717-IRAM-OPTIN.bin | 3136016 | 25378e2bbaf2069b2d26940a7175363f4f54c5b2a2657c83300eb483583a7527 | Chưa |
| TamaNest-1.16.0-LCD154-Regression.bin | 3132672 | f6edfb88111974a8a33757fba02acb35a01234c40c93f06ce821bdaf967357d5 | Chưa |

## Giới hạn và quyết định

Giữ kiến trúc H717 và thử IRAM có chọn lọc. Không có căn cứ viết lại toàn bộ. Không giữ Smart fast interpreter hoặc bật Smart IRAM mặc định từ dữ liệu này. TE/native còn cần xác minh trên đường launch và input thật có deadline phù hợp. Không suy FPS từ frame counter hoặc số lần DMA.

Chưa có số đo tải/chuyển cảnh hoàn chỉnh, input→QSPI p50/p95, pixel sáng thực, peak RAM full UI hoặc so On cùng điều kiện. Chưa chứng minh ba core có trải nghiệm tương đương nhau. Native benchmark không phải gameplay chung và không đại diện mọi ROM Paradise.

## Tái lập và dữ liệu thô

Dùng toolchain sẵn có qua /tmp/tama-ram-build.sh. Không cài thêm phần mềm. Các lệnh esptool đầy đủ in trong board-run.log, board-native-run.log và board-native-bounded-run.log. Chúng chỉ ghi 0x310000, gồm lệnh phục hồi. Các log verify và boot theo từng lượt nằm cạnh chúng.

- outputs/tamanest-116-cores/acceleration-board/summarize.py và board-results.csv chứa toàn bộ lượt hợp lệ.
- acceleration-board/trial.py, trial-native.py, trial-native-bounded.py chứa preflight, timeout và finally rollback.
- acceleration-host/h717/comparison.json, native-results.json, scene-fresh-oracle.json chứa đối chiếu.
- acceleration-host/smart-comparison.json và plain-results.json chứa các thử Smart.
- acceleration-host/lifecycle.log, smart-baseline-asan.log và h717/save-roundtrip.log chứa kiểm thử sanitizer.
- acceleration-host/rust-cycle chứa runner theo chu kỳ và Cargo.lock, build offline, source Rust core là dependency read-only.

Lệnh build benchmark cơ bản

```sh
cd outputs/tamanest-116-cores/acceleration-board
bash /tmp/tama-ram-build.sh -B build-base -DH717_PAIRED_BENCH=ON -DCORE_IRAM=OFF build
bash /tmp/tama-ram-build.sh -B build-iram -DH717_PAIRED_BENCH=ON -DCORE_IRAM=ON build
bash /tmp/tama-ram-build.sh -B build-native -DH717_PAIRED_BENCH=ON -DCORE_IRAM=ON -DCORE_H717_NATIVE=ON build
```

Không chạy flash_args tự sinh vì chúng gồm bootloader/partition. Script trial chỉ dùng write-flash 0x310000. Trước khi tái chạy phải có save/menu và backup live phù hợp.

## Xác minh cuối phiên

Full OTA1 SHA-256 daf93c7c5b1d54d9a0bb22e627c78b639c397630eb6726e63ce3b92d2913318d và otadata SHA-256 b7e293bb607d3bddb99b7f38a7a45afd5823c0c61e3216e67858bbc759535282 khớp backup từng byte. Production app SHA-256 6167dc9e9158ac5917e0f715b6dc1d011dbcc64a099ea1da70b4d523b4d8ffdb. Serial xác nhận boot OTA1, ELF 8ea3fdc88 và launcher tasks. Sau boot, log yêu cầu đặt lại giờ. Xem acceleration-board/final-rollback.json và 13-iram-production.serial.log.
