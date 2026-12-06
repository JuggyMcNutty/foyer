#pragma once
// Minimal read-only JSON reader (header-only, no dependencies).
//
// Foyer only reads flat-ish API responses (Open-Meteo weather/geocoding,
// NWS alerts): objects, arrays, strings, numbers, bools, null with a few
// levels of nesting. This is deliberately not a general JSON library —
// no writer, no iterators; it parses or fails.
//
// Usage:
//   auto r = json::parse(text);
//   if (r.ok) {
//       if (const auto *cur = r.root->find("current"))
//           double t = cur->find("temperature_2m")->as_number();
//   }

#include <cmath>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Foyer {
namespace json {

enum class Type { Null, Bool, Number, String, Array, Object };

struct Value {
    Type type = Type::Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<std::shared_ptr<Value>> arr;
    std::map<std::string, std::shared_ptr<Value>> obj;

    bool is_null() const { return type == Type::Null; }
    bool is_bool() const { return type == Type::Bool; }
    bool is_number() const { return type == Type::Number; }
    bool is_string() const { return type == Type::String; }
    bool is_array() const { return type == Type::Array; }
    bool is_object() const { return type == Type::Object; }

    // Object member (nullptr when not an object or the key is missing).
    const Value* find(const std::string &key) const {
        if (type != Type::Object) return nullptr;
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : it->second.get();
    }
    // Array element (nullptr when not an array or out of range).
    const Value* at(size_t i) const {
        if (type != Type::Array || i >= arr.size()) return nullptr;
        return arr[i].get();
    }
    size_t size() const {
        if (type == Type::Array) return arr.size();
        if (type == Type::Object) return obj.size();
        return 0;
    }

    double as_number(double def = 0) const { return type == Type::Number ? num : def; }
    int as_int(int def = 0) const { return type == Type::Number ? (int) std::llround(num) : def; }
    bool as_bool(bool def = false) const { return type == Type::Bool ? b : def; }
    std::string as_string(const std::string &def = "") const { return type == Type::String ? str : def; }
    // Number, or a string that looks like one (some APIs quote numerics).
    double as_number_or_string(double def = 0) const {
        if (type == Type::Number) return num;
        if (type == Type::String && !str.empty()) {
            errno = 0;
            char *end = nullptr;
            double d = std::strtod(str.c_str(), &end);
            if (end != str.c_str() && end && *end == '\0') return d;
        }
        return def;
    }
};

struct ParseResult {
    bool ok = false;
    std::string err;                       // "" on success, else "reason @ offset"
    std::shared_ptr<Value> root;
};

namespace detail {

class Parser {
public:
    explicit Parser(const std::string &s): s_(s) {}

    ParseResult run() {
        ParseResult r;
        skip_ws();
        auto v = std::make_shared<Value>();
        if (!value(v, 0)) { r.err = err_ + " @ " + std::to_string(pos_); return r; }
        skip_ws();
        if (pos_ != s_.size()) { r.err = "trailing data @ " + std::to_string(pos_); return r; }
        r.ok = true;
        r.root = std::move(v);
        return r;
    }

private:
    static constexpr int kMaxDepth = 100;

    const std::string &s_;
    size_t pos_ = 0;
    std::string err_;

    char peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }
    bool eof() const { return pos_ >= s_.size(); }
    void skip_ws() {
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
            else break;
        }
    }
    bool literal(const char *word) {
        size_t n = std::strlen(word);
        if (s_.compare(pos_, n, word) != 0) { err_ = "invalid literal"; return false; }
        pos_ += n;
        return true;
    }

    bool value(std::shared_ptr<Value> &out, int depth) {
        if (depth > kMaxDepth) { err_ = "nesting too deep"; return false; }
        skip_ws();
        switch (peek()) {
            case '{': return object(out, depth);
            case '[': return array(out, depth);
            case '"': { out->type = Type::String; return string(out->str); }
            case 't': if (!literal("true")) return false; out->type = Type::Bool; out->b = true; return true;
            case 'f': out->type = Type::Bool; if (!literal("false")) return false; out->b = false; return true;
            case 'n': out->type = Type::Null; return literal("null");
            default:
                if (peek() == '-' || (peek() >= '0' && peek() <= '9')) return number(out);
                err_ = "unexpected character";
                return false;
        }
    }

    bool number(std::shared_ptr<Value> &out) {
        size_t start = pos_;
        if (peek() == '-' || peek() == '+') ++pos_;
        while ((peek() >= '0' && peek() <= '9') || peek() == '.' || peek() == 'e' || peek() == 'E' ||
               peek() == '-' || peek() == '+')
            ++pos_;
        // A leading '-'/'+' followed by no digits, or a trailing sign, is not
        // a number; strtod() rejects what the scan accepted loosely.
        std::string tok = s_.substr(start, pos_ - start);
        errno = 0;
        char *end = nullptr;
        double d = std::strtod(tok.c_str(), &end);
        if (!end || *end != '\0' || end == tok.c_str()) { err_ = "invalid number"; return false; }
        out->type = Type::Number;
        out->num = d;
        return true;
    }

    bool string(std::string &out) {
        if (peek() != '"') { err_ = "expected string"; return false; }
        ++pos_;
        out.clear();
        for (;;) {
            if (eof()) { err_ = "unterminated string"; return false; }
            char c = s_[pos_++];
            if (c == '"') return true;
            if ((unsigned char) c < 0x20) { err_ = "control character in string"; return false; }
            if (c != '\\') { out += c; continue; }
            if (eof()) { err_ = "unterminated escape"; return false; }
            char e = s_[pos_++];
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
                    unsigned cp;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {           // high surrogate
                        if (pos_ + 1 < s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            size_t save = pos_;
                            pos_ += 2;
                            unsigned lo;
                            if (!hex4(lo)) return false;
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {   // pair: real code point
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                goto encode;
                            }
                            pos_ = save;                          // not a pair: encode the high alone
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        cp = 0xFFFD;                              // lone low surrogate
                    }
encode:
                    utf8(out, cp);
                    break;
                }
                default: err_ = "invalid escape"; return false;
            }
        }
    }

    bool hex4(unsigned &out) {
        if (pos_ + 4 > s_.size()) { err_ = "truncated \\u escape"; return false; }
        out = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= (unsigned) (c - '0');
            else if (c >= 'a' && c <= 'f') out |= (unsigned) (c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= (unsigned) (c - 'A' + 10);
            else { err_ = "invalid \\u escape"; return false; }
        }
        return true;
    }

    static void utf8(std::string &out, unsigned cp) {
        if (cp < 0x80) out += (char) cp;
        else if (cp < 0x800) {
            out += (char) (0xC0 | (cp >> 6));
            out += (char) (0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char) (0xE0 | (cp >> 12));
            out += (char) (0x80 | ((cp >> 6) & 0x3F));
            out += (char) (0x80 | (cp & 0x3F));
        } else {
            out += (char) (0xF0 | (cp >> 18));
            out += (char) (0x80 | ((cp >> 12) & 0x3F));
            out += (char) (0x80 | ((cp >> 6) & 0x3F));
            out += (char) (0x80 | (cp & 0x3F));
        }
    }

    bool object(std::shared_ptr<Value> &out, int depth) {
        out->type = Type::Object;
        ++pos_;   // '{'
        skip_ws();
        if (peek() == '}') { ++pos_; return true; }
        for (;;) {
            skip_ws();
            if (peek() != '"') { err_ = "expected key"; return false; }
            std::shared_ptr<Value> k = std::make_shared<Value>();
            if (!string(k->str)) return false;
            skip_ws();
            if (peek() != ':') { err_ = "expected ':'"; return false; }
            ++pos_;
            auto v = std::make_shared<Value>();
            if (!value(v, depth + 1)) return false;
            out->obj[k->str] = std::move(v);
            skip_ws();
            if (peek() == ',') { ++pos_; continue; }
            if (peek() == '}') { ++pos_; return true; }
            err_ = "expected ',' or '}'";
            return false;
        }
    }

    bool array(std::shared_ptr<Value> &out, int depth) {
        out->type = Type::Array;
        ++pos_;   // '['
        skip_ws();
        if (peek() == ']') { ++pos_; return true; }
        for (;;) {
            auto v = std::make_shared<Value>();
            if (!value(v, depth + 1)) return false;
            out->arr.push_back(std::move(v));
            skip_ws();
            if (peek() == ',') { ++pos_; continue; }
            if (peek() == ']') { ++pos_; return true; }
            err_ = "expected ',' or ']'";
            return false;
        }
    }
};

}  // namespace detail

inline ParseResult parse(const std::string &text) {
    return detail::Parser(text).run();
}

}  // namespace json
}  // namespace Foyer