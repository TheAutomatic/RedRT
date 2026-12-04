#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace rdna4 {

enum class TomlValueType {
    kString,
    kBool,
    kInt,
    kArray,
};

struct TomlValue {
    TomlValueType type = TomlValueType::kString;
    std::string str_val;
    bool bool_val = false;
    int64_t int_val = 0;
    std::vector<TomlValue> array_val;
    size_t line = 0;
};

using TomlTable = std::map<std::string, TomlValue>;

struct TomlDocument {
    // Standard tables indexed by dotted header path (e.g. "meta", "vulkan.wave32").
    // Root-level keys (if any) are stored under key "".
    std::map<std::string, TomlTable> tables;
    // Array-of-tables indexed by dotted header path (e.g. "vulkan.wave32.shader_overrides").
    std::map<std::string, std::vector<TomlTable>> array_tables;
};

struct TomlParseResult {
    bool ok = false;
    TomlDocument doc;
    size_t error_line = 0;
    std::string error_message;
};

// Zero-dependency strict TOML parser supporting comments, tables, dotted tables,
// array-of-tables ([[...]]), strings (basic + literal), booleans, integers, and
// single/multi-line arrays. Rejects syntax errors, duplicate keys/tables, invalid
// escapes, and trailing garbage.
TomlParseResult ParseTomlStrict(const std::string& input);

}  // namespace rdna4
