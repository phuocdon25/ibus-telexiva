// SPDX-License-Identifier: GPL-3.0-or-later
#include "telexiva/engine.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace telexiva {

namespace {

constexpr std::uint32_t kKeyvalBackSpace = 0xff08;  // X keysym
constexpr std::uint32_t kKeycodeBackSpace = 14;     // evdev
constexpr std::uint32_t kReleaseMask = 1u << 30;    // IBUS_RELEASE_MASK

bool ends_with(const std::u32string& s, const std::u32string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::size_t utf8_size(const std::u32string& s) { return u32_to_utf8(s).size(); }

// Chữ cái (ASCII hoặc chữ Latin có dấu của tiếng Việt).
bool is_word_char(char32_t c) {
    return (c < 0x80 && ((c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z'))) ||
           (c >= 0xC0 && c <= 0x1EF9 && c != 0xD7 && c != 0xF7);
}

// Phím có thể làm đổi chữ đã gõ (dấu thanh, mũ, móc, đ).
bool is_modifier_key(char32_t c) {
    switch (c < 0x80 ? static_cast<char32_t>(std::tolower(static_cast<int>(c))) : c) {
        case U's': case U'f': case U'r': case U'x': case U'j': case U'z':
        case U'w': case U'a': case U'e': case U'o': case U'd':
            return true;
        default:
            return false;
    }
}

bool is_code_char(char32_t c) {
    return c == U'_' || c == U'.' || c == U'/' || c == U'@' || c == U':' || c == U'\\' || c == U'$' ||
           c == U'#' || c == U'=' || c == U'~' || c == U'<' || c == U'>';
}

std::string fmt(const char* format, double a = 0, double b = 0, double c = 0, double d = 0) {
    char buf[256];
    std::snprintf(buf, sizeof buf, format, a, b, c, d);
    return buf;
}

const char* strategy_name(Strategy s) {
    switch (s) {
        case Strategy::Preedit: return "s1";
        case Strategy::Surrounding: return "s2";
        case Strategy::ForwardKeys: return "s3";
        default: return "auto";
    }
}

}  // namespace

Engine::Engine(Host& host, EngineConfig config)
    : host_(host), config_(config), composer_(config.telex) {
    composer_.set_macros(config.macros);
}

void Engine::log(const std::string& line) { host_.log("[" + client_ + "] " + line); }

Strategy Engine::effective_strategy() const {
    if (config_.strategy != Strategy::Auto) {
        return config_.strategy;
    }
    if (preedit_mode_ || field_kind_ == FieldKind::Rich) {
        return Strategy::Preedit;  // ô soạn thảo nâng cao: dùng nháp ở riêng ô này
    }
    // Ô không đọc được chữ quanh con trỏ (terminal…): dùng nháp. Không dùng Backspace giả (S3):
    // trên GNOME Wayland phím forward không tới ứng dụng, chỉ sinh chữ lặp (log: 35 lần).
    if (purpose_ == Purpose::Terminal || !has_surrounding_) {
        return Strategy::Preedit;
    }
    return Strategy::Surrounding;
}

Strategy Engine::current_strategy() const {
    if (!preedit_raw_.empty()) {
        return Strategy::Preedit;  // đang có nháp: viết tiếp vào nháp
    }
    if (!composer_.raw().empty() && !preedit_mode_) {
        // Từ đã bắt đầu theo S2 (chữ đã nằm trong ứng dụng): giữ S2 tới hết từ.
        return config_.strategy == Strategy::ForwardKeys ? Strategy::ForwardKeys : Strategy::Surrounding;
    }
    return effective_strategy();
}

// ---------------------------------------------------------------------------
// Phím
// ---------------------------------------------------------------------------

bool Engine::process_key(const Key& key) {
    if (waiting_) {
        // Phím đến trong lúc đang đợi xác nhận: giữ lại, xử lý sau đúng thứ tự.
        if (key.release) {
            return !queue_.empty();
        }
        queue_.push_back(key);
        return true;
    }
    const bool handled = handle(key);
    drain_queue();
    return handled;
}

void Engine::drain_queue() {
    while (!queue_.empty()) {
        const Key key = queue_.front();
        queue_.pop_front();
        if (handle(key)) {
            continue;
        }
        // Phím lẽ ra đi thẳng nhưng đã bị giữ lại: chèn bằng commit (chữ, số, dấu câu).
        if ((key.kind == Key::Kind::Letter || key.kind == Key::Kind::Printable) && !key.shortcut) {
            host_.commit(u32_to_utf8(std::u32string(1, key.ch)));
            log("queued key replayed via commit");
        } else {
            host_.forward_key(key.keyval, key.keycode, key.state);
            log("queued key replayed via forward");
        }
    }
}

bool Engine::handle(const Key& key) {
    // Nhấn Ctrl/Alt/Super khi đang có nháp: chốt nháp NGAY LÚC ĐÓ, trước khi phím tắt (Ctrl+A…)
    // tới. Nếu chốt cùng lúc với phím tắt, chữ chốt và phím tắt đi hai đường khác nhau và có
    // thể tới ứng dụng sai thứ tự: Ctrl+A chọn hết rồi chữ chốt thay vùng chọn -> không xóa hết.
    if (!key.release && key.kind == Key::Kind::Modifier && !preedit_raw_.empty()) {
        switch (key.keyval) {
            case 0xffe3: case 0xffe4:  // Control_L/R
            case 0xffe9: case 0xffea:  // Alt_L/R
            case 0xffeb: case 0xffec:  // Super_L/R
            case 0xffe7: case 0xffe8:  // Meta_L/R
                commit_preedit(true);
                log("modifier -> commit preedit");
                break;
            default:
                break;
        }
    }
    if (key.release || key.kind == Key::Kind::Modifier) {
        return false;
    }
    // "Từ vừa gõ xong" chỉ còn hiệu lực cho đúng phím kế tiếp (Backspace xóa dấu cách).
    const bool last_word_usable = last_word_fresh_;
    last_word_fresh_ = false;
    if (purpose_ == Purpose::Password || purpose_ == Purpose::Pin) {
        return false;  // FR-011
    }
    if (key.shortcut) {
        if (preedit_mode_ && !preedit_raw_.empty()) {
            commit_preedit(true);
        }
        reset_word("shortcut");
        return false;
    }
    const bool is_letter = key.kind == Key::Kind::Letter;

    if (pending_) {
        check_pending_verify();
    }
    // Ngữ cảnh code (FR-013): nếu không biết ký tự trước từ (sau khi click), đọc từ ô nhập.
    if (is_letter && composer_.raw().empty() && !composer_.frozen() && composer_.prev_char() == 0 &&
        has_surrounding_) {
        const Surrounding s = host_.surrounding();
        if (s.cursor > 0 && s.cursor <= s.text.size()) {
            composer_.set_prev_char(s.text[s.cursor - 1]);
        }
    }

    if (current_strategy() == Strategy::Preedit) {
        return process_preedit(key);
    }
    const Strategy strategy = current_strategy();

    if (!is_letter) {
        if (key.kind == Key::Kind::Escape && config_.escape_restores_raw && !composer_.raw().empty() &&
            !composer_.frozen()) {
            // Esc khi đang gõ: engine đoán sai -> khôi phục chuỗi phím gốc (tét -> tes).
            const std::u32string old = composer_.shown();
            const EditAction a = composer_.restore_raw();
            if (a.kind == EditAction::Kind::Replace && apply_edit(old, a, strategy)) {
                log("escape -> restore raw");
                return true;  // nuốt Esc: lần bấm này dùng để khôi phục, không đóng hộp thoại
            }
            return false;
        }
        if (key.kind == Key::Kind::Printable || key.kind == Key::Kind::Enter || key.kind == Key::Kind::Tab) {
            const std::u32string old = composer_.shown();
            const char32_t c = key.kind == Key::Kind::Printable ? key.ch : 0;
            const bool had_word = !composer_.raw().empty() && !composer_.frozen();
            const WordEndResult r = composer_.word_end(c);
            std::u32string finished = old;
            if (r.fix.kind == EditAction::Kind::Replace) {
                log(c == U'@' ? "email_local_part -> restore raw" : "finalize restore");
                if (apply_edit(old, r.fix, strategy)) {
                    finished = old.substr(0, old.size() - std::min(r.fix.delete_count, old.size())) +
                               utf8_to_u32(r.fix.insert);
                }
            }
            if (c != 0 && !awaiting_confirm_) {
                awaiting_confirm_ = host_.now_ms();  // ký tự này đi thẳng vào ô
            }
            // Nhớ từ vừa xong nếu kết thúc bằng một ký tự in được (dấu cách, dấu câu).
            last_word_ = finished;
            last_word_fresh_ = had_word && c != 0 && c != U'@' && !finished.empty();
        } else if (key.kind == Key::Kind::Backspace && composer_.raw().empty() && last_word_usable) {
            // Backspace ngay sau khi gõ xong một từ (xóa dấu cách): nhặt lại từ đó từ bộ nhớ,
            // không cần đọc ô nhập (ô có thể chưa kịp cập nhật khi gõ nhanh). học␣ ⌫ s -> hóc.
            if (!is_english_word(last_word_) && composer_.attach(last_word_)) {
                log("backspace -> reattach last word len=" + std::to_string(last_word_.size()));
            }
            recent_.clear();
            inflight_.reset();
            pending_.reset();
            awaiting_confirm_ = host_.now_ms();  // ô nhập sẽ gửi nội dung mới sau khi xóa
            return false;
        } else if (key.kind == Key::Kind::Backspace && !composer_.raw().empty() && !composer_.frozen()) {
            // Backspace trong lúc gõ: ứng dụng xóa ký tự cuối; Composer nhớ phần còn lại để
            // vẫn sửa dấu được (việt -> Backspace -> việ -> s -> viế).
            std::u32string rest = composer_.shown();
            rest.pop_back();
            if (rest.empty() || !composer_.attach(rest)) {
                composer_.reset();
            }
            recent_.clear();
            inflight_.reset();
            pending_.reset();
            awaiting_confirm_ = host_.now_ms();
            return false;
        } else {
            composer_.reset();
        }
        recent_.clear();
        inflight_.reset();
        return false;  // phím đi thẳng tới ứng dụng
    }

    if (composer_.raw().empty() && !composer_.frozen() && has_surrounding_ && is_modifier_key(key.ch)) {
        if (const std::size_t right = try_reattach(key.ch); right > 0) {
            return edit_mid_word(right, key.ch);
        }
    }
    const std::u32string old = composer_.shown();
    const bool was_frozen = composer_.frozen();
    const EditAction a = composer_.letter(static_cast<char>(key.ch));
    if (!was_frozen && composer_.frozen()) {
        log("code_context -> keep word");
    }
    if (a.kind == EditAction::Kind::PassThrough) {
        note_shown(old, composer_.shown());
        // Ô nhập sắp nhận chữ này: lần sửa kế tiếp phải đợi ô cập nhật xong (gõ nhanh
        // "ddaps": s đến khi ô chưa ghi nhận p -> tính sai số byte -> "đapáp").
        if (!awaiting_confirm_) {
            awaiting_confirm_ = host_.now_ms();
        }
        if (pending_ && !composer_.frozen()) {
            pending_->expect.push_back(key.ch);
            pending_->broken.push_back(key.ch);
            pending_->ins.push_back(key.ch);
        }
        return false;
    }
    if (apply_edit(old, a, strategy)) {
        return true;
    }
    // Guard chặn: không chắc nội dung ô nhập. Phần còn lại của từ đi thẳng.
    composer_.freeze();
    recent_.clear();
    inflight_.reset();
    return false;
}

std::size_t Engine::try_reattach(char32_t key) {
    // Nhặt lại từ ngay trước con trỏ (sau click, mũi tên, Space rồi Backspace…) để sửa dấu.
    const Surrounding s = host_.surrounding();
    const std::size_t cursor = std::min<std::size_t>(s.cursor, s.text.size());
    if (s.anchor != s.cursor) {
        return 0;  // đang có vùng chọn
    }
    // Con trỏ ở giữa từ: chỉ nhận phím dấu thanh (s f r x j z), vì dấu thanh đặt theo cả âm tiết
    // (hoa|ng + f -> hoàng). Phím khác (chữ, mũ, móc) chèn giữa từ như bình thường.
    std::size_t right = 0;
    if (cursor < s.text.size() && is_word_char(s.text[cursor])) {
        const char32_t k = static_cast<char32_t>(std::tolower(static_cast<int>(key < 0x80 ? key : 0)));
        if (k != U's' && k != U'f' && k != U'r' && k != U'x' && k != U'j' && k != U'z') {
            return 0;
        }
        while (cursor + right < s.text.size() && is_word_char(s.text[cursor + right]) && right < 12) {
            ++right;
        }
        if (cursor + right < s.text.size() && is_word_char(s.text[cursor + right])) {
            return 0;  // từ quá dài
        }
    }
    std::size_t b = cursor;
    while (b > 0 && is_word_char(s.text[b - 1]) && cursor - b < 12) {
        --b;
    }
    if (b == cursor || (b > 0 && is_word_char(s.text[b - 1]))) {
        return 0;  // không có từ, hoặc từ quá dài (không phải tiếng Việt)
    }
    if (b > 0 && is_code_char(s.text[b - 1])) {
        return 0;  // ngữ cảnh code (FR-013)
    }
    const std::u32string word = s.text.substr(b, cursor - b + right);
    if (is_english_word(word)) {
        return 0;  // từ tiếng Anh: không nhặt lại (test + s -> tests)
    }
    if (composer_.attach(word)) {
        recent_.clear();
        inflight_.reset();
        log("reattach len=" + std::to_string(word.size()) + " right=" + std::to_string(right));
        return right;
    }
    return 0;
}

bool Engine::edit_mid_word(std::size_t right_len, char32_t key) {
    // Composer đang giữ cả từ (trái + phải con trỏ). Áp phím dấu thanh cho cả âm tiết, rồi
    // thay nguyên từ: xóa phần trái và phải con trỏ, chèn từ mới (con trỏ về cuối từ).
    const std::u32string old = composer_.shown();
    const EditAction a = composer_.letter(static_cast<char>(key));
    const std::u32string now = composer_.shown();
    composer_.reset();
    if (a.kind != EditAction::Kind::Replace || now == old) {
        return false;  // phím không đổi gì: để ứng dụng chèn như bình thường
    }
    const std::size_t left_len = old.size() - right_len;
    host_.delete_surrounding(-static_cast<int>(left_len), static_cast<unsigned>(left_len + right_len));
    host_.commit(u32_to_utf8(now));
    log("midword_edit left=" + std::to_string(left_len) + " right=" + std::to_string(right_len));
    return true;
}

void Engine::note_shown(const std::u32string& old, const std::u32string& now) {
    if (old != now) {
        recent_.push_back(old);
        if (recent_.size() > 2) {
            recent_.erase(recent_.begin());
        }
    }
}

void Engine::reset_word(const char* why) {
    if (!composer_.raw().empty()) {
        log(std::string("reset why=") + why);
    }
    composer_.reset();
    recent_.clear();
    inflight_.reset();
}

// ---------------------------------------------------------------------------
// Thực hiện một lần sửa (S2 / S3)
// ---------------------------------------------------------------------------

bool Engine::apply_edit(const std::u32string& old, const EditAction& action, Strategy strategy) {
    edit_risky_ = false;
    const std::u32string ins = utf8_to_u32(action.insert);
    std::size_t n_del = action.delete_count;
    const std::size_t p = old.size() - std::min(n_del, old.size());
    const std::u32string now = old.substr(0, p) + ins;

    if (n_del && strategy == Strategy::Surrounding) {
        const bool confirmed = wait_confirm();
        edit_risky_ = !confirmed;
        // Kiểm tra lần sửa trước ngay bây giờ (không đợi phím sau): nếu ô làm hỏng nó thì
        // chuyển sang nháp trước khi làm hỏng thêm (ChatGPT khi gõ nhanh). Chỉ khi ô nhập đã
        // xác nhận: nếu chưa, bản sao chữ có thể còn cũ và kết luận sẽ sai.
        if (pending_ && confirmed) {
            check_pending_verify();
            if (preedit_mode_) {
                return false;
            }
        }
    }
    if (n_del && !guard_ok(old)) {
        return false;
    }
    if (n_del) {
        inflight_ = std::make_pair(old.substr(0, p), host_.now_ms());
    }

    std::u32string to_delete = old.substr(p);
    if (n_del && strategy == Strategy::Surrounding && !ins.empty() && selection_after_cursor()) {
        // Thanh địa chỉ Chrome: gợi ý tự điền đang bôi đen sau con trỏ, Chrome bỏ qua lệnh
        // xóa khi có vùng chọn (gox -> "goõ"). Bước 1: commit, Chrome thay vùng chọn.
        // Bước 2: đợi xác nhận, rồi xóa (phần cũ + phần vừa chèn) và chèn lại.
        host_.commit(u32_to_utf8(ins));
        awaiting_confirm_ = host_.now_ms();
        wait_confirm();
        to_delete += ins;
        n_del = to_delete.size();
        log(fmt("selection_after_cursor -> two_phase del=%.0f", static_cast<double>(n_del)));
    }
    if (n_del) {
        if (strategy == Strategy::Surrounding) {
            const unsigned n = mutter_safe_delete_count(to_delete);
            host_.delete_surrounding(-static_cast<int>(n), n);
        } else {
            for (std::size_t i = 0; i < n_del; ++i) {
                host_.forward_key(kKeyvalBackSpace, kKeycodeBackSpace, 0);
                host_.forward_key(kKeyvalBackSpace, kKeycodeBackSpace, kReleaseMask);
            }
        }
    }
    if (!ins.empty()) {
        host_.commit(u32_to_utf8(ins));
    }
    note_shown(old, now);
    if (strategy == Strategy::Surrounding && n_del) {
        const double t = host_.now_ms();
        pending_ = PendingVerify{now, old + ins, ins, 3, t - last_edit_at_, edit_risky_};
        last_edit_at_ = t;
        awaiting_confirm_ = t;
    }
    log(std::string("replace strategy=") + strategy_name(strategy) + " del=" + std::to_string(n_del) +
        " ins=" + std::to_string(ins.size()));
    return true;
}

bool Engine::guard_ok(const std::u32string& old) {
    if (!config_.guard || !has_surrounding_) {
        return true;
    }
    const Surrounding s = host_.surrounding();
    const std::uint32_t cursor = std::min<std::uint32_t>(s.cursor, static_cast<std::uint32_t>(s.text.size()));
    const std::uint32_t anchor = std::min<std::uint32_t>(s.anchor, static_cast<std::uint32_t>(s.text.size()));
    const std::u32string before = s.text.substr(0, cursor);

    std::vector<std::u32string> candidates;
    if (!old.empty()) {
        candidates.push_back(old);
    }
    for (const auto& r : recent_) {
        if (!r.empty()) {
            candidates.push_back(r);
        }
    }
    // Ngay sau một lần sửa, ô nhập có thể báo trạng thái "đã xóa, chưa chèn" (0,5 giây).
    if (inflight_ && host_.now_ms() - inflight_->second < 500 && !inflight_->first.empty()) {
        candidates.push_back(inflight_->first);
    }
    if (candidates.empty()) {
        candidates.emplace_back();
    }
    auto any_suffix = [&](const std::u32string& text) {
        return std::any_of(candidates.begin(), candidates.end(),
                           [&](const std::u32string& c) { return ends_with(text, c); });
    };
    // Vùng chọn SAU con trỏ (gợi ý tự điền) không ảnh hưởng.
    if (anchor >= cursor && any_suffix(before)) {
        return true;
    }
    if (anchor != cursor && any_suffix(s.text.substr(0, anchor))) {
        log(fmt("guard matched_by=anchor cursor=%.0f anchor=%.0f", cursor, anchor));
        return true;
    }
    log(fmt("guard mismatch before_len=%.0f cursor=%.0f anchor=%.0f shown_len=%.0f",
            static_cast<double>(before.size()), cursor, anchor, static_cast<double>(old.size())));
    return false;
}

unsigned Engine::mutter_safe_delete_count(const std::u32string& to_delete) {
    // Mutter đổi số KÝ TỰ sang số BYTE bằng bản sao surrounding text của nó. Khi bản sao
    // là một trạng thái cũ của từ, chọn số ký tự k sao cho k ký tự cuối của bản sao có
    // cùng số byte với phần cần xóa thật (gocs + o -> "gócốc" nếu không bù).
    const auto fallback = static_cast<unsigned>(to_delete.size());
    if (!has_surrounding_) {
        return fallback;
    }
    const Surrounding s = host_.surrounding();
    const std::u32string view = s.text.substr(0, std::min<std::size_t>(s.cursor, s.text.size()));
    if (ends_with(view, to_delete)) {
        return fallback;  // bản sao đã mới
    }
    if (inflight_ && !inflight_->first.empty() && ends_with(view, inflight_->first)) {
        return fallback;  // Mutter đang cập nhật dở ("đã xóa, chưa chèn")
    }
    if (std::none_of(recent_.begin(), recent_.end(),
                     [&](const std::u32string& r) { return !r.empty() && ends_with(view, r); })) {
        edit_risky_ = true;
        return fallback;  // không nhận ra bản sao
    }
    const std::size_t want = utf8_size(to_delete);
    std::size_t total = 0;
    for (std::size_t k = 1; k <= view.size(); ++k) {
        total += utf8_size(view.substr(view.size() - k, 1));
        if (total == want) {
            log(fmt("delete_byte_compensated chars=%.0f->%.0f bytes=%.0f",
                    static_cast<double>(to_delete.size()), static_cast<double>(k), static_cast<double>(want)));
            return static_cast<unsigned>(k);
        }
        if (total > want) {
            break;
        }
    }
    log("delete_byte_mismatch");
    edit_risky_ = true;
    return fallback;
}

bool Engine::selection_after_cursor() {
    if (!has_surrounding_) {
        return false;
    }
    const Surrounding s = host_.surrounding();
    return s.anchor > s.cursor;
}

bool Engine::wait_confirm() {
    if (!awaiting_confirm_) {
        return true;
    }
    const double start = host_.now_ms();
    if (start - *awaiting_confirm_ > 300) {
        awaiting_confirm_.reset();  // quá cũ: ô nhập không gửi xác nhận
        return false;
    }
    waiting_ = true;
    while (awaiting_confirm_ && host_.now_ms() - start < config_.wait_ms) {
        host_.iterate_main_loop();
    }
    waiting_ = false;
    const bool confirmed = !awaiting_confirm_;
    log(fmt("wait_confirm waited_ms=%.1f confirmed=%.0f queued=%.0f", host_.now_ms() - start,
            confirmed ? 1.0 : 0.0, static_cast<double>(queue_.size())));
    awaiting_confirm_.reset();
    return confirmed;
}

void Engine::on_surrounding_changed() {
    if (awaiting_confirm_) {
        log(fmt("confirm_ms=%.1f", host_.now_ms() - *awaiting_confirm_));
        awaiting_confirm_.reset();
    }
}

void Engine::check_pending_verify() {
    if (!pending_ || !has_surrounding_) {
        pending_.reset();
        return;
    }
    const Surrounding s = host_.surrounding();
    const std::u32string b1 = s.text.substr(0, std::min<std::size_t>(s.cursor, s.text.size()));
    const std::u32string b2 = s.text.substr(0, std::min<std::size_t>(s.anchor, s.text.size()));
    auto either = [&](const std::u32string& suffix) { return ends_with(b1, suffix) || ends_with(b2, suffix); };

    if (either(pending_->expect)) {
        pending_.reset();
        return;
    }
    if (awaiting_confirm_) {
        // Ô nhập chưa xác nhận: surrounding text có thể còn cũ, chưa kết luận được.
        if (--pending_->tries <= 0) {
            pending_.reset();
        }
        return;
    }
    const PendingVerify pv = *pending_;
    pending_.reset();
    if (!either(pv.ins)) {
        // Chữ engine vừa chèn không còn: trang tự thay nội dung (chọn gợi ý…). Không phải lỗi S2.
        log("content_changed_after_edit (keep S2)");
        reset_word("content_changed");
        return;
    }
    // Chữ engine chèn vẫn ở đó nhưng phần trước sai (taoạo, gống…): ô không đáng tin với S2.
    if (pv.risky) {
        // Lần sửa đó engine phải đoán (bản sao chữ chưa mới): lỗi do engine, không phải do ô.
        // Không chuyển cả ô sang nháp (trước đây: một lần gõ nhanh đẩy ô bình thường sang nháp).
        log("s2_failed_after_guess (keep S2)");
        reset_word("s2_failed_guess");
        return;
    }
    // Chỉ ô hiện tại, tới khi đổi focus. (Đã bỏ việc ghi nhớ theo "dấu vân tay" purpose/hints:
    // hints=64/65 là của hầu hết ô Chrome, nên một lần hỏng đã kéo cả web sang nháp.)
    preedit_mode_ = true;
    log(std::string("s2_unreliable kind=") + (either(pv.broken) ? "ignored" : "mismatch") +
        " -> preedit purpose=" + std::to_string(static_cast<int>(purpose_)) + " hints=" + std::to_string(hints_));
    reset_word("s2_unreliable");
}

// ---------------------------------------------------------------------------
// Preedit (S1)
// ---------------------------------------------------------------------------

bool Engine::process_preedit(const Key& key) {
    if (key.kind == Key::Kind::Letter) {
        preedit_raw_.push_back(static_cast<char>(key.ch));
        show_preedit();
        return true;
    }
    if (key.kind == Key::Kind::Backspace && !preedit_raw_.empty()) {
        // Xóa một ký tự đang hiển thị, giữ dấu của phần còn lại (tạo -> tạ).
        const std::u32string target = preedit_shown_.substr(0, preedit_shown_.empty() ? 0 : preedit_shown_.size() - 1);
        std::string popped;
        while (!preedit_raw_.empty() &&
               utf8_to_u32(transform(preedit_raw_, config_.telex)).size() >= preedit_shown_.size()) {
            popped.insert(popped.begin(), preedit_raw_.back());
            preedit_raw_.pop_back();
        }
        for (char k : popped) {
            if (utf8_to_u32(transform(preedit_raw_ + k, config_.telex)) == target) {
                preedit_raw_ += k;
                break;
            }
        }
        if (preedit_raw_.empty()) {
            host_.hide_preedit();
            preedit_shown_.clear();
        } else {
            show_preedit();
        }
        return true;
    }
    if (key.kind == Key::Kind::Escape && !preedit_raw_.empty() && config_.escape_restores_raw) {
        host_.hide_preedit();
        host_.commit(preedit_raw_);  // Esc: giữ nguyên chuỗi phím gốc
        preedit_raw_.clear();
        preedit_shown_.clear();
        return true;
    }
    commit_preedit(true);
    return false;
}

void Engine::show_preedit() {
    const std::string text = transform(preedit_raw_, config_.telex);
    host_.update_preedit(text);
    preedit_shown_ = utf8_to_u32(text);
}

void Engine::commit_preedit(bool final) {
    if (!preedit_raw_.empty()) {
        const std::string text =
            final ? finalize(preedit_raw_, config_.telex) : transform(preedit_raw_, config_.telex);
        host_.hide_preedit();
        host_.commit(text);
    }
    preedit_raw_.clear();
    preedit_shown_.clear();
}

// ---------------------------------------------------------------------------
// Sự kiện từ ứng dụng
// ---------------------------------------------------------------------------

void Engine::focus_in(const std::string& client) {
    client_ = client.empty() ? "-" : client;
    reset_word("focus_in");
    if (preedit_mode_) {
        log("preedit_mode off (focus changed)");
    }
    preedit_mode_ = false;  // ô mới: thử lại không nháp
    preedit_raw_.clear();
    preedit_shown_.clear();
    pending_.reset();
    last_word_fresh_ = false;
    log(fmt("focus_in surrounding=%.0f purpose=%.0f hints=%.0f", has_surrounding_ ? 1 : 0,
            static_cast<double>(purpose_), static_cast<double>(hints_)));
}

void Engine::focus_out() {
    reset_word("focus_out");
    preedit_raw_.clear();
    preedit_shown_.clear();
}

void Engine::reset() {
    reset_word("reset");
    preedit_raw_.clear();
    preedit_shown_.clear();
}

void Engine::set_capabilities(bool surrounding_text) { has_surrounding_ = surrounding_text; }

FieldKind classify_field(std::string_view tag, std::string_view id, std::string_view cls) {
    // Ô textarea "tạm" lúc trang vừa mở; trang thay bằng ô soạn thảo nâng cao ngay khi bắt đầu
    // gõ, nhanh hơn sự kiện trợ năng báo về (log 2026-12-07). Coi là Rich ngay từ phím đầu.
    static constexpr std::string_view kSwapIds[] = {"pending-home-input",     // ChatGPT
                                                    "prompt-textarea",        // ChatGPT (bản cũ)
                                                    "static-composer-input"};
    static constexpr std::string_view kSwapClasses[] = {"gds-body-l"};      // Gemini
    for (std::string_view x : kSwapIds) {
        if (id == x) {
            return FieldKind::Rich;
        }
    }
    for (std::string_view x : kSwapClasses) {
        if (cls.find(x) != std::string_view::npos) {
            return FieldKind::Rich;
        }
    }
    if (tag.empty() || tag == "input" || tag == "textarea") {
        return FieldKind::Plain;  // ô nhập thường, hoặc ô giao diện của ứng dụng (không có thẻ HTML)
    }
    return FieldKind::Rich;  // contenteditable trên div/p/span…
}

void Engine::set_field_kind(FieldKind kind) {
    if (kind == field_kind_) {
        return;
    }
    // Đổi loại ô giữa chừng (ChatGPT đổi textarea -> ProseMirror khi bắt đầu gõ): chốt nháp
    // đang có, bỏ từ đang gõ để từ kế tiếp dùng đúng cách.
    if (!preedit_raw_.empty()) {
        commit_preedit(true);
    }
    reset_word("field_kind");
    field_kind_ = kind;
    log(std::string("field_kind ") +
        (kind == FieldKind::Rich ? "rich -> preedit" : kind == FieldKind::Plain ? "plain -> s2" : "unknown"));
}

void Engine::set_content_type(Purpose purpose, std::uint32_t hints) {
    purpose_ = purpose;
    hints_ = hints;
}

bool Engine::is_english_word(const std::u32string& word) const {
    const bool ascii = std::all_of(word.begin(), word.end(), [](char32_t c) { return c < 0x80; });
    if (!ascii || config_.telex.english == nullptr) {
        return false;
    }
    std::string lower = u32_to_utf8(word);
    for (char& c : lower) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return config_.telex.english->contains(lower);
}

}  // namespace telexiva
