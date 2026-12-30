# Quy tắc giao diện Zenest AMOLED 2.16

Dùng tọa độ logic 480 cho nội dung, lề trái 16 và phải 464. Tiêu đề dùng grid_full_heading qua settings_grid_start hoặc draw_list. Dành y=424 cho hướng dẫn phím. Không đặt câu hoặc nhãn phím bằng khoảng trắng chèn tay.

| Loại trang | Điểm vào | Quy tắc |
| --- | --- | --- |
| Menu chữ lớn | run_list | Nhãn ngắn, tối đa 5 hàng hiển thị, scale 2, bước 70. Home giữ bố cục riêng. |
| Danh sách nhỏ | run_list và ui_dense_list | Chỉ bật chữ nhỏ cho danh sách nhiều dữ liệu như Time Zone và DLC. Dùng scale 1, 7 hàng, bước 48. Vẽ, cuộn và vùng chạm dùng chung quyết định. Các trang có ảnh, phím, giá trị phụ hay nhãn dài hơn dùng bố cục chuyên biệt hiện có. |
| Thanh mức và tiến trình | ui_meter | Nhãn giá trị tại y=156, scale 2. Thanh dùng chung NATIVE_BAR trên lưới kết xuất 384, giới hạn 0–100. Giữ xử lý phím và cách tính phần trăm ở nơi gọi. |
| Thông báo | ui_notice hoặc tool_msg | Một đoạn văn cho mỗi thông báo. Truyền nguyên câu. Các chuỗi rời, dòng rỗng và xuống dòng cũ được nối thành khoảng trắng. Dùng scale 1, tối đa 18 ký tự mỗi dòng, y=68, bước 44, 8 dòng mỗi trang. B sang trang tiếp. Trang cuối dùng phím của tác vụ. tool_msg cho phép C thoát sớm. |

Thông báo tiến trình tự chạy cần vừa một trang để tránh chờ phím. Tách dữ liệu có cấu trúc như mã QR, tên file, ngày giờ và cặp giá trị khỏi đoạn văn. Dùng ui_session_error cho lỗi phiên Pix, Smart và Paradise. Không vẽ lại nền riêng dưới đồng hồ hoặc pin. Dùng border_background theo tọa độ màn hình cho từng điểm nền.

Khi ghép tính năng mới, kiểm tra nhãn dài nhất, cuộn và chạm hàng đầu/cuối, chuyển từ danh sách sang thông báo, thanh mức 0/100, đổi pin 100 xuống 99 và giờ đổi phút với nền màu, ảnh và hiệu ứng viền.
