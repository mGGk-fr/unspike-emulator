// json.h - a small JSON reader for the Visual Pinball connector's table maps
// (compat/vpx/*.vpxmap.json). Objects keep their keys in file order: the
// patcher writes the table's solenoid callbacks and lamps in the map's order.
#pragma once
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace unspike::json {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double num = 0;
    bool flt = false;                                  // a number written with . or an exponent (Python's float)
    std::string str;                                   // UTF-8
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;    // in file order

    const Value* get(const char* key) const {
        if (type != Object) return nullptr;
        for (auto& [k, v] : obj)
            if (k == key) return &v;
        return nullptr;
    }
    const Value& operator[](const char* key) const {
        static const Value none;
        const Value* v = get(key);
        return v ? *v : none;
    }
    const Value& operator[](int i) const {
        static const Value none;
        return type == Array && i >= 0 && size_t(i) < arr.size() ? arr[size_t(i)] : none;
    }
    size_t size() const { return type == Array ? arr.size() : type == Object ? obj.size() : 0; }
    int i(int def = 0) const { return type == Number ? int(num) : type == String ? atoi(str.c_str()) : def; }
    double d(double def = 0) const { return type == Number ? num : def; }
    bool is_null() const { return type == Null; }
};

class Parser {
public:
    Parser(const char* s, size_t n) : p_(s), e_(s + n) {}
    bool parse(Value& out) {
        if (e_ - p_ >= 3 && memcmp(p_, "\xEF\xBB\xBF", 3) == 0) p_ += 3;
        if (!value(out)) return false;
        ws();
        return p_ == e_;
    }

private:
    const char* p_;
    const char* e_;

    void ws() {
        while (p_ < e_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\r' || *p_ == '\n')) p_++;
    }
    bool lit(const char* s) {
        const size_t n = strlen(s);
        if (size_t(e_ - p_) < n || memcmp(p_, s, n) != 0) return false;
        p_ += n;
        return true;
    }
    static void utf8(std::string& o, unsigned c) {
        if (c < 0x80) o += char(c);
        else if (c < 0x800) { o += char(0xC0 | c >> 6); o += char(0x80 | (c & 63)); }
        else if (c < 0x10000) { o += char(0xE0 | c >> 12); o += char(0x80 | (c >> 6 & 63)); o += char(0x80 | (c & 63)); }
        else { o += char(0xF0 | c >> 18); o += char(0x80 | (c >> 12 & 63)); o += char(0x80 | (c >> 6 & 63)); o += char(0x80 | (c & 63)); }
    }
    bool hex4(unsigned& c) {
        if (e_ - p_ < 4) return false;
        c = 0;
        for (int k = 0; k < 4; k++) {
            const char h = *p_++;
            c <<= 4;
            if (h >= '0' && h <= '9') c |= unsigned(h - '0');
            else if (h >= 'a' && h <= 'f') c |= unsigned(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') c |= unsigned(h - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& o) {
        if (p_ >= e_ || *p_ != '"') return false;
        p_++;
        while (p_ < e_ && *p_ != '"') {
            char c = *p_++;
            if (c != '\\') { o += c; continue; }
            if (p_ >= e_) return false;
            c = *p_++;
            switch (c) {
            case 'n': o += '\n'; break;
            case 't': o += '\t'; break;
            case 'r': o += '\r'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'u': {
                unsigned u;
                if (!hex4(u)) return false;
                if (u >= 0xD800 && u < 0xDC00 && e_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
                    p_ += 2;
                    unsigned lo;
                    if (!hex4(lo)) return false;
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                }
                utf8(o, u);
                break;
            }
            default: o += c;  // \" \\ \/
            }
        }
        if (p_ >= e_) return false;
        p_++;
        return true;
    }
    bool value(Value& v) {
        ws();
        if (p_ >= e_) return false;
        const char c = *p_;
        if (c == '{') {
            v.type = Value::Object;
            p_++;
            ws();
            if (p_ < e_ && *p_ == '}') { p_++; return true; }
            for (;;) {
                ws();
                std::string k;
                if (!string(k)) return false;
                ws();
                if (p_ >= e_ || *p_++ != ':') return false;
                Value x;
                if (!value(x)) return false;
                v.obj.emplace_back(std::move(k), std::move(x));
                ws();
                if (p_ < e_ && *p_ == ',') { p_++; continue; }
                if (p_ < e_ && *p_ == '}') { p_++; return true; }
                return false;
            }
        }
        if (c == '[') {
            v.type = Value::Array;
            p_++;
            ws();
            if (p_ < e_ && *p_ == ']') { p_++; return true; }
            for (;;) {
                Value x;
                if (!value(x)) return false;
                v.arr.push_back(std::move(x));
                ws();
                if (p_ < e_ && *p_ == ',') { p_++; continue; }
                if (p_ < e_ && *p_ == ']') { p_++; return true; }
                return false;
            }
        }
        if (c == '"') { v.type = Value::String; return string(v.str); }
        if (lit("true")) { v.type = Value::Bool; v.b = true; return true; }
        if (lit("false")) { v.type = Value::Bool; return true; }
        if (lit("null")) return true;
        char* end = nullptr;
        const std::string tmp(p_, size_t(std::min<ptrdiff_t>(e_ - p_, 64)));
        v.num = strtod(tmp.c_str(), &end);
        if (end == tmp.c_str()) return false;
        v.type = Value::Number;
        v.flt = std::string(tmp.c_str(), size_t(end - tmp.c_str())).find_first_of(".eE") != std::string::npos;
        p_ += end - tmp.c_str();
        return true;
    }
};

inline bool parse(const char* s, size_t n, Value& out) { return Parser(s, n).parse(out); }

}  // namespace unspike::json
