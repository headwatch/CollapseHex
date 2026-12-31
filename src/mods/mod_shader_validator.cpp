#include "mods/mod_shader_validator.hpp"

#include <cctype>
#include <unordered_set>

namespace ch::mods {

namespace {

bool is_ident_start(char c) {
    unsigned char u = static_cast<unsigned char>(c);
    return std::isalpha(u) || c == '_';
}

bool is_ident_char(char c) {
    unsigned char u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_';
}

bool strip_comments_and_check_chars(const std::string& raw, std::string& out_clean, std::string* out_err) {
    out_clean.clear();
    out_clean.reserve(raw.size());
    bool at_line_start = true;
    for (size_t i = 0; i < raw.size();) {
        char c = raw[i];
        unsigned char u = static_cast<unsigned char>(c);
        if (u == 0 || (u < 0x20u && c != '\n' && c != '\r' && c != '\t') || u == 0x7Fu) {
            if (out_err) *out_err = "Shader contains forbidden control character";
            return false;
        }
        if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '/') {
            i += 2;
            while (i < raw.size() && raw[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '*') {
            i += 2;
            bool closed = false;
            while (i + 1 < raw.size()) {
                if (raw[i] == '*' && raw[i + 1] == '/') {
                    i += 2;
                    closed = true;
                    break;
                }
                if (raw[i] == '\n') {
                    out_clean.push_back('\n');
                    at_line_start = true;
                }
                ++i;
            }
            if (!closed) {
                if (out_err) *out_err = "Unclosed block comment in shader";
                return false;
            }
            out_clean.push_back(' ');
            continue;
        }
        if (c == '#') {
            if (at_line_start) {
                if (out_err) *out_err = "Preprocessor directives are forbidden in mod shaders";
                return false;
            }
            if (out_err) *out_err = "Preprocessor token '#' is forbidden in mod shaders";
            return false;
        }
        if (c == '\n') {
            at_line_start = true;
        } else if (c != ' ' && c != '\t' && c != '\r') {
            at_line_start = false;
        }
        out_clean.push_back(c);
        ++i;
    }
    return true;
}

} // namespace

bool validate_mod_fragment_shader(const std::string& raw_src, std::string* out_err) {
    if (raw_src.empty()) {
        if (out_err) *out_err = "Shader source is empty";
        return false;
    }
    if (raw_src.size() > kMaxModShaderBytes) {
        if (out_err) *out_err = "Shader source exceeds 16 KB limit";
        return false;
    }

    std::string clean;
    if (!strip_comments_and_check_chars(raw_src, clean, out_err)) {
        return false;
    }

    static const std::unordered_set<std::string> kForbidden = {
        "for", "while", "do", "goto", "discard",
        "imageStore", "imageLoad",
        "atomicAdd", "atomicMin", "atomicMax", "atomicAnd",
        "atomicOr", "atomicXor", "atomicExchange", "atomicCompSwap",
        "barrier", "memoryBarrier",
        "layout", "buffer", "shared", "subroutine",
        "gl_FragDepth", "dFdx", "dFdy", "fwidth", "main"
    };

    int tex_calls = 0;
    bool has_entry = false;
    for (size_t i = 0; i < clean.size();) {
        if (is_ident_start(clean[i])) {
            size_t start = i;
            ++i;
            while (i < clean.size() && is_ident_char(clean[i])) ++i;
            std::string tok = clean.substr(start, i - start);
            if (kForbidden.count(tok) > 0) {
                if (out_err) *out_err = "Forbidden shader token: " + tok;
                return false;
            }
            if (tok == "texture" || tok == "texelFetch" || tok == "textureLod") {
                ++tex_calls;
                if (tex_calls > kMaxModShaderTextureCalls) {
                    if (out_err) *out_err = "Shader exceeds maximum texture sampling limit (16)";
                    return false;
                }
            }
            if (tok == "mod_post_effect") {
                size_t j = i;
                while (j < clean.size() && std::isspace(static_cast<unsigned char>(clean[j]))) ++j;
                if (j < clean.size() && clean[j] == '(') {
                    has_entry = true;
                }
            }
        } else {
            ++i;
        }
    }

    if (!has_entry) {
        if (out_err) *out_err = "Shader must define vec4 mod_post_effect(vec2 uv, vec4 color, float time, vec2 res, vec4 params)";
        return false;
    }

    // Require a vec4 signature before mod_post_effect(
    size_t pos = clean.find("mod_post_effect");
    bool has_vec4_sig = false;
    while (pos != std::string::npos) {
        size_t back = pos;
        while (back > 0 && std::isspace(static_cast<unsigned char>(clean[back - 1]))) --back;
        if (back >= 4 && clean.compare(back - 4, 4, "vec4") == 0) {
            if (back == 4 || !is_ident_char(clean[back - 5])) {
                size_t fwd = pos + 15;
                while (fwd < clean.size() && std::isspace(static_cast<unsigned char>(clean[fwd]))) ++fwd;
                if (fwd < clean.size() && clean[fwd] == '(') {
                    has_vec4_sig = true;
                    break;
                }
            }
        }
        pos = clean.find("mod_post_effect", pos + 15);
    }
    if (!has_vec4_sig) {
        if (out_err) *out_err = "Shader entry point must be declared returning vec4 mod_post_effect(...)";
        return false;
    }

    return true;
}

std::string wrap_mod_post_shader(const std::string& validated_body) {
    std::string src;
    src.reserve(validated_body.size() + 512);
    src += "#version 330 core\n";
    src += "in vec2 v_uv;\n";
    src += "uniform sampler2D u_scene;\n";
    src += "uniform float u_time;\n";
    src += "uniform vec2 u_resolution;\n";
    src += "uniform vec4 u_params;\n";
    src += "out vec4 frag_color;\n\n";
    src += validated_body;
    src += "\n\nvoid main() {\n";
    src += "    vec2 uv = clamp(v_uv, vec2(0.0), vec2(1.0));\n";
    src += "    vec4 sc = texture(u_scene, uv);\n";
    src += "    frag_color = clamp(mod_post_effect(uv, sc, u_time, u_resolution, u_params), vec4(0.0), vec4(1.0));\n";
    src += "}\n";
    return src;
}

} // namespace ch::mods
