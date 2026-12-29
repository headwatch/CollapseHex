#include "core/i18n.hpp"

#include <atomic>
#include <cctype>

namespace ch {

namespace {
std::atomic<uint8_t> g_language{static_cast<uint8_t>(Language::En)};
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

} // namespace ch
