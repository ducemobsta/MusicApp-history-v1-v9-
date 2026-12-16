#include "pmg/json.h"
#include <fstream>
#include <cmath>
#include <cctype>
#include <iomanip>

namespace pmg {

const JsonValue JsonValue::null_val_;

bool JsonValue::as_bool(bool def) const {
    if (is_bool()) return std::get<bool>(val_);
    return def;
}
double JsonValue::as_number(double def) const {
    if (is_number()) return std::get<double>(val_);
    return def;
}
int JsonValue::as_int(int def) const {
    if (is_number()) {
        const double x = std::get<double>(val_);
        if (std::isnan(x)) return def;
        if (x >= 2147483647.0) return 2147483647;
        if (x <= -2147483648.0) return -2147483647 - 1;
        return static_cast<int>(x);
    }
    return def;
}
const std::string& JsonValue::as_string() const {
    static const std::string empty;
    if (is_string()) return std::get<std::string>(val_);
    return empty;
}
std::string JsonValue::as_string(const std::string& def) const {
    if (is_string()) return std::get<std::string>(val_);
    return def;
}
const JsonValue::Array& JsonValue::as_array() const {
    static const Array empty;
    if (is_array()) return std::get<Array>(val_);
    return empty;
}
const JsonValue::Object& JsonValue::as_object() const {
    static const Object empty;
    if (is_object()) return std::get<Object>(val_);
    return empty;
}
JsonValue::Array& JsonValue::as_array_mut() { return std::get<Array>(val_); }
JsonValue::Object& JsonValue::as_object_mut() { return std::get<Object>(val_); }

const JsonValue& JsonValue::operator[](const std::string& key) const {
    if (!is_object()) return null_val_;
    auto& obj = std::get<Object>(val_);
    auto it = obj.find(key);
    return (it != obj.end()) ? it->second : null_val_;
}

JsonValue& JsonValue::operator[](const std::string& key) {
    if (!is_object()) val_ = Object{};
    return std::get<Object>(val_)[key];
}

bool JsonValue::has(const std::string& key) const {
    if (!is_object()) return false;
    return std::get<Object>(val_).count(key) > 0;
}

size_t JsonValue::size() const {
    if (is_array()) return std::get<Array>(val_).size();
    if (is_object()) return std::get<Object>(val_).size();
    return 0;
}

const JsonValue& JsonValue::operator[](size_t index) const {
    if (!is_array()) return null_val_;
    auto& arr = std::get<Array>(val_);
    return (index < arr.size()) ? arr[index] : null_val_;
}

// --- Serialization ---

static void write_escaped(std::ostream& os, const std::string& s) {
    os << '"';
    for (char c : s) {
        switch (c) {
            case '"':  os << "\\\""; break;
            case '\\': os << "\\\\"; break;
            case '\b': os << "\\b"; break;
            case '\f': os << "\\f"; break;
            case '\n': os << "\\n"; break;
            case '\r': os << "\\r"; break;
            case '\t': os << "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    os << "\\u" << std::hex << std::setfill('0') << std::setw(4) << static_cast<int>(c) << std::dec;
                } else {
                    os << c;
                }
        }
    }
    os << '"';
}

void JsonValue::dump_impl(std::ostream& os, int indent, int depth) const {
    if (is_null()) { os << "null"; return; }
    if (is_bool()) { os << (std::get<bool>(val_) ? "true" : "false"); return; }
    if (is_number()) {
        double d = std::get<double>(val_);
        if (d == std::floor(d) && std::abs(d) < 1e15) {
            os << static_cast<long long>(d);
        } else {
            os << std::setprecision(15) << d;
        }
        return;
    }
    if (is_string()) { write_escaped(os, std::get<std::string>(val_)); return; }

    bool pretty = indent >= 0;
    std::string pad_inner, pad_outer, nl;
    if (pretty) {
        nl = "\n";
        for (int i = 0; i < (depth + 1) * indent; ++i) pad_inner += ' ';
        for (int i = 0; i < depth * indent; ++i) pad_outer += ' ';
    }

    if (is_array()) {
        auto& arr = std::get<Array>(val_);
        if (arr.empty()) { os << "[]"; return; }
        os << '[' << nl;
        for (size_t i = 0; i < arr.size(); ++i) {
            os << pad_inner;
            arr[i].dump_impl(os, indent, depth + 1);
            if (i + 1 < arr.size()) os << ',';
            os << nl;
        }
        os << pad_outer << ']';
        return;
    }
    if (is_object()) {
        auto& obj = std::get<Object>(val_);
        if (obj.empty()) { os << "{}"; return; }
        os << '{' << nl;
        size_t i = 0;
        for (auto& [k, v] : obj) {
            os << pad_inner;
            write_escaped(os, k);
            os << ':';
            if (pretty) os << ' ';
            v.dump_impl(os, indent, depth + 1);
            if (++i < obj.size()) os << ',';
            os << nl;
        }
        os << pad_outer << '}';
    }
}

std::string JsonValue::dump(int indent) const {
    std::ostringstream os;
    dump_impl(os, indent, 0);
    return os.str();
}

// --- Parser ---

namespace {

class Parser {
public:
    explicit Parser(const std::string& text) : text_(text), pos_(0) {}

    // Nesting limit: parse_value recurses per level, so untrusted input such as
    // "[[[[..." must not be able to run the stack out (it did before this guard).
    static constexpr int kMaxDepth = 512;

    JsonValue parse_value() {
        if (depth_ >= kMaxDepth) throw std::runtime_error("json: nested deeper than 512 levels");
        ++depth_;
        struct Leave {
            int& d;
            ~Leave() { --d; }
        } leave{depth_};
        skip_ws();
        if (pos_ >= text_.size()) throw std::runtime_error("json: unexpected end");
        char c = text_[pos_];
        if (c == '"') return parse_string_val();
        if (c == '{') return parse_object();
        if (c == '[') return parse_array();
        if (c == 't' || c == 'f') return parse_bool();
        if (c == 'n') return parse_null();
        return parse_number();
    }

private:
    const std::string& text_;
    size_t pos_;
    int depth_ = 0;

public:
    void expect_end() {
        skip_ws();
        if (pos_ != text_.size()) throw std::runtime_error("json: extra data after the value");
    }

private:

    void skip_ws() {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' ||
               text_[pos_] == '\n' || text_[pos_] == '\r'))
            ++pos_;
    }

    char peek() { skip_ws(); return pos_ < text_.size() ? text_[pos_] : 0; }
    char advance() { return pos_ < text_.size() ? text_[pos_++] : 0; }

    void expect(char c) {
        skip_ws();
        if (pos_ >= text_.size() || text_[pos_] != c)
            throw std::runtime_error(std::string("json: expected '") + c + "'");
        ++pos_;
    }

    std::string parse_string() {
        expect('"');
        std::string out;
        out.reserve(64);
        while (pos_ < text_.size()) {
            char c = text_[pos_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (pos_ >= text_.size()) break;
                char e = text_[pos_++];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        if (pos_ + 4 > text_.size()) break;
                        unsigned cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = text_[pos_++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (h - 'A' + 10);
                        }
                        if (cp < 0x80) {
                            out += static_cast<char>(cp);
                        } else if (cp < 0x800) {
                            out += static_cast<char>(0xC0 | (cp >> 6));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        } else {
                            out += static_cast<char>(0xE0 | (cp >> 12));
                            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        }
                        break;
                    }
                    default: out += e;
                }
            } else {
                out += c;
            }
        }
        throw std::runtime_error("json: unterminated string");
    }

    JsonValue parse_string_val() { return JsonValue(parse_string()); }

    JsonValue parse_number() {
        skip_ws();
        size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
        while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        }
        if (pos_ == start) throw std::runtime_error("json: expected number");
        return JsonValue(std::stod(text_.substr(start, pos_ - start)));
    }

    JsonValue parse_bool() {
        skip_ws();
        if (text_.compare(pos_, 4, "true") == 0) { pos_ += 4; return JsonValue(true); }
        if (text_.compare(pos_, 5, "false") == 0) { pos_ += 5; return JsonValue(false); }
        throw std::runtime_error("json: expected bool");
    }

    JsonValue parse_null() {
        skip_ws();
        if (text_.compare(pos_, 4, "null") == 0) { pos_ += 4; return JsonValue(nullptr); }
        throw std::runtime_error("json: expected null");
    }

    JsonValue parse_array() {
        expect('[');
        JsonValue::Array arr;
        if (peek() == ']') { ++pos_; return JsonValue(std::move(arr)); }
        while (true) {
            arr.push_back(parse_value());
            skip_ws();
            if (peek() == ']') { ++pos_; break; }
            expect(',');
        }
        return JsonValue(std::move(arr));
    }

    JsonValue parse_object() {
        expect('{');
        JsonValue::Object obj;
        if (peek() == '}') { ++pos_; return JsonValue(std::move(obj)); }
        while (true) {
            std::string key = parse_string();
            expect(':');
            obj[key] = parse_value();
            skip_ws();
            if (peek() == '}') { ++pos_; break; }
            expect(',');
        }
        return JsonValue(std::move(obj));
    }
};

} // anonymous namespace

JsonValue JsonValue::parse(const std::string& text) {
    Parser p(text);
    JsonValue v = p.parse_value();
    p.expect_end();
    return v;
}

JsonValue JsonValue::parse_file(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) return JsonValue(nullptr);
    std::string content((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());
    if (content.size() > 8 * 1024 * 1024) return JsonValue(nullptr); // 8 MiB limit
    return parse(content);
}

} // namespace pmg
