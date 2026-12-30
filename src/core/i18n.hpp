#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

namespace ch {

enum class Language : uint8_t {
    En = 0,
    Ru = 1,
};

Language get_language();
void set_language(Language lang);
const char* language_code(Language lang);
Language parse_language_code(const std::string& code);

void set_mod_locale_overrides(Language lang, std::unordered_map<std::string, std::string> map);
void clear_mod_locale_overrides();
const char* tr_lookup(const char* en, const char* ru);

inline const char* tr(const char* en, const char* ru) {
    return tr_lookup(en, ru);
}

inline std::string tr_str(const std::string& en, const std::string& ru) {
    return tr_lookup(en.c_str(), ru.c_str());
}

} // namespace ch
