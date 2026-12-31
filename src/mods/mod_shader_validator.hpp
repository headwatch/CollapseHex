#pragma once

#include <string>

namespace ch::mods {

constexpr size_t kMaxModShaderBytes = 16384;
constexpr int kMaxModShaderTextureCalls = 16;

// Validates untrusted mod GLSL fragment effect body (must define `vec4 mod_post_effect(...)`).
// Guarantees strictly bounded O(1) per-pixel execution (no loops, directives, or excessive sampling).
bool validate_mod_fragment_shader(const std::string& raw_src, std::string* out_err = nullptr);

// Wraps a validated mod fragment body in a fixed GLSL 330 core post-processing shader.
std::string wrap_mod_post_shader(const std::string& validated_body);

} // namespace ch::mods
