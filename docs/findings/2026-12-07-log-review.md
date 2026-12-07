# Đọc lại log 2 tuần dùng engine C++ (25/11 – 07/12)

Người dùng báo: gõ trên web sai liên tục, không ghi lại được từng lỗi. Log `~/.cache/telexiva/engine.log*` chỉ có số liệu (không có nội dung gõ), 29.487 dòng, 8 phiên.

| Sự kiện | Số lần | Ý nghĩa |
|---|---|---|
| Lần sửa chữ (S2) | 6.371 | |
| **`learned field -> preedit`** | **831** | Ô bị chuyển sang nháp vì "dấu vân tay" đã học |
| **Sửa bằng Backspace giả (S3)** | **35** | Không chạy trên Wayland → chữ lặp |
| `s2_unreliable` | 10 | Ô làm hỏng lệnh sửa (5 lần dẫn tới học dấu vân tay) |
| `content_changed_after_edit` | 32 | Chữ vừa chèn không còn (trang tự đổi, hoặc lỗi chưa rõ) |
| `guard mismatch` | 7 | |
| `reset` giữa từ | 125 | Phần lớn ngay trước `focus_in` (người dùng chuyển ô) — bình thường |

## Nguyên nhân chính

1. **Ghi nhớ dấu vân tay (thêm 25/11) phản tác dụng.** Các dấu vân tay học được là `purpose=0 hints=65` và `hints=64`, chung cho hầu hết ô nhập Chrome. Sau một lần hỏng (có thể chỉ ở ChatGPT, hoặc là phát hiện nhầm), gần như mọi ô web chuyển sang nháp trong suốt phiên: 193, 267, 371 lần/ngày trong 3 ngày đầu.
2. **Backspace giả (S3).** Chrome/IBus đôi khi báo `surrounding=0` trong tích tắc (lẫn với ô ảo `fake` của IBus, focus nhảy qua lại ~13.000 lần). Engine chọn S3 đúng lúc đó → phím Backspace không tới ứng dụng → chữ lặp.

## Đã sửa

- Bỏ hẳn ghi nhớ dấu vân tay; nháp chỉ áp dụng cho ô hiện tại tới khi đổi focus.
- Không dùng S3 nữa: ô thật sự không có surrounding text → nháp.
- Chốt cách sửa theo từ: từ đã bắt đầu theo S2 giữ S2 tới hết từ, không đổi vì tín hiệu nhiễu.

## Giới hạn của việc đọc log

Log không chứa chữ nên không biết từng từ sai ra sao; `content_changed` (32) và 5 lần `s2_unreliable kind=mismatch` chưa rõ là lỗi thật hay phát hiện nhầm.
