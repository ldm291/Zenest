# H717 Glacier — AMOLED 2.16, thử nghiệm riêng

Dữ liệu tại outputs/tamanest-116-cores/para-schedule/region tính từ gốc workspace. Xem board.csv, 1-*.serial.log, prototype.diff, SHA256SUMS. Không bật mặc định. Giữ lịch và đường truyền dải của benchmark. Không dùng ảnh đo thay production.

## Thiết kế và giới hạn

T18 (On/Meets) dùng Thumb, t18xjit.c có invalidation qua t18_jit_written. Học cách quản lý tuổi thọ mã dịch. Pix dùng CPU ARM với flash phân trang, tách PPU và cập nhật màn hình. Smart dùng unSP, tách sm_run theo deadline khỏi sm_picture565. Có thể dùng cách tổ chức phiên và bộ đếm, không dùng chung decoder, ngoại vi, IRQ hoặc cấu trúc save. Chưa đối chiếu riêng P hay toàn bộ Meets. NOTICE.md của TamaNest có điều khoản bổ sung, Tamacube và Capybara dùng GPLv3. Không nhập mã core khác vào translator.

Mô hình ARM Thumb tham chiếu https://developer.arm.com/documentation/dui0552/a/ . NVIC, SysTick và exception phải quan sát đúng biên lệnh. Ánh xạ SRAM 0x18000000, PRAM 64 KiB, cửa sổ XIP và timer là theo emulator. Chưa có trace silicon Sonix xác nhận 96 MHz, wait states hoặc chu kỳ DMA. Hai emulator khớp vẫn có thể cùng sai.

S3 LX7 240 MHz, PSRAM 80 MHz, I-cache 32 KiB line 32, D-cache 64 KiB line 64 theo cấu hình. Theo https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/performance/speed.html và https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/memory-types.html cần kiểm soát working set flash, tránh chiếm RAM DMA. ELF region đầu có h717_step IRAM 4037c5f0, region2 flash 4203b39c dài 808 byte, entry a1,64 và truy cập stack. CCOUNT bao gồm chi phí trong đoạn đo và có thể chịu preemption. Chưa tách miss, pipeline stall, spill, giá từng nhánh hay guard. Build UI cũ 3135696 byte chỉ dư 10032 trong slot 3 MiB, không phải ngân sách của ảnh đo.

Interpreter vẫn bao phủ mã động và các biên bất thường. HLE rẻ khi đã chứng minh đầy đủ nhưng dễ sai thứ tự ghi. Chọn AOT C viết tay để kiểm tra cạnh trực tiếp trước khi làm generator hoặc JIT cần bộ nhớ thực thi và invalidation. V1 nối 648e và 64b0 qua đọc stack, unpack và TBB 64d4. V2 thử thêm store 648c, chặn alias, MMIO và địa chỉ không hợp lệ. Guard Glacier, CRC PRAM b8f398da theo generation, ngân sách và trạng thái xử lý sự kiện. Khi không đủ điều kiện trả 0 trước commit. Không suy ra PRAM bất biến. Kiểm tra deadline của harness chỉ dành cho lịch đã thử.

edges.csv là cạnh quan sát từ replay đơn bước, bỏ bước tuần tự +2/+4, có thể lẫn exception. calls.csv lọc 53 cạnh BL khớp đích immediate, chưa phủ BLX, bảng nhảy khác hoặc mã chưa đi qua. 6700→648c và 64d4→64dc cùng 407904 lần, 64d4→6558 có 10585. Tần suất này không phải tỷ lệ thời gian. 4382 SUBS, 4384 NOP, 4386 BPL là đếm lùi theo trace cũ. Kết quả trước giảm khoảng chờ 3.053 xuống 1.975 s vẫn chỉ thay đổi rất ít pixel. Không bỏ vòng này theo PC.

## Đo trên thiết bị

Mỗi dòng dưới tính giây wall sau chuẩn bị. AB BA AB, mỗi thử nghiệm 3 cặp trong các boot dùng chung, không phải sáu cold boot. pair1 chạy 0–3, pair2 chạy 4–6 với 6 bỏ B. place chạy 0–5. Lượt region đầu bị giới hạn thời gian, giữ log riêng và phục hồi. Không gộp vào cặp hoàn chỉnh.

|Phép thử|A theo cặp|B theo cặp|
|---|---|---|
|region2 v1 off/on|11.692240 / 11.685908 / 11.687467|11.563825 / 11.574891 / 11.505150|
|PRAM PSRAM/internal, TE cache cả hai|11.653760 / 11.649680 / 11.647726|11.653978 / 11.655290 / 11.645070|

Glacier từ 1024002702 đến 1034002702, PC cuối 648e. Chỉ 10 triệu chu kỳ đầu. V1 3321/5671 lần nhận, 76183/3758401 lệnh. Median core inclusive 10.8334→10.6707 s, CCOUNT 2588075390→2548984488, wait 490→531 ms, scale 74 ms, blit call 84 ms. Không cộng các chỉ số lồng nhau. Hai PIC cách nhau khoảng 4.9 s, ảnh thứ hai đổi 16384 pixel. Có và không B cùng hash ở cả hai mốc nên n=0 phản hồi xác định, không báo percentile hay FPS. Không đo pixel sáng.

PRAM nội giảm free internal 168931→103391, DMA 161231→95691, largest 108544→44032, PSRAM free 5937624→6003164, stack watermark 4132. Không giữ. Chuẩn bị 8.931→0.521 s giữa hai build khi dùng te_setup cache tại 0x8c808 có guard index CRC 17dec99b, live wait và overlay unique, fallback scan. Cần A/B riêng cùng binary và save thật chỉ đọc trước khi quy lợi ích cho menu.

## Tái lập host

Từ work/tamanest-116-cores dùng O=$PWD/../../outputs/tamanest-116-cores/para-schedule/region. Sao chép bộ thử sang thư mục kết quả mới cùng cấp trước khi chạy lại vì checkpoint dùng tạo độc quyền. bash "$O/v2.sh" chạy clang ASan/UBSan và cmp với CSV C cùng checkpoint Rust đã lưu. bash "$O/compare.sh" dùng oracle đã build và fixture H717ROM1. python3 "$O/report.py" tổng hợp log và diff. Dùng cấu hình build-gameplay-safe đã lưu với TAMANEST_REGION_CHECKPOINT trỏ GLACIER.CHK và idf.py -B build-gameplay-safe build. Nguồn hiện tại là v2 và harness placement, dùng v1.inc, v1.c và pair1.inc hoặc pair2.inc cho phiên bản đo AOT. Không chạy script ghi board từ backup cũ.

V2 qua scene 48, hai replay 153, boundaries.log PASS. 341195 lệnh nhận trong scene, 14531/43970 probes. Host.csv (tên file host.csv) không tăng ổn định. H717_XIP_SPLIT riêng sửa BL qua trang 10069ffe trên Land, Sky, Water và giá trị khởi tạo timer/PMU. Bảy bản qua so CSV chu kỳ, PC, số frame từng lát và checkpoint/save cuối, chưa phải replay tương tác trên bảy ROM. Chưa xác minh mọi thanh ghi tại mỗi lệnh, thời gian guest gốc, toàn đường save/load UI, profiler off, DMA lỗi và chuyển ngữ cảnh bất kỳ. Ưu tiên đo TE cache riêng rồi lấy mẫu chi phí ngoài region2 trên toàn cảnh và ghép cặp input theo cùng thời điểm guest.
