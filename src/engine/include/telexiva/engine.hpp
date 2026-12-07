// SPDX-License-Identifier: GPL-3.0-or-later
//
// Engine: thực hiện EditAction của Composer trong một ứng dụng thật (FR-009).
//
// Không phụ thuộc IBus: mọi tương tác với ứng dụng đi qua giao diện Host, nên test
// được bằng một ô nhập giả (tests/engine). Lớp nối IBus nằm ở src/ibus.
//
// Chuyển từ prototype/telexiva_proto.py, giữ các bài học Phase 0:
//   - pass-through first (Composer);
//   - S2: delete_surrounding_text + commit; bù byte khi bản sao của Mutter còn cũ;
//   - đợi ô nhập xác nhận lần sửa trước (tối đa wait_ms), phím đến trong lúc đợi được xếp hàng;
//   - sửa hai bước khi có vùng chọn sau con trỏ (gợi ý tự điền của thanh địa chỉ);
//   - guard: chịu được báo trễ / trạng thái giữa chừng, không bao giờ xóa đoán;
//   - kiểm tra sau khi sửa: ô làm sai -> tự chuyển sang preedit (S1) cho tới khi đổi focus.
#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "telexiva/composer.hpp"

namespace telexiva {

struct Surrounding {
    std::u32string text;
    std::uint32_t cursor = 0;
    std::uint32_t anchor = 0;
};

// Những gì Engine cần từ môi trường (IBus, hoặc ô nhập giả khi test).
class Host {
public:
    virtual ~Host() = default;
    virtual void commit(const std::string& utf8) = 0;
    virtual void delete_surrounding(int offset, unsigned nchars) = 0;
    virtual Surrounding surrounding() = 0;
    virtual void forward_key(std::uint32_t keyval, std::uint32_t keycode, std::uint32_t state) = 0;
    virtual void update_preedit(const std::string& utf8) = 0;
    virtual void hide_preedit() = 0;
    // Xử lý một lượt sự kiện đang chờ (vòng lặp sự kiện lồng nhau khi đợi xác nhận).
    virtual bool iterate_main_loop() = 0;
    virtual double now_ms() = 0;
    // Chỉ ghi số liệu, không bao giờ ghi nội dung người dùng gõ (NFR-004).
    virtual void log(const std::string& line) = 0;
};

enum class Strategy { Auto, Preedit /*S1*/, Surrounding /*S2*/, ForwardKeys /*S3*/ };

struct EngineConfig {
    TelexOptions telex;
    Strategy strategy = Strategy::Auto;
    bool guard = true;
    double wait_ms = 100.0;  // trang web nặng có thể mất ~50 ms để xác nhận một lần sửa
    bool escape_restores_raw = true;   // Esc khi đang gõ: khôi phục chuỗi phím gốc
    const MacroTable* macros = nullptr;  // gõ tắt (FR-012)
};

struct Key {
    enum class Kind { Letter, Printable, Enter, Tab, Backspace, Escape, Navigation, Modifier, Other };
    Kind kind = Kind::Other;
    char32_t ch = 0;        // ký tự của phím (0 nếu không có)
    bool release = false;
    bool shortcut = false;  // có Ctrl/Alt/Super
    std::uint32_t keyval = 0, keycode = 0, state = 0;  // để forward lại nguyên phím
};

enum class Purpose { FreeForm, Password, Pin, Terminal, Url, Other };

// Loại ô đang được focus, đọc qua hệ thống trợ năng (AT-SPI), độc lập với IBus.
//   Plain: input/textarea, ô giao diện của ứng dụng (thanh địa chỉ…) -> S2 an toàn.
//   Rich:  ô soạn thảo nâng cao (contenteditable: ProseMirror/ChatGPT, Quill/Gemini,
//          chat YouTube…) -> hay bỏ qua/làm sai lệnh xóa -> dùng nháp ở riêng ô đó.
//   Unknown: không đọc được -> giữ S2 như cũ.
enum class FieldKind { Unknown, Plain, Rich };

// Phân loại từ thuộc tính trợ năng của ô (thẻ HTML "tag"). Đo trên máy người dùng
// (docs/findings/2026-12-07-field-classification.md).
// id/cls: thuộc tính id, class của ô (để nhận ra ô "tạm" mà trang sẽ thay bằng ô soạn thảo
// nâng cao ngay khi bắt đầu gõ: ChatGPT, Gemini).
FieldKind classify_field(std::string_view tag, std::string_view id = {}, std::string_view cls = {});

class Engine {
public:
    Engine(Host& host, EngineConfig config);

    // true = engine đã xử lý phím (ứng dụng không nhận phím gốc).
    bool process_key(const Key& key);

    void focus_in(const std::string& client);
    void focus_out();
    void reset();
    void set_capabilities(bool surrounding_text);
    void set_content_type(Purpose purpose, std::uint32_t hints);
    // Ô nhập vừa gửi surrounding text mới (= xác nhận lần sửa trước).
    void on_surrounding_changed();
    // Hệ thống trợ năng báo loại ô vừa được focus.
    void set_field_kind(FieldKind kind);
    [[nodiscard]] FieldKind field_kind() const { return field_kind_; }

    [[nodiscard]] bool preedit_mode() const { return preedit_mode_; }
    [[nodiscard]] Strategy effective_strategy() const;
    // Cách sửa cho phím hiện tại: từ đang gõ dở giữ nguyên cách đã chọn lúc bắt đầu từ
    // (Chrome đôi khi báo nhầm "không có surrounding text" trong tích tắc).
    [[nodiscard]] Strategy current_strategy() const;

private:
    struct PendingVerify {
        std::u32string expect, broken, ins;
        int tries = 3;
        double gap_ms = 0;
        bool risky = false;  // lần sửa dựa trên bản sao chữ chưa chắc mới: hỏng thì không kết luận về ô
    };

    bool handle(const Key& key);
    void drain_queue();
    bool apply_edit(const std::u32string& old, const EditAction& action, Strategy strategy);
    bool guard_ok(const std::u32string& old);
    unsigned mutter_safe_delete_count(const std::u32string& to_delete);
    bool selection_after_cursor();
    bool wait_confirm();  // true nếu ô nhập đã xác nhận (surrounding text mới)
    void check_pending_verify();
    void note_shown(const std::u32string& old, const std::u32string& now);
    std::size_t try_reattach(char32_t key);   // trả về số ký tự sau con trỏ thuộc cùng từ (sửa giữa từ)
    bool edit_mid_word(std::size_t right_len, char32_t key);
    void reset_word(const char* why);
    bool is_english_word(const std::u32string& word) const;

    bool process_preedit(const Key& key);
    void show_preedit();
    void commit_preedit(bool final);

    void log(const std::string& line);

    Host& host_;
    EngineConfig config_;
    Composer composer_;

    bool has_surrounding_ = false;
    Purpose purpose_ = Purpose::FreeForm;
    std::uint32_t hints_ = 0;
    std::string client_ = "?";

    std::vector<std::u32string> recent_;                   // các trạng thái shown trước đó
    std::optional<std::pair<std::u32string, double>> inflight_;  // chữ sau khi xóa, thời điểm
    std::optional<PendingVerify> pending_;
    std::optional<double> awaiting_confirm_;
    double last_edit_at_ = -1e9;
    bool waiting_ = false;
    bool edit_risky_ = false;  // lần sửa hiện tại phải đoán (chưa xác nhận / số byte không khớp)
    std::deque<Key> queue_;

    bool preedit_mode_ = false;  // ô này bỏ qua / làm sai lệnh xóa -> dùng nháp
    FieldKind field_kind_ = FieldKind::Unknown;
    std::u32string last_word_;     // từ vừa gõ xong (để Backspace xóa dấu cách là sửa tiếp được)
    bool last_word_fresh_ = false;
    std::string preedit_raw_;
    std::u32string preedit_shown_;
};

}  // namespace telexiva
