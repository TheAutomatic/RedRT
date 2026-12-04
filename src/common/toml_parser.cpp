#include "common/toml_parser.h"

#include <cctype>
#include <limits>
#include <set>

namespace rdna4 {

namespace {

class StrictTomlParser {
public:
    explicit StrictTomlParser(const std::string& src) : src_(src) {
        // Strip UTF-8 BOM if present.
        if (src_.size() >= 3 &&
            static_cast<unsigned char>(src_[0]) == 0xEF &&
            static_cast<unsigned char>(src_[1]) == 0xBB &&
            static_cast<unsigned char>(src_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    TomlParseResult Parse() {
        TomlParseResult res;
        TomlTable* current_table = &res.doc.tables[""];
        std::set<std::string> defined_tables;
        std::set<std::string> defined_array_tables;

        while (!Eof()) {
            SkipHorizontalWhitespace();
            if (Eof()) {
                break;
            }
            const char c = Peek();
            if (c == '#') {
                SkipCommentToEol();
                ConsumeNewlineIfPresent();
                continue;
            }
            if (c == '\r' || c == '\n') {
                ConsumeNewline();
                continue;
            }

            const size_t stmt_line = line_;
            if (c == '[') {
                const bool is_array_table = (pos_ + 1 < src_.size() && src_[pos_ + 1] == '[');
                pos_ += is_array_table ? 2 : 1;
                SkipHorizontalWhitespace();

                std::string table_path;
                if (!ParseDottedKey(table_path)) {
                    return Fail(stmt_line, "invalid table header name");
                }
                SkipHorizontalWhitespace();

                if (is_array_table) {
                    if (pos_ + 1 >= src_.size() || src_[pos_] != ']' || src_[pos_ + 1] != ']') {
                        return Fail(stmt_line, "expected ']]' to close array-of-tables header");
                    }
                    pos_ += 2;
                } else {
                    if (Eof() || Peek() != ']') {
                        return Fail(stmt_line, "expected ']' to close table header");
                    }
                    ++pos_;
                }

                if (!ConsumeTrailingCommentAndEol()) {
                    return Fail(stmt_line, "unexpected trailing tokens after table header");
                }

                if (is_array_table) {
                    if (defined_tables.count(table_path) > 0) {
                        return Fail(stmt_line,
                                    "cannot redefine standard table '" + table_path +
                                        "' as array-of-tables");
                    }
                    defined_array_tables.insert(table_path);
                    auto& vec = res.doc.array_tables[table_path];
                    vec.emplace_back();
                    current_table = &vec.back();
                } else {
                    if (defined_tables.count(table_path) > 0) {
                        return Fail(stmt_line, "duplicate table definition '[" + table_path + "]'");
                    }
                    if (defined_array_tables.count(table_path) > 0) {
                        return Fail(stmt_line,
                                    "cannot redefine array-of-tables '" + table_path +
                                        "' as standard table");
                    }
                    defined_tables.insert(table_path);
                    current_table = &res.doc.tables[table_path];
                }
                continue;
            }

            // Key = Value statement
            std::string key;
            if (!ParseBareKey(key)) {
                return Fail(stmt_line, "expected bare key");
            }
            SkipHorizontalWhitespace();
            if (Eof() || Peek() != '=') {
                return Fail(stmt_line, "expected '=' after key '" + key + "'");
            }
            ++pos_;
            SkipHorizontalWhitespace();

            TomlValue val;
            std::string val_err;
            if (!ParseValue(val, val_err)) {
                return Fail(line_, "invalid value for key '" + key + "': " + val_err);
            }
            val.line = stmt_line;

            if (!ConsumeTrailingCommentAndEol()) {
                return Fail(line_, "unexpected trailing tokens after value for key '" + key + "'");
            }

            if (current_table->find(key) != current_table->end()) {
                return Fail(stmt_line, "duplicate key '" + key + "'");
            }
            (*current_table)[key] = std::move(val);
        }

        // Remove unused empty root table if no root keys were declared.
        if (auto it = res.doc.tables.find("");
            it != res.doc.tables.end() && it->second.empty()) {
            res.doc.tables.erase(it);
        }

        res.ok = true;
        return res;
    }

private:
    bool Eof() const noexcept { return pos_ >= src_.size(); }
    char Peek() const noexcept { return src_[pos_]; }

    static bool IsBareKeyChar(char c) noexcept {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '_' || c == '-';
    }

    TomlParseResult Fail(size_t err_line, const std::string& msg) {
        TomlParseResult r;
        r.ok = false;
        r.error_line = err_line;
        r.error_message = msg;
        return r;
    }

    void SkipHorizontalWhitespace() noexcept {
        while (!Eof() && (src_[pos_] == ' ' || src_[pos_] == '\t')) {
            ++pos_;
        }
    }

    void SkipCommentToEol() noexcept {
        while (!Eof() && src_[pos_] != '\n' && src_[pos_] != '\r') {
            ++pos_;
        }
    }

    void ConsumeNewline() noexcept {
        if (!Eof() && src_[pos_] == '\r') {
            ++pos_;
            if (!Eof() && src_[pos_] == '\n') {
                ++pos_;
            }
            ++line_;
        } else if (!Eof() && src_[pos_] == '\n') {
            ++pos_;
            ++line_;
        }
    }

    void ConsumeNewlineIfPresent() noexcept {
        if (!Eof() && (src_[pos_] == '\r' || src_[pos_] == '\n')) {
            ConsumeNewline();
        }
    }

    bool ConsumeTrailingCommentAndEol() noexcept {
        SkipHorizontalWhitespace();
        if (Eof()) {
            return true;
        }
        if (Peek() == '#') {
            SkipCommentToEol();
        }
        if (Eof()) {
            return true;
        }
        if (Peek() == '\r' || Peek() == '\n') {
            ConsumeNewline();
            return true;
        }
        return false;
    }

    void SkipArrayWhitespaceAndComments() noexcept {
        while (!Eof()) {
            const char c = Peek();
            if (c == ' ' || c == '\t') {
                ++pos_;
            } else if (c == '\r' || c == '\n') {
                ConsumeNewline();
            } else if (c == '#') {
                SkipCommentToEol();
            } else {
                break;
            }
        }
    }

    bool ParseBareKey(std::string& out) {
        out.clear();
        while (!Eof() && IsBareKeyChar(Peek())) {
            out.push_back(src_[pos_++]);
        }
        return !out.empty();
    }

    bool ParseDottedKey(std::string& out) {
        out.clear();
        std::string segment;
        if (!ParseBareKey(segment)) {
            return false;
        }
        out = segment;
        while (true) {
            SkipHorizontalWhitespace();
            if (Eof() || Peek() != '.') {
                break;
            }
            ++pos_;
            SkipHorizontalWhitespace();
            if (!ParseBareKey(segment)) {
                return false;
            }
            out.push_back('.');
            out.append(segment);
        }
        return true;
    }

    bool ParseBasicString(std::string& out, std::string& err) {
        // Opening '"' already verified.
        ++pos_;
        out.clear();
        while (!Eof()) {
            const char c = src_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c == '\n' || c == '\r') {
                err = "unterminated basic string before end of line";
                return false;
            }
            if (static_cast<unsigned char>(c) < 0x20 && c != '\t') {
                err = "unescaped control character in basic string";
                return false;
            }
            if (c == '\\') {
                if (Eof()) {
                    err = "unterminated escape sequence";
                    return false;
                }
                const char esc = src_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    default:
                        err = std::string("unsupported escape '\\") + esc + "'";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "unterminated basic string at EOF";
        return false;
    }

    bool ParseLiteralString(std::string& out, std::string& err) {
        // Opening '\'' already verified.
        ++pos_;
        out.clear();
        while (!Eof()) {
            const char c = src_[pos_++];
            if (c == '\'') {
                return true;
            }
            if (c == '\n' || c == '\r') {
                err = "unterminated literal string before end of line";
                return false;
            }
            if (static_cast<unsigned char>(c) < 0x20 && c != '\t') {
                err = "control character in literal string";
                return false;
            }
            out.push_back(c);
        }
        err = "unterminated literal string at EOF";
        return false;
    }

    bool ParseArray(TomlValue& out, std::string& err, int depth) {
        if (depth > 8) {
            err = "array nesting depth exceeded";
            return false;
        }
        ++pos_;  // consume '['
        out.type = TomlValueType::kArray;
        out.array_val.clear();

        while (true) {
            SkipArrayWhitespaceAndComments();
            if (Eof()) {
                err = "unterminated array (expected ']')";
                return false;
            }
            if (Peek() == ']') {
                ++pos_;
                return true;
            }

            TomlValue elem;
            elem.line = line_;
            if (!ParseValue(elem, err, depth + 1)) {
                return false;
            }
            out.array_val.push_back(std::move(elem));

            SkipArrayWhitespaceAndComments();
            if (Eof()) {
                err = "unterminated array (expected ',' or ']')";
                return false;
            }
            if (Peek() == ',') {
                ++pos_;
                continue;
            }
            if (Peek() == ']') {
                ++pos_;
                return true;
            }
            err = "expected ',' or ']' in array";
            return false;
        }
    }

    bool ParseIntOrBool(TomlValue& out, std::string& err) {
        const size_t start = pos_;
        while (!Eof()) {
            const char c = Peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
                c == '#' || c == ',' || c == ']') {
                break;
            }
            ++pos_;
        }
        const std::string token = src_.substr(start, pos_ - start);
        if (token.empty()) {
            err = "empty value";
            return false;
        }
        if (token == "true") {
            out.type = TomlValueType::kBool;
            out.bool_val = true;
            return true;
        }
        if (token == "false") {
            out.type = TomlValueType::kBool;
            out.bool_val = false;
            return true;
        }

        // Strict decimal integer parsing (optional leading +/-, underscores only between digits).
        size_t i = 0;
        bool negative = false;
        if (token[i] == '+' || token[i] == '-') {
            negative = (token[i] == '-');
            ++i;
        }
        if (i >= token.size() || !std::isdigit(static_cast<unsigned char>(token[i]))) {
            err = "unexpected token '" + token + "'";
            return false;
        }

        // Reject leading zero followed by digits (per TOML 1.0 decimal integer rules).
        if (token[i] == '0' && i + 1 < token.size()) {
            err = "leading zero not permitted in integer '" + token + "'";
            return false;
        }

        uint64_t acc = 0;
        bool prev_underscore = false;
        const uint64_t max_mag = negative
                                     ? (static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()) + 1ULL)
                                     : static_cast<uint64_t>((std::numeric_limits<int64_t>::max)());

        for (; i < token.size(); ++i) {
            const char ch = token[i];
            if (ch == '_') {
                if (prev_underscore || i + 1 >= token.size() ||
                    !std::isdigit(static_cast<unsigned char>(token[i + 1]))) {
                    err = "invalid underscore in integer '" + token + "'";
                    return false;
                }
                prev_underscore = true;
                continue;
            }
            if (!std::isdigit(static_cast<unsigned char>(ch))) {
                err = "invalid character in integer '" + token + "'";
                return false;
            }
            prev_underscore = false;
            const uint64_t digit = static_cast<uint64_t>(ch - '0');
            if (acc > (max_mag - digit) / 10ULL) {
                err = "integer overflow in '" + token + "'";
                return false;
            }
            acc = acc * 10ULL + digit;
        }

        out.type = TomlValueType::kInt;
        if (negative) {
            if (acc == static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()) + 1ULL) {
                out.int_val = (std::numeric_limits<int64_t>::min)();
            } else {
                out.int_val = -static_cast<int64_t>(acc);
            }
        } else {
            out.int_val = static_cast<int64_t>(acc);
        }
        return true;
    }

    bool ParseValue(TomlValue& out, std::string& err, int depth = 0) {
        if (Eof()) {
            err = "unexpected EOF while expecting value";
            return false;
        }
        const char c = Peek();
        if (c == '"') {
            out.type = TomlValueType::kString;
            return ParseBasicString(out.str_val, err);
        }
        if (c == '\'') {
            out.type = TomlValueType::kString;
            return ParseLiteralString(out.str_val, err);
        }
        if (c == '[') {
            return ParseArray(out, err, depth);
        }
        return ParseIntOrBool(out, err);
    }

    const std::string& src_;
    size_t pos_ = 0;
    size_t line_ = 1;
};

}  // namespace

TomlParseResult ParseTomlStrict(const std::string& input) {
    StrictTomlParser parser(input);
    return parser.Parse();
}

}  // namespace rdna4
