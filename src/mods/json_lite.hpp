#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ch::json {

struct JsonValue {
    enum class Type : uint8_t {
        Null = 0,
        Bool,
        Number,
        String,
        Array,
        Object,
    };

    Type type = Type::Null;
    bool bool_val = false;
    double num_val = 0.0;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    std::vector<std::pair<std::string, JsonValue>> obj_val;

    static JsonValue make_null() { return JsonValue{}; }
    static JsonValue make_bool(bool b) {
        JsonValue v;
        v.type = Type::Bool;
        v.bool_val = b;
        return v;
    }
    static JsonValue make_number(double d) {
        JsonValue v;
        v.type = Type::Number;
        v.num_val = d;
        return v;
    }
    static JsonValue make_string(std::string s) {
        JsonValue v;
        v.type = Type::String;
        v.str_val = std::move(s);
        return v;
    }
    static JsonValue make_array() {
        JsonValue v;
        v.type = Type::Array;
        return v;
    }
    static JsonValue make_object() {
        JsonValue v;
        v.type = Type::Object;
        return v;
    }

    bool is_null() const { return type == Type::Null; }
    bool is_bool() const { return type == Type::Bool; }
    bool is_number() const { return type == Type::Number; }
    bool is_string() const { return type == Type::String; }
    bool is_array() const { return type == Type::Array; }
    bool is_object() const { return type == Type::Object; }

    const JsonValue* find(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : obj_val) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }

    JsonValue* find_mut(const std::string& key) {
        if (type != Type::Object) return nullptr;
        for (auto& kv : obj_val) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }

    void set(const std::string& key, JsonValue val) {
        if (type != Type::Object) type = Type::Object;
        for (auto& kv : obj_val) {
            if (kv.first == key) {
                kv.second = std::move(val);
                return;
            }
        }
        obj_val.emplace_back(key, std::move(val));
    }

    std::string get_string(const std::string& key, const std::string& fallback = "") const {
        const JsonValue* v = find(key);
        return (v && v->is_string()) ? v->str_val : fallback;
    }

    double get_number(const std::string& key, double fallback = 0.0) const {
        const JsonValue* v = find(key);
        return (v && v->is_number()) ? v->num_val : fallback;
    }

    int get_int(const std::string& key, int fallback = 0) const {
        const JsonValue* v = find(key);
        return (v && v->is_number()) ? static_cast<int>(v->num_val) : fallback;
    }

    bool get_bool(const std::string& key, bool fallback = false) const {
        const JsonValue* v = find(key);
        return (v && v->is_bool()) ? v->bool_val : fallback;
    }
};

bool parse(const std::string& text, JsonValue& out, std::string* err = nullptr);
std::string stringify(const JsonValue& val, bool pretty = false, int indent = 0);

} // namespace ch::json
