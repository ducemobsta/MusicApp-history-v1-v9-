#pragma once
#include <string>
#include <vector>
#include <map>
#include <variant>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace pmg {

class JsonValue {
public:
    using Object = std::map<std::string, JsonValue>;
    using Array = std::vector<JsonValue>;
    using Value = std::variant<std::nullptr_t, bool, double, std::string, Array, Object>;

    JsonValue() : val_(nullptr) {}
    JsonValue(std::nullptr_t) : val_(nullptr) {}
    JsonValue(bool b) : val_(b) {}
    JsonValue(int i) : val_(static_cast<double>(i)) {}
    JsonValue(double d) : val_(d) {}
    JsonValue(const char* s) : val_(std::string(s)) {}
    JsonValue(const std::string& s) : val_(s) {}
    JsonValue(std::string&& s) : val_(std::move(s)) {}
    JsonValue(const Array& a) : val_(a) {}
    JsonValue(Array&& a) : val_(std::move(a)) {}
    JsonValue(const Object& o) : val_(o) {}
    JsonValue(Object&& o) : val_(std::move(o)) {}

    bool is_null() const { return std::holds_alternative<std::nullptr_t>(val_); }
    bool is_bool() const { return std::holds_alternative<bool>(val_); }
    bool is_number() const { return std::holds_alternative<double>(val_); }
    bool is_string() const { return std::holds_alternative<std::string>(val_); }
    bool is_array() const { return std::holds_alternative<Array>(val_); }
    bool is_object() const { return std::holds_alternative<Object>(val_); }

    bool as_bool(bool def = false) const;
    double as_number(double def = 0.0) const;
    int as_int(int def = 0) const;
    const std::string& as_string() const;
    std::string as_string(const std::string& def) const;
    const Array& as_array() const;
    const Object& as_object() const;
    Array& as_array_mut();
    Object& as_object_mut();

    // Object access
    const JsonValue& operator[](const std::string& key) const;
    JsonValue& operator[](const std::string& key);
    bool has(const std::string& key) const;
    size_t size() const;

    // Array access
    const JsonValue& operator[](size_t index) const;

    // Serialization
    std::string dump(int indent = -1) const;

    // Parsing
    static JsonValue parse(const std::string& text);
    static JsonValue parse_file(const std::string& path);

private:
    Value val_;
    static const JsonValue null_val_;

    void dump_impl(std::ostream& os, int indent, int depth) const;
};

} // namespace pmg
