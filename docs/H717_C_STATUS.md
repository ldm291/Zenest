# H717 C status — TamaNest 1.16.0, AMOLED 2.16

Phiên đo 23/12/2026. Xem [báo cáo kiến trúc](PIX_SMART_PARADISE_ARCHITECTURE.md) và báo cáo A/B trong cùng thư mục sau khi phiên kết thúc.

## Source và production

Production OTA1 đã backup có BIN SHA-256 6167dc9e9158ac5917e0f715b6dc1d011dbcc64a099ea1da70b4d523b4d8ffdb, ELF SHA-256 8ea3fdc889c73c8dcc4ee9daab8f728c437be0c45bb01995ebfa9ad9c50fb9dd. H717 C-only, h717_step ở flash. Không có macro Glacier AOT trong compile command sau tiền xử lý. Không áp dụng số đo từ firmware benchmark cũ cho production này.

Thêm hai tùy chọn CMake, mặc định OFF, để kiểm tra dispatcher và scheduler trong IRAM. Bản đầy đủ UI với hai tùy chọn ON đã build và kiểm tra vị trí symbol. Chưa xác minh gameplay của bản này.

## Kiểm thử hiện tại

- C baseline và TE/native khớp trace/checkpoint tham chiếu ở countdown-replay, scene-long và readonly-fixture.
- Rust runner cũ chạy qua countdown-replay và readonly-fixture. Runner đó yêu cầu lịch theo batch nên không dùng trực tiếp được cho lịch scene-long theo chu kỳ.
- Đã tạo runner theo chu kỳ liên kết Rust core giữ nguyên, bật cùng TE và deadline. Scene-long 50 event và checkpoint cuối khớp từng byte với C. Có 2360 exception, IRQ hash e7e3d19905208aa4. Runner này không gọi API tiêu thụ frame để tránh làm thay đổi display.dirty. Frame hash và từng IRQ entry của C vẫn được đối chiếu với trace oracle đã lưu.
- H717SAV1 roundtrip 8360 byte qua ASan/UBSan đạt.
- 20 vòng host Pix → Smart, mở/chạy ngắn/save/restore/đóng, qua ASan/UBSan. Dùng file tạm. Chưa bao phủ On hoặc gameplay dài. LeakSanitizer không được hỗ trợ trên môi trường này.
- Smart UNSP_FAST bị loại do lệch trace/save và crash Smacard. UNSP_NOFAST và bản production khớp 300 frame/state save cho hai ROM Smart.

## Board

MAC c4:9e:7e:1c:cf:78. Partition và toàn OTA1/otadata đọc khớp backup trước thử. Harness nhúng ROM thưa và checkpoint, không mount SD, không NVS init, không gọi save. Chỉ ghi OTA1. Mỗi lượt có timeout 90 giây, finally khôi phục, đọc lại toàn 3 MiB OTA1 và 8 KiB metadata, xác minh serial production.

Harness tái tạo source/flags core của production. LVGL, panel, QSPI và audio phần cứng không chạy trong harness. Internal heap của harness lớn hơn firmware đầy đủ. Kết quả chỉ mô tả workload core cố định, chưa phải tải cảnh hoặc phản hồi nút trên AMOLED.

Lượt TE/native không đặt deadline hữu hạn đã bị kiểm tra trạng thái cuối từ chối. Nguyên nhân được xác minh từ source advance_te_wait là giới hạn mặc định khác nhau giữa ESP_PLATFORM (800000) và host (4096). Harness đã đặt deadline hữu hạn để dùng cùng giới hạn. Không dùng lượt lỗi vào số liệu A/B hợp lệ.

## Trạng thái công việc

| Phần | Trạng thái |
|---|---|
| Audit build ba core | Đạt, có macro và ELF |
| Baseline và A/B core board | Đạt, 3 cặp flash/IRAM và 3 cặp IRAM/TE-native, rollback cuối đã verify |
| Smart fast interpreter | FAIL, không bật mặc định |
| H717 IRAM | Có lợi ích lặp lại ở core benchmark |
| TE/native | Đạt 3 cặp A/B có deadline, chỉ workload core |
| Full UI AMOLED / LCD build | Đạt, H717 C-only |
| Gameplay, QSPI, latency | Chưa đo trong phiên này |
| On tương đương | Chưa có baseline phù hợp |

Giữ kiến trúc H717 và các backend hiện có. Chưa có bằng chứng cần viết lại toàn bộ. Cần kiểm gameplay đầy đủ, ngân sách heap/DMA và deadline trước khi bật tùy chọn tăng tốc trong production.

[Báo cáo từng lượt và giới hạn](H717_SMART_BOARD_AB_2026-12-23.md).

Cuối phiên production OTA1 đã phục hồi, full readback và metadata byte-identical. Serial xác nhận ELF 8ea3fdc88 và launcher. Log yêu cầu đặt lại giờ. Save thật không được mở bởi benchmark.

## Profiling gameplay tiếp theo

Đã thêm profiler theo giai đoạn và prototype bỏ truyền Pix không đổi, mặc định OFF. Có sửa alignment Pix và kiểm vi sai host. Chưa nạp ảnh full UI vì fixture read-only/NVS/save guard chưa được chứng minh. Xem [GAMEPLAY_PROFILE_PROGRESS.md](GAMEPLAY_PROFILE_PROGRESS.md).

## AMOLED 2.16 — Glacier region2
[Chi tiết và dữ liệu](PARADISE_REGION.md). V1 giảm 1,06% wall ở 10 triệu chu kỳ đầu. PRAM nội không có lợi. V2 chỉ host. Production đã khôi phục, chưa đổi mặc định.
