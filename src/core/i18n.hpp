#pragma once

#include <cstdint>
#include <string>

namespace ch {

enum class Language : uint8_t {
    En = 0,
    Ru = 1,
};

Language get_language();
void set_language(Language lang);
const char* language_code(Language lang);
Language parse_language_code(const std::string& code);

inline const char* tr(const char* en, const char* ru) {
    return (get_language() == Language::Ru) ? ru : en;
}

inline std::string tr_str(const std::string& en, const std::string& ru) {
    return (get_language() == Language::Ru) ? ru : en;
}

} // namespace ch
