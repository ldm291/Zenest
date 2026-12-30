# Quy trình kiểm tra Paradise trên Zenest

Nhánh fix/paradise-runtime dựa trên 5942c60. Thay đổi tập trung vào H717 và phiên Paradise. Mỗi lần sửa cần kiểm tra lại ROM, lưu tiến độ, đường vẽ và cả hai bản firmware.

| Phần | Mã phụ trách | Điều kiện đạt |
|---|---|---|
| ROM và CPU | components/h717_cpu_c/h717_machine.c | Kiểm tra đủ 4.096 mục index. Lệnh nhánh vắt qua trang XIP chạy đúng. Giữ mặc định timer và PMU. |
| Phiên game | main/paradise_simple.inc | Duy trì lấy phím và âm thanh mỗi lát. Nhường CPU sau 4 ms hoặc khi guest ngủ. Giữ thao tác thoát và lưu. |
| Màn hình | main/pix_menu.inc, main/para_damage.h | Chỉ bỏ dải trùng khi có ảnh trước. Vẽ lại khi đổi giao diện. Pix và Smart giữ đường gọi cũ. |
| Tích hợp | main/main.c | LCD 1.54 dùng tên chế độ kích thước hiện có. AMOLED giữ nhãn theo pixel. |

Graphify hỗ trợ lần theo quan hệ giữa hàm. Kiểm tra trực tiếp mã C và các tệp .inc khi đồ thị thiếu liên kết. Dùng quy trình Superpowers để tái hiện lỗi trước khi sửa và kiểm chứng lại bằng lệnh thực tế. RTK hỗ trợ đọc trạng thái Git. Lưu log build đầy đủ để đối chiếu.

## Kiểm thử trên máy tính

Chạy từ gốc repo bằng Clang. Chỉ dùng ROM cục bộ. Kiểm thử không ghi vào ROM hay tệp save.

```bash
clang -std=c11 -O2 -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I main -I components/paradise_headers -I components/h717_cpu_c \
  tools/test_paradise.c components/h717_cpu_c/h717_cpu.c \
  components/h717_cpu_c/h717_machine.c -o /tmp/zenest-test-paradise
/tmp/zenest-test-paradise /path/to/roms/*.h717rom1.bin
```

Mỗi ROM chạy từ reset tới ít nhất 100 triệu chu kỳ, giữ B từ 2 đến 2,6 triệu chu kỳ. Kiểm tra số lần đọc khi khởi tạo, lỗi đọc index, mục cuối sai, lưu và khôi phục, từ chối save bị sửa. Kiểm tra điều kiện nhường CPU và dải ảnh ở 256, 384, 448, 480.

## Firmware và thiết bị

Dùng ESP-IDF 6.1 với dependency theo dependencies.lock. Trong môi trường offline cần có managed_components và build-pix-aliases của dự án. Dùng thư mục build riêng cho mỗi board.

```bash
idf.py -B build-amoled -D IDF_TARGET=esp32s3 -D SDKCONFIG=sdkconfig.amoled build
idf.py -B build-lcd154 -D IDF_TARGET=esp32s3 -D TAMANEST_BOARD=lcd154 -D SDKCONFIG=sdkconfig.lcd154 build
```

Đối chiếu kích thước với slot 3 MiB và kiểm tra ELF/map có H717 từ thư viện C. Để đo trên board, dùng cùng ROM, save, SD, kích thước, hiệu ứng và tốc độ game cho cả hai bản. Ghi thời gian từ khi chọn game đến ảnh đầu tiên, số lượt blit, bộ nhớ DMA còn trống, độ trễ nút và khoảng cách giữa các ảnh. Đo riêng khi mở từ save và khi khởi động mới.

Trước khi phát hành, thử Quick Menu, đổi kích thước, hiệu ứng, viền, chụp ảnh, lưu và thoát, restart, sleep/wake và âm thanh. Kiểm tra các game dùng chung đường hiển thị Pix và Smart, sau đó On/Meets, Classic và Digimon. Nếu có ảnh cũ, đối chiếu với đường vẽ đầy đủ và kiểm tra những lần giao diện ghi đè lên vùng chơi.

## Kết quả kiểm tra nhánh fix/paradise-runtime

- Bản gốc tái hiện lỗi 2 ở PC 0x10069ffe trên Land. Sau khi sửa, Land, Sky và Water chạy qua điểm lỗi. Bảy ROM Glacier, Jade Forest, Land, Neon Planets, Sky, Tropical và Water đều đạt 100 triệu chu kỳ, mỗi ROM trả 2.920 ảnh.
- ASan và UBSan đạt 7/7, bao gồm các ca đọc index lỗi, bản ghi cuối sai, save round-trip và save lỗi. Số lần gọi reader khi tạo máy giảm từ 35 xuống 4. Khi mở game, phiên Paradise vẫn đọc thêm header để chọn save.
- C và Capybara Rust 071802b khớp SHA-256 trên chuỗi từng lát gồm chu kỳ, số lệnh, PC, số frame guest, baud, sleep, lỗi, cờ có ảnh và toàn bộ RGB565. Test này chạy trên host, không có thời gian chờ FreeRTOS.
- Kiểm tra riêng hàm vẽ dải với blit mô phỏng và hiệu ứng giả lập. 2.080 ảnh ở bốn kích thước và bốn nhánh hiệu ứng khớp với vẽ toàn khung. Khi thiếu bộ đệm hoặc yêu cầu vẽ lại, toàn bộ dải được gửi. Bộ đệm ảnh trước dùng thêm 32 KiB PSRAM trong phiên Paradise.
- Build ESP-IDF 6.1 offline với dependency cục bộ từ dự án TamaNest. Hai map đều chứa libh717_cpu_c.a và không chứa libh717_core.a hoặc .rlib. AMOLED 2.16 tăng 736 byte so với bản gốc. LCD 1.54 đã sửa lỗi thiếu SIZE_LABEL.
- Chưa nạp board. Cần đo thực tế trước khi kết luận về tốc độ khởi động, FPS, độ trễ phím và khả năng tương thích của các game khác.

| Bản build | Kích thước | Còn trống trong slot 3 MiB | SHA-256 |
|---|---:|---:|---|
| AMOLED 2.16 | 3.116.704 B | 29.024 B | 596178ae9bb8a8c46f4752180a9acb76c9578a3f4e996a374051532e96c058d4 |
| LCD 1.54 | 3.104.192 B | 41.536 B | 149e0559aaf5c778b89a3ba2ce7e82dfe622ddd3f8d9b1934f8acad1312562ab |

## H717 trên nhân 1 và kết quả A/B

Bản AMOLED dùng ESP-IDF 6.1 với hai tùy chọn TAMANEST_H717_STEP_IRAM và TAMANEST_H717_SCHED_IRAM bật. Bản thử bật thêm TAMANEST_PARA_AB. Bản chơi thường tắt tùy chọn A/B để tránh tự chạy benchmark mỗi lần khởi động.

- H717 thuộc task Paradise trên nhân 1. Task UI ở nhân 0 nhận ảnh qua semaphore. Ba vùng 32 KiB trong PSRAM dành cho ảnh chờ, ảnh đang truyền và ảnh trước. Khi menu, chụp ảnh, restart hoặc thoát, task game đợi màn hình hoàn tất. Lệnh save vẫn chạy trong task sở hữu máy.
- Thử nghiệm đầu thiếu DMA cho I2S và reboot. Đã khôi phục firmware trước, sau đó chuyển bộ nhớ của core màu sang PSRAM ngay từ lúc boot với cấu hình IRAM. Board báo 65.639 B DMA còn trống và khối liên tục lớn nhất 32.768 B trước khi khởi tạo audio. Audio khởi tạo thành công.
- A/B dùng Glacier từ reset, B giả lập từ 2 đến 2,6 triệu chu kỳ. Không đọc hay ghi save Paradise trên SD trong benchmark. Mỗi lượt lưu và khôi phục trong RAM rồi so sánh từng byte. A và B cùng bật IRAM. A xử lý trên nhân 0 và vẽ đồng bộ từng ảnh dirty. B xử lý trên nhân 1, gộp ảnh và chuyển việc vẽ về nhân 0. Mỗi chế độ chạy một lượt, không suy ra lợi ích riêng của IRAM.
- Cả hai kết thúc ở 50.002.772 chu kỳ, PC 0x25dc, hash ảnh 38699dc5. Pix và Smart đọc ROM, khôi phục save nếu có và chạy 12 ảnh mỗi game. Chưa kiểm tra chơi dài, thao tác lưu thật, các game khác hoặc độ trễ phím đến pixel sáng.

| Đo trên thiết bị | A | B |
|---|---:|---:|
| Khởi tạo ROM | 109,315 ms | 93,628 ms |
| Đến khi gửi xong ảnh hoàn chỉnh đầu | 46,777 s | 32,287 s |
| Tổng thời gian chạy | 47,667 s | 33,172 s |
| Thời gian vẽ và gửi ảnh | 10,059 s | 0,367 s |
| Ảnh đã gửi | 2.910 | 12 |

Sau A/B, bản chơi thường thay giới hạn 3 giây cho vùng vẽ toàn màn bằng kiểm tra tiến độ. Nếu đang ghi pixel liên tục, giữ ảnh trước đến khi vùng vẽ hoàn tất. Khi ngừng ghi ít nhất 192.000 chu kỳ guest, ngủ hoặc cập nhật vùng nhỏ, cho phép hiện ảnh sau 40 ms. Kiểm tra trên 7 ROM với thời gian giả lập 10 ms mỗi lát, 100 triệu chu kỳ, khớp từng ảnh được chọn, trạng thái cuối và save. Chưa đo lại thời gian A/B cho thay đổi cuối này. Bản chơi thường có log mốc nhận phím đến lần gửi ảnh kế tiếp, không xác định quan hệ nhân quả hoặc thời điểm pixel sáng.

Bản AMOLED chơi thường có kích thước 3.120.192 byte, SHA-256 7575e78083479dae065874d332c6239272a3273f6a369b90ea7669e0c3b18af1. Dùng lệnh build AMOLED ở trên với thêm các tùy chọn sau.

```bash
-D TAMANEST_H717_STEP_IRAM=ON -D TAMANEST_H717_SCHED_IRAM=ON -D TAMANEST_PARA_AB=OFF
```
