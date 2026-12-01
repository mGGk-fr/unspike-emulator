// textutil.h - the little string toolkit the ROM patchers share (patch_beatles,
// patch_metallica, patch_turtles): Python's str methods and re.sub with a
// function, on byte strings (the table script as stored; only ASCII is matched).
#pragma once
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <regex>
#include <string>
#include <vector>

#include "json.h"

namespace unspike::vpx::txt {

using std::string;
using Strs = std::vector<string>;
inline const auto RI = std::regex::icase | std::regex::ECMAScript;

inline string lower(string s) {
    for (auto& c : s) c = char(tolower(uint8_t(c)));
    return s;
}
// Python's str.isspace on ASCII (\x1c-\x1f too)
inline bool is_ws(char c) { return c == ' ' || (c >= '\t' && c <= '\r') || (c >= '\x1c' && c <= '\x1f'); }
inline string strip(const string& s) {
    size_t a = 0, b = s.size();
    while (a < b && is_ws(s[a])) a++;
    while (b > a && is_ws(s[b - 1])) b--;
    return s.substr(a, b - a);
}
inline string lstrip(const string& s) {
    size_t a = 0;
    while (a < s.size() && is_ws(s[a])) a++;
    return s.substr(a);
}
inline string rstrip(const string& s) {
    size_t b = s.size();
    while (b > 0 && is_ws(s[b - 1])) b--;
    return s.substr(0, b);
}
inline string lead(const string& s) { return s.substr(0, s.size() - lstrip(s).size()); }
inline string rstrip_cr(string s) {
    while (!s.empty() && s.back() == '\r') s.pop_back();
    return s;
}
inline bool starts(const string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }
inline bool ends(const string& s, const char* p) {
    const size_t n = strlen(p);
    return s.size() >= n && s.compare(s.size() - n, n, p) == 0;
}
inline bool has(const string& s, const char* p) { return s.find(p) != string::npos; }
inline string replace_all(string s, const string& a, const string& b) {
    for (size_t i = 0; (i = s.find(a, i)) != string::npos; i += b.size()) s.replace(i, a.size(), b);
    return s;
}
inline bool match(const string& s, const std::regex& re, std::smatch* m = nullptr) {  // re.match: anchored at the start
    std::smatch tmp;
    return std::regex_search(s, m ? *m : tmp, re, std::regex_constants::match_continuous);
}
inline bool search(const string& s, const std::regex& re, std::smatch* m = nullptr) {
    std::smatch tmp;
    return std::regex_search(s, m ? *m : tmp, re);
}
inline string fmt(const char* f, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}
inline Strs split(const string& s, char sep = '\n') {
    Strs out;
    size_t i = 0;
    for (;;) {
        const size_t j = s.find(sep, i);
        if (j == string::npos) { out.push_back(s.substr(i)); break; }
        out.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}
inline string join(const Strs& v, const string& sep) {
    string o;
    for (size_t k = 0; k < v.size(); k++) {
        if (k) o += sep;
        o += v[k];
    }
    return o;
}
inline void append(Strs& out, const Strs& more) { out.insert(out.end(), more.begin(), more.end()); }
// re.sub(re, f, s): every match through f
template <class F>
string sub_fn(const string& s, const std::regex& re, F f) {
    string o;
    size_t last = 0;
    for (auto it = std::sregex_iterator(s.begin(), s.end(), re); it != std::sregex_iterator(); ++it) {
        o += s.substr(last, size_t(it->position(0)) - last);
        o += f(*it);
        last = size_t(it->position(0) + it->length(0));
    }
    return o + s.substr(last);
}
// re.search with (?m) for a pattern that starts with ^ (left out of `re`): the first match that
// starts at a line start at or after `from`; its start and length, or false
inline bool search_ml(const string& s, const std::regex& re, size_t from, size_t& at, size_t& len, std::smatch* m = nullptr) {
    for (size_t i = from; i <= s.size(); i++) {
        if (i != 0 && s[i - 1] != '\n') continue;
        std::smatch tmp;
        std::smatch& mm = m ? *m : tmp;
        if (std::regex_search(s.begin() + long(i), s.end(), mm, re, std::regex_constants::match_continuous)) {
            at = i;
            len = size_t(mm.length(0));
            return true;
        }
    }
    return false;
}
// a map value as Python's "%s" prints it
inline string py(const json::Value& v) {
    switch (v.type) {
        case json::Value::String: return v.str;
        case json::Value::Bool: return v.b ? "True" : "False";
        case json::Value::Null: return "None";
        case json::Value::Number:
            if (!v.flt) return fmt("%lld", (long long)v.num);
            {
                string r = fmt("%.17g", v.num);
                for (int p = 1; p <= 17; p++) {  // the shortest text that reads back the same, as repr does
                    const string t = fmt("%.*g", p, v.num);
                    if (strtod(t.c_str(), nullptr) == v.num) { r = t; break; }
                }
                if (r.find_first_of(".eE") == string::npos) r += ".0";
                return r;
            }
        default: return "";
    }
}
// Python truthiness of a map value
inline bool truthy(const json::Value* v) {
    if (!v) return false;
    switch (v->type) {
        case json::Value::Bool: return v->b;
        case json::Value::Number: return v->num != 0;
        case json::Value::String: return !v->str.empty();
        case json::Value::Array: return !v->arr.empty();
        case json::Value::Object: return !v->obj.empty();
        default: return false;
    }
}
// struct.pack("<i") / ("<f")
inline string i32(int32_t v) { return string(reinterpret_cast<const char*>(&v), 4); }
inline string f32(float v) { return string(reinterpret_cast<const char*>(&v), 4); }
// the keys of a map section that are not notes ("_..." keys)
template <class F>
void entries(const json::Value& sec, F f) {
    for (auto& [k, v] : sec.obj)
        if (k.empty() || k[0] != '_') f(k, v);
}

}  // namespace unspike::vpx::txt
