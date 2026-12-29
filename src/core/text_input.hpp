#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace ch {

struct TextInputSpec {
    size_t max_bytes = 64;
    bool digits_only = false;
    bool password = false;
    std::string placeholder;
    std::string prefix;
    std::string suffix;
};

enum class TextEditKey : uint8_t {
    Left = 0,
    Right,
    Home,
    End,
    Backspace,
    Delete,
    SelectAll,
    Copy,
    Cut,
    Paste
};

inline bool is_utf8_cont(unsigned char c) {
    return (c & 0xC0) == 0x80;
}

inline size_t utf8_clamp(const std::string& s, size_t pos) {
    if (pos >= s.size()) return s.size();
    while (pos > 0 && is_utf8_cont(static_cast<unsigned char>(s[pos]))) --pos;
    return pos;
}

inline size_t utf8_prev(const std::string& s, size_t pos) {
    pos = utf8_clamp(s, pos);
    if (pos == 0) return 0;
    --pos;
    while (pos > 0 && is_utf8_cont(static_cast<unsigned char>(s[pos]))) --pos;
    return pos;
}

inline size_t utf8_next(const std::string& s, size_t pos) {
    pos = utf8_clamp(s, pos);
    if (pos >= s.size()) return s.size();
    ++pos;
    while (pos < s.size() && is_utf8_cont(static_cast<unsigned char>(s[pos]))) ++pos;
    return pos;
}

inline size_t utf8_codepoint_count(const std::string& s) {
    size_t count = 0;
    for (unsigned char c : s) {
        if (!is_utf8_cont(c)) ++count;
    }
    return count;
}

inline bool is_word_sep_byte(unsigned char c) {
    return c == ' ' || c == '\t' || c == '.' || c == ':' || c == '/' ||
           c == '\\' || c == '_' || c == '-' || c == ',' || c == ';' ||
           c == '(' || c == ')' || c == '[' || c == ']';
}

inline size_t utf8_prev_word(const std::string& s, size_t pos) {
    pos = utf8_clamp(s, pos);
    while (pos > 0 && is_word_sep_byte(static_cast<unsigned char>(s[utf8_prev(s, pos)]))) {
        pos = utf8_prev(s, pos);
    }
    while (pos > 0 && !is_word_sep_byte(static_cast<unsigned char>(s[utf8_prev(s, pos)]))) {
        pos = utf8_prev(s, pos);
    }
    return pos;
}

inline size_t utf8_next_word(const std::string& s, size_t pos) {
    pos = utf8_clamp(s, pos);
    while (pos < s.size() && is_word_sep_byte(static_cast<unsigned char>(s[pos]))) {
        pos = utf8_next(s, pos);
    }
    while (pos < s.size() && !is_word_sep_byte(static_cast<unsigned char>(s[pos]))) {
        pos = utf8_next(s, pos);
    }
    return pos;
}

// Convert a byte offset inside `s` to a byte offset inside the masked '*' string (1 '*' per UTF-8 codepoint).
inline size_t utf8_byte_to_cp_index(const std::string& s, size_t byte_pos) {
    byte_pos = utf8_clamp(s, byte_pos);
    size_t idx = 0;
    for (size_t i = 0; i < byte_pos; ++i) {
        if (!is_utf8_cont(static_cast<unsigned char>(s[i]))) ++idx;
    }
    return idx;
}

inline size_t utf8_cp_index_to_byte(const std::string& s, size_t cp_idx) {
    size_t cur = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (!is_utf8_cont(static_cast<unsigned char>(s[i]))) {
            if (cur == cp_idx) return i;
            ++cur;
        }
    }
    return s.size();
}

struct TextEditSession {
    const void* active_id = nullptr;
    size_t caret = 0;
    size_t sel_anchor = 0;
    float scroll_x = 0.0f;
    float blink_t = 0.0f;
    bool dragging = false;
    float last_click_t = -10.0f;
    int click_streak = 0;

    bool has_selection() const { return caret != sel_anchor; }
    size_t sel_start() const { return std::min(caret, sel_anchor); }
    size_t sel_end() const { return std::max(caret, sel_anchor); }

    void focus(const void* id, const std::string& text, bool select_all = false) {
        if (active_id != id) {
            scroll_x = 0.0f;
            click_streak = 0;
        }
        active_id = id;
        caret = text.size();
        sel_anchor = select_all ? 0 : text.size();
        blink_t = 0.0f;
        dragging = false;
    }

    void blur() {
        active_id = nullptr;
        caret = 0;
        sel_anchor = 0;
        scroll_x = 0.0f;
        dragging = false;
    }

    void sync_bounds(const std::string& text) {
        caret = utf8_clamp(text, caret);
        sel_anchor = utf8_clamp(text, sel_anchor);
    }

    bool erase_selection(std::string& text) {
        sync_bounds(text);
        if (!has_selection()) return false;
        size_t a = sel_start();
        size_t b = sel_end();
        text.erase(a, b - a);
        caret = a;
        sel_anchor = a;
        blink_t = 0.0f;
        return true;
    }

    bool insert_utf8(std::string& text, const std::string& raw, const TextInputSpec& spec) {
        sync_bounds(text);
        // Sanitize incoming text (strip control characters like CR/LF/TAB).
        std::string clean;
        clean.reserve(raw.size());
        for (size_t i = 0; i < raw.size();) {
            size_t next = utf8_next(raw, i);
            unsigned char lead = static_cast<unsigned char>(raw[i]);
            if (spec.digits_only) {
                if (next == i + 1 && lead >= '0' && lead <= '9') {
                    clean.push_back(static_cast<char>(lead));
                }
            } else {
                if (next > i + 1 || (lead >= 0x20 && lead != 0x7F)) {
                    clean.append(raw, i, next - i);
                }
            }
            i = next;
        }
        if (clean.empty()) return false;

        bool changed = erase_selection(text);
        size_t room = (spec.max_bytes > text.size()) ? (spec.max_bytes - text.size()) : 0;
        if (room == 0) return changed;

        // Truncate clean string strictly on a UTF-8 codepoint boundary.
        size_t take = 0;
        while (take < clean.size()) {
            size_t nxt = utf8_next(clean, take);
            if (nxt > room) break;
            take = nxt;
        }
        if (take == 0) return changed;

        text.insert(caret, clean, 0, take);
        caret += take;
        sel_anchor = caret;
        blink_t = 0.0f;
        return true;
    }

    bool handle_key(std::string& text, TextEditKey key, bool shift, bool ctrl,
                    const TextInputSpec& spec,
                    const std::function<std::string()>& get_clip,
                    const std::function<void(const std::string&)>& set_clip) {
        sync_bounds(text);
        blink_t = 0.0f;
        switch (key) {
            case TextEditKey::Left: {
                if (!shift && has_selection()) {
                    caret = sel_start();
                    sel_anchor = caret;
                } else {
                    caret = ctrl ? utf8_prev_word(text, caret) : utf8_prev(text, caret);
                    if (!shift) sel_anchor = caret;
                }
                return false;
            }
            case TextEditKey::Right: {
                if (!shift && has_selection()) {
                    caret = sel_end();
                    sel_anchor = caret;
                } else {
                    caret = ctrl ? utf8_next_word(text, caret) : utf8_next(text, caret);
                    if (!shift) sel_anchor = caret;
                }
                return false;
            }
            case TextEditKey::Home:
                caret = 0;
                if (!shift) sel_anchor = caret;
                return false;
            case TextEditKey::End:
                caret = text.size();
                if (!shift) sel_anchor = caret;
                return false;
            case TextEditKey::SelectAll:
                sel_anchor = 0;
                caret = text.size();
                return false;
            case TextEditKey::Copy:
                if (!spec.password && has_selection() && set_clip) {
                    set_clip(text.substr(sel_start(), sel_end() - sel_start()));
                }
                return false;
            case TextEditKey::Cut:
                if (!spec.password && has_selection()) {
                    if (set_clip) set_clip(text.substr(sel_start(), sel_end() - sel_start()));
                    return erase_selection(text);
                }
                return false;
            case TextEditKey::Paste:
                if (get_clip) {
                    return insert_utf8(text, get_clip(), spec);
                }
                return false;
            case TextEditKey::Backspace:
                if (has_selection()) return erase_selection(text);
                if (caret == 0) return false;
                {
                    size_t target = ctrl ? utf8_prev_word(text, caret) : utf8_prev(text, caret);
                    text.erase(target, caret - target);
                    caret = target;
                    sel_anchor = caret;
                    return true;
                }
            case TextEditKey::Delete:
                if (has_selection()) return erase_selection(text);
                if (caret >= text.size()) return false;
                {
                    size_t target = ctrl ? utf8_next_word(text, caret) : utf8_next(text, caret);
                    text.erase(caret, target - caret);
                    sel_anchor = caret;
                    return true;
                }
        }
        return false;
    }
};

} // namespace ch
