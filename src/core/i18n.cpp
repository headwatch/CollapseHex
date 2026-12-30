#include "core/i18n.hpp"

#include <atomic>
#include <cctype>
#include <mutex>

namespace ch {

namespace {
std::atomic<uint8_t> g_language{static_cast<uint8_t>(Language::En)};
std::mutex g_loc_mutex;
std::unordered_map<std::string, std::string> g_mod_en;
std::unordered_map<std::string, std::string> g_mod_ru;
std::atomic<bool> g_has_mod_en{false};
std::atomic<bool> g_has_mod_ru{false};
} // namespace

Language get_language() {
    uint8_t v = g_language.load(std::memory_order_relaxed);
    return (v == static_cast<uint8_t>(Language::Ru)) ? Language::Ru : Language::En;
}

void set_language(Language lang) {
    g_language.store(static_cast<uint8_t>(lang), std::memory_order_relaxed);
}

const char* language_code(Language lang) {
    return (lang == Language::Ru) ? "ru" : "en";
}

Language parse_language_code(const std::string& code) {
    std::string lower;
    lower.reserve(code.size());
    for (unsigned char c : code) {
        lower.push_back(static_cast<char>(std::tolower(c)));
    }
    if (lower == "ru" || lower == "russian") return Language::Ru;
    return Language::En;
}

void set_mod_locale_overrides(Language lang, std::unordered_map<std::string, std::string> map) {
    std::lock_guard<std::mutex> lock(g_loc_mutex);
    if (lang == Language::Ru) {
        g_mod_ru = std::move(map);
        g_has_mod_ru.store(!g_mod_ru.empty(), std::memory_order_release);
    } else {
        g_mod_en = std::move(map);
        g_has_mod_en.store(!g_mod_en.empty(), std::memory_order_release);
    }
}

void clear_mod_locale_overrides() {
    std::lock_guard<std::mutex> lock(g_loc_mutex);
    g_mod_en.clear();
    g_mod_ru.clear();
    g_has_mod_en.store(false, std::memory_order_release);
    g_has_mod_ru.store(false, std::memory_order_release);
}

const char* tr_lookup(const char* en, const char* ru) {
    bool is_ru = (get_language() == Language::Ru);
    if (is_ru ? g_has_mod_ru.load(std::memory_order_acquire) : g_has_mod_en.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(g_loc_mutex);
        const auto& tbl = is_ru ? g_mod_ru : g_mod_en;
        if (en) {
            auto it = tbl.find(en);
            if (it != tbl.end()) return it->second.c_str();
        }
    }
    return is_ru ? ru : en;
}

} // namespace ch
