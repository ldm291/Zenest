# Gameplay profiling — bản đang phát triển

Đã đọc lại status và log A/B trước. Lượt này chưa có số đo gameplay ba core trên board. Serial mới xác nhận production OTA1, ELF 8ea3fdc88, launcher. Không nạp firmware mới và không mở save thật để chạy benchmark.

## Thay đổi đã triển khai

- Pix session xuất cờ picture_changed từ kết quả pix_picture_same đã có. Tùy chọn TAMANEST_PIX_SKIP_UNCHANGED mặc định OFF dùng cờ này để bỏ truyền game-area không đổi. Luôn vẽ khi clear_border, gồm sau Quick Menu và Restart. Border clock/battery vẫn tick độc lập. Cần kiểm thêm sleep/wake và panel invalidation trước khi bật mặc định.
- TAMANEST_ACCESSORY_PROFILE mặc định OFF đo core inclusive, scale, thời gian gọi blit có wait, audio push, số lần vào core, ảnh đổi/lặp và số strip truyền. Ghi heap/largest block/stack mỗi 5 giây. Buffer so ảnh 32768 byte ở PSRAM được giải phóng khi thoát, kể cả nhánh lỗi Paradise. Thiếu buffer sẽ báo frame_compare=0 và không đếm ảnh đổi/lặp.
- core_inclusive_us gồm CPU, scheduler và renderer bên trong core. Chưa phân tách sm_run/sm_picture565 hay CPU/PPU Pix bằng đồng hồ riêng. blit_call_us gồm adapter lock/wait/transfer, chưa phải pixel sáng thực. Bộ đo chưa có input latency p50/p95 hoặc guest/wall counters. Chưa đo overhead bật/tắt.
- Sửa primitive LD32/LD16/ST32/ST16 của Pix để kiểm alignment, giữ nhánh aligned trực tiếp và dùng memcpy fallback dùng chung cho địa chỉ không căn hàng. Native LZ4 dùng các primitive này ở byte stream không căn hàng. Khai báo may_alias trước đây không bảo đảm alignment.

## Kiểm thử host

Pix Party và V3 đều chạy 300 bước, save/restore/restart qua ASan/UBSan với halt_on_error sau sửa. Mỗi ROM có 20 bước PPU báo ảnh mới và 280 bước ảnh lặp. Đây là workload boot/input host, không phải số đo giảm QSPI hoặc FPS board.

Trace 300 frame trước–sau sửa alignment khớp cả hai ROM. Save raw chứa địa chỉ host nên khác giữa process. Sau bỏ đúng 19 trường mà pix_state_load giữ lại từ máy đang chạy và CRC phụ thuộc những byte đó, toàn bộ phần còn lại khớp. Không đổi layout hoặc định dạng save.

Bản thử aligned(1) inline làm BIN vượt OTA1 5712 byte nên không nạp. Fallback unaligned dùng chung đã đưa BIN về 3141584 byte, còn 4144 byte trong OTA1. SHA-256 54232320a8f36c70cf47273ba838ba55d1529aa3b8029d06fa7bb8e29a50fadb. Build AMOLED và hồi quy LCD 1.54 đạt. Xem outputs/tamanest-116-cores/gameplay-profile.

## Nhận định hiện có

| Core | Bằng chứng | Phần chưa đo |
|---|---|---|
| Pix | Vòng UI truyền lại cả khi PPU báo ảnh không đổi. Host có nhiều ảnh lặp. Native LZ4 có UB alignment đã sửa. | CPU/PPU/SD/QSPI và gameplay board |
| Smart | Interpreter UNSP_FAST/UNSP_TR vẫn tắt. IRAM không cải thiện workload trước. | sm_run so renderer, flash miss và pacing ở cảnh chơi |
| Paradise | H717 IRAM và TE/native đã tăng tốc core ở A/B trước. | Full UI, mở save, chuyển cảnh và input |

Ở tick 1000 Hz, period Pix 13+1 ms và Smart 29+1 ms đặt mức cadence danh nghĩa khoảng 71,4 và 33,3 bước/giây nếu xử lý kịp, trong khi mô hình nguồn lần lượt khoảng 75 và 34,6. Đây là phân tích source. Khi core trễ deadline, vTaskDelayUntil có hành vi catch-up nên không suy trực tiếp tốc độ gameplay từ hai số này. Paradise còn vTaskDelay(1) mỗi lát 4096 bước, cần đo chi phí và input fairness trước khi đổi.

## Gate còn thiếu

Ảnh full UI có profiler vẫn chứa đường save thật và NVS của production. Chưa có test chứng minh đường benchmark launch/read-only của ảnh này cô lập toàn bộ các ghi đó. Vì yêu cầu bảo toàn dữ liệu, chưa nạp ảnh này. Cần hoàn thiện fixture read-only và guard, rồi mới đo A/B UI trên board. Không cần xin lại quyền flash, nhưng phải chứng minh gate bằng source/test và preflight live.

Do chưa có đo gameplay mới, chưa kết luận core nào chậm chủ yếu vì CPU, PPU hay QSPI. Ưu tiên Paradise sau khi có profile UI thật. Giữ tất cả tùy chọn hiệu năng mới mặc định OFF. Không dùng số core benchmark để kết luận trải nghiệm tương đương On.
