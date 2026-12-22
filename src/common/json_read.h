#pragma once
// A small JSON reader for the files people edit by hand (settings, table patches, the reference catalogue): RFC 8259
// text into a tree. Numbers are doubles; the order of an object's members is kept. Two things pass that the RFC does
// not allow, so that a hand-edited settings file still loads: numbers such as 01 and 1., and text that is not UTF-8.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace p3fes {

struct JsonValue {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind = Kind::Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;

    bool is_null() const { return kind == Kind::Null; }
    bool is_string() const { return kind == Kind::String; }
    bool is_number() const { return kind == Kind::Number; }
    bool is_array() const { return kind == Kind::Array; }
    bool is_object() const { return kind == Kind::Object; }
    // The member of an object by name, or null.
    const JsonValue* find(std::string_view name) const;
    // The member as a string / number / bool when it has that kind, else the fallback.
    std::string string_or(std::string_view name, std::string fallback = {}) const;
    double number_or(std::string_view name, double fallback) const;
    bool bool_or(std::string_view name, bool fallback) const;
};

// Parses `text` (one value, optionally surrounded by white space). False with a message that names the line and
// column when it is not valid JSON.
bool json_parse(std::string_view text, JsonValue& out, std::string& error);

}  // namespace p3fes
