# Phân loại ô nhập qua hệ thống trợ năng (AT-SPI)

## Vấn đề

Gõ không nháp (S2) cần ứng dụng xóa đúng chữ cũ. Ô `input`/`textarea` làm đúng; ô soạn thảo nâng cao (`contenteditable`: ChatGPT, Gemini, chat YouTube…) bỏ qua, làm sai, hoặc báo sai nội dung. Qua IBus, engine không phân biệt được: tên client luôn là `gnome-shell`, `hints` (64/65) giống nhau ở hầu hết ô Chrome.

## Đo (2026-12-07)

`tools/a11y_focus_probe.py` ghi loại ô mỗi khi focus đổi (không ghi nội dung). Người dùng click lần lượt các ô:

| Ô | role | tag | class (rút gọn) |
|---|---|---|---|
| Thanh địa chỉ Chrome | entry, single_line | (không có) | `OmniboxViewViews` |
| ChatGPT lúc vừa mở trang | entry | `textarea` | `pending-home-input` |
| ChatGPT khi bắt đầu gõ | entry (`xml-roles=textbox`) | `div` | `ProseMirror` |
| Gemini lúc đầu | entry | `textarea` | `gds-body-l` |
| Gemini khi gõ | entry (`xml-roles=textbox`) | `div` | `ql-editor` (Quill) |
| Chat YouTube | section | `div` | `yt-live-chat-text-input-field` |
| Trang dùng tiptap | entry | `div` | `tiptap ProseMirror` |
| Facebook | entry | `div` | (class tự sinh) |

**Phát hiện:** ChatGPT và Gemini dùng `textarea` khi trang vừa mở, rồi **thay bằng ô soạn thảo nâng cao khi bắt đầu gõ**, giải thích lỗi "mới vào ChatGPT là gõ sai".

## Quy tắc

`classify_field(tag)`: `input`, `textarea` hoặc không có thẻ (ô giao diện của ứng dụng) → **Plain** (S2); thẻ khác → **Rich** (nháp ở riêng ô đó); không đọc được → **Unknown** (giữ S2). Đổi loại giữa chừng (textarea → ProseMirror) thì chốt nháp và bắt đầu từ mới với cách đúng.

## Cài đặt

Engine nghe sự kiện `object:state-changed:focused` và `window:activate` qua libatspi (cần `libatspi2.0-dev` lúc build; không có thì engine chạy như cũ). Mỗi lần focus chỉ đọc thuộc tính `tag` của ô, timeout 250 ms.

## Chưa kiểm chứng

- VS Code (Electron) có báo sự kiện focus qua AT-SPI không.
- Chi phí hiệu năng khi Chrome bật cây trợ năng.
