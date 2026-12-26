# Kiến trúc Pix, Smart và Paradise

Tài liệu dành cho dev TamaNest 1.16.0 trên Waveshare ESP32-S3 AMOLED 2.16. Phân tích dựa trên source trong cây này và log phiên quan sát Pix/Smart ngày 22/12/2026. Không thay đổi firmware trong lượt phân tích.

## Tổng quan

| | Pix | Smart | Paradise |
|---|---|---|---|
| CPU guest | Sonix SNC7320, Cortex-M3/Thumb-2 theo Tamacube | GeneralPlus u'nSP 16-bit | Sonix SNC73410, Cortex-M3 |
| ROM đầu vào | 8 MiB, Party và V3 được nhận dạng | 16 MiB theo adapter hiện tại | H717ROM1, đọc qua callback |
| RAM guest | Nhiều vùng, cấp trang theo nhu cầu | RAM chia vùng, bộ nhớ theo word | PRAM 64 KiB, SRAM 128 KiB, mailbox |
| Hình ảnh | Picture unit, 128×128 RGB565 | PPU/sprite, 128×128 RGB565 | LCD/DMA, framebuffer và blitter |
| Điểm riêng | Camera YUYV 320×240 | Touch qua vùng màn hình | NVIC, SysTick, XIP, UART |
| Save | Trạng thái và trang flash của guest | Trạng thái và trang flash của guest | H717SAV1 và H717CP01 |

Không cấp toàn bộ RAM/flash guest vào PSRAM cùng lúc. Bộ nhớ thực phụ thuộc cảnh, trang đã đọc và thời điểm save. Giới hạn 8 MiB PSRAM cũng phải chia cho UI, framebuffer và workspace.

## Pix

Nguồn chính

- [Adapter](../components/pix_core/pix_session.c)
- [CPU](../components/pix_core/port/pix_cpu.c), [ARM](../components/pix_core/port/arm_core.c)
- [Máy và bộ nhớ](../components/pix_core/port/pix_machine.c), [ngoại vi](../components/pix_core/port/pix_hw.c)
- [PPU](../components/pix_core/port/pix_ppu.c), [audio](../components/pix_core/port/pix_audio.c), [state](../components/pix_core/port/pix_state.c)

Memory map theo tài liệu Tamacube gồm program RAM tại 0x00000000, mask ROM tại 0x08000000, cửa sổ XIP tại 0x10000000, fast RAM tại 0x18000000, RAM chính tại 0x30000000, MMIO tại 0x40000000 và flash trực tiếp tại 0x60000000. Kích thước vùng địa chỉ không đồng nghĩa với cấp phát vật lý.

`pix_session_open` mở ROM read-only, cấp boot buffer 64 KiB và camera 153600 byte trong PSRAM. Callback `flash_page` đọc từng trang 4096 byte; `ram_page` cấp phát khi cần. Ảnh mèo nhúng được chuyển sang YUYV và đưa vào camera guest. A+B được ánh xạ thành shutter ở vòng chơi.

`pix_session_frame` cập nhật nút, gọi `pix_frame`, rồi chỉ gọi `pix_picture565` nếu `pix_picture_same` báo thay đổi. Vòng UI vẫn có thể truyền framebuffer cũ lên màn hình. CPU ARM, ngoại vi, audio và PPU đều có chi phí riêng.

Save lưu các trang flash đã được nạp và trạng thái core. Restore yêu cầu mở đúng ROM trước. Close giải phóng trang, camera và boot buffer.

## Smart

Nguồn chính

- [Adapter](../components/smart_core/smart_session.c), [máy](../components/smart_core/port/smart_machine.c)
- [CPU u'nSP](../components/smart_core/port/unsp_core_impl.h)
- [Scheduler/HLE](../components/smart_core/port/smart_lib.h), [PPU](../components/smart_core/port/smart_ppu.h)
- [Fast interpreter](../components/smart_core/port/unsp_fast.h), [bộ dịch](../components/smart_core/port/unsp_tr.h)

ROM 16 MiB được đọc theo trang 4 KiB. Adapter giữ bảng 4096 con trỏ và bảng dirty. RAM và audio ring cấp phát khi mở game. Macro `UNSP_RD`/`UNSP_WR` có đường RAM nhanh; truy cập còn lại qua flash hoặc MMIO.

`smart_session_frame` chạy `sm_run` đến deadline chu kỳ frame, sau đó luôn gọi `sm_picture565`. Mô hình nguồn dùng clock 48 MHz và frame khoảng 34,6 Hz. Vòng UI đặt lịch riêng, nên cần đo pacing thực tế. Touch hiện được ánh xạ theo bốn góc.

Tamacube có HLE, fast interpreter và hệ thống dịch tĩnh theo coverage. Các nhánh `UNSP_FAST` và `UNSP_TR` phụ thuộc macro build. Việc có file trong cây source chưa chứng minh chúng được bật trong ELF hiện hành. Cần kiểm tra compile commands và ELF trước khi khẳng định độ phủ AOT.

Save ghi trang flash đã cache, sau đó serialize state qua buffer tạm. Restore cũng cấp buffer tạm. Theo dõi peak PSRAM tại hai thời điểm này. Close giải phóng bảng trang và workspace.

## Paradise

Nguồn chính

- [H717 CPU](../components/h717_cpu_c/h717_cpu.c), [máy](../components/h717_cpu_c/h717_machine.c)
- [Adapter](../components/paradise_adapter/paradise_adapter.c)
- [Vòng chơi](../main/paradise_simple.inc)

PRAM và XIP chứa mã Thumb, SRAM chứa dữ liệu guest. Máy mô hình hóa NVIC, SysTick, timer, DMA, LCD, GPIO, UART và buzzer. Các đường AOT/native cho Glacier có guard danh tính ROM và thế hệ PRAM. Kiểm tra fallback khi mã PRAM đổi và khi gặp MMIO/IRQ.

Vòng chơi gọi `h717_step` với ngân sách 4096, sau đó kiểm tra framebuffer. Pix và Smart tiến theo bước frame của từng máy. Không so trực tiếp số vòng host giữa ba core.

## Hiển thị và tài nguyên dùng chung

[Vòng Pix/Smart](../main/pix_menu.inc) quản lý input, audio, quick menu, scale và QSPI. Frame RGB565 128×128 chiếm 32768 byte. UI, DMA và phần cứng có ngân sách RAM riêng. Không đặt buffer DMA vào vùng không đáp ứng capability.

Đo riêng thời gian core, PPU, scale, QSPI và audio. Đếm frame đổi nội dung bằng hash, phân biệt với lần truyền QSPI lặp. Độ trễ QSPI hoàn tất chưa đo thời điểm pixel thực sự sáng.

## Bằng chứng hiện có

- [Serial log](../../../outputs/tamanest-116-cores/pix-smart-observe/session.log) xác nhận OTA1, SD 4,1 GB, PSRAM 8 MB, touch bật khi vào nhánh Smart. Không thấy lỗi core hoặc crash trong log. Log không xác nhận đầy đủ gameplay Pix.
- Launcher còn 59911 byte internal, khối lớn nhất 51200 byte. Sau setup PSRAM còn 6783660 byte. Đây chưa phải peak RAM khi chơi.
- [Host benchmark](../../../outputs/tamanest-116-cores/pix-smart-observe/host.log) chạy 150 bước, bỏ 30 bước đầu.

| ROM | CPU time host / 120 bước |
|---|---:|
| Pix Party | 6,97 ms |
| Pix Wave 2 | 9,11 ms |
| Smart ENG | 38,23 ms |
| Smart Smacard ENG | 371,71 ms |

Harness [bench.c](../../../outputs/tamanest-116-cores/pix-smart-observe/bench.c) gồm hash framebuffer và lấy audio. Trạng thái khởi động khác nhau; Pix có thể bỏ dựng hình. Đây không phải FPS gameplay trên ESP32-S3. Chênh lệch Smart Smacard cần profile thêm.

Các báo cáo Paradise trước ghi nhận IRAM tăng throughput khoảng 46%, control-flow chaining tăng 17,18%, nhưng scene-long vẫn khoảng 22 giây ở các cấu hình thử. Không cộng các tỷ lệ từ phép thử khác nhau. Chưa có bằng chứng ba core đạt cùng tốc độ thời gian thực.

## Việc tiếp theo

1. Thêm profiler có điều kiện quanh core, PPU, scale, audio và QSPI trong `main/pix_menu.inc`. Ghi wall time, số mẫu, frame đổi thực, input và heap/largest block. Đo overhead bật/tắt.
2. Với Smart, so `sm_run` với `sm_picture565`, đếm flash miss và xác minh macro AOT trong ELF.
3. Với Pix, đếm `pix_picture_same` và số lần QSPI truyền ảnh không đổi. Chỉ bỏ truyền khi trạng thái shell, clock và overlay cũng không đổi.
4. Với Paradise, đo coverage AOT/native và fallback theo chu kỳ guest, tách bus, IRQ và thời gian chờ. Giữ guard PRAM và timing.
5. Kiểm thử save/load trên bản sao, đổi game lặp và theo dõi peak RAM. Không ghi đè save thật hay thay partition. Chỉ flash OTA1 sau khi xác minh board, backup và rollback.

## Tham khảo

- [Tamacube](https://github.com/maragotchi/tamacube)
- [Ghi chú Pix](https://github.com/maragotchi/tamacube/tree/main/tools/pix)
- [Ghi chú Smart](https://github.com/maragotchi/tamacube/tree/main/tools/smart)
- [Nghiên cứu Paradise](https://github.com/GMMan/tama-para-research)
- [Flash layout Paradise](https://github.com/GMMan/tama-para-research/blob/master/hardware/flash_layout.md)

Các nhận định về phần cứng từ tài liệu cộng đồng cần được đối chiếu với ROM và bản build cụ thể. Không có đo FPS hoặc độ trễ nút thực trên board trong lượt quan sát này.

## Audit đúng artifact ngày 23/12/2026

Đã chạy lại preprocessor bằng compile command của từng translation unit, gồm response file và sdkconfig thực. Cả ba lệnh exit 0. ELF SHA-256 là 8ea3fdc889c73c8dcc4ee9daab8f728c437be0c45bb01995ebfa9ad9c50fb9dd, khớp prefix trong boot log đã thu.

- Smart có SM_FAST. Không có UNSP_FAST và UNSP_TR trong macro sau tiền xử lý. Hai nhánh fast interpreter và static translation tương ứng bị loại khi biên dịch. Tên SM_FAST không chứng minh chúng hoạt động.
- unsp_run_lim ở 0x42160360, size 0x348b, thuộc flash mapping. sm_run ở 0x4037f6a4, size 0x10a1, thuộc IRAM. Không có symbol unsp_run_fast trong ELF.
- h717_step ở 0x4212a524, size 0x186e, thuộc flash mapping. Không có H717_STEP_IRAM hoặc H717_SCHED_IRAM trong macro.
- Không có H717_GLACIER_AOT trong macro. Nhánh h717_glacier_hot_aot_available trả false theo preprocessor. Vòng Paradise hiện không gọi các API bật acceleration tìm thấy trong benchmark trước.
- Pix bật ARM_PAGED_MEM. pix_frame ở 0x4214200c, size 0xce. Chưa định lượng số lần native chạy trong gameplay.

Bằng chứng ở outputs/tamanest-116-cores/architecture-audit gồm audit.py, audit.log, ba file macros và symbols.txt. Các kết quả tốc độ từ ảnh H717 benchmark trước không mô tả cấu hình đầy đủ UI hiện hành.

Chưa thay đổi core. Cần đo baseline của đúng artifact trước khi cân nhắc viết lại CPU. Chưa có số đo A/B board mới hoặc differential mới trong audit này. Đọc serial cần xác nhận save hiện tại vì lần mở cổng trước gây USB_UART_CHIP_RESET.

## Theo dõi phiên A/B 23/12/2026

Xem [H717_C_STATUS.md](H717_C_STATUS.md) cho source và gate mới. Native TE cần deadline hữu hạn khi so host/board. Smart fast interpreter hiện thất bại differential nên tiếp tục tắt. Hai tùy chọn CMake H717 IRAM mặc định OFF. Build offline đã sửa để chọn đúng BSP qua thuộc tính IDF và khai báo dependency LCD.

Kết quả đã hoàn tất ở [báo cáo A/B 23/12/2026](H717_SMART_BOARD_AB_2026-12-23.md), gồm số đo từng lượt và rollback production cuối.
