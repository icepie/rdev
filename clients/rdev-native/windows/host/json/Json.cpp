#include "Json.h"

#include <cerrno>
#include <charconv>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace tv {
namespace detail {

enum class JsonKind : uint8_t { Null, Bool, Int, Uint, Double, String, Array, Object };

struct JsonNode {
    JsonKind kind = JsonKind::Null;
    union {
        bool b = false;
        int64_t i;
        uint64_t u;
        double d;
    };
    std::string s;
    std::vector<std::unique_ptr<JsonNode>> arr;
    std::vector<std::pair<std::string, std::unique_ptr<JsonNode>>> obj;

    static std::unique_ptr<JsonNode> makeNull() {
        return std::make_unique<JsonNode>();
    }
    static std::unique_ptr<JsonNode> makeBool(bool v) {
        auto n = std::make_unique<JsonNode>();
        n->kind = JsonKind::Bool;
        n->b = v;
        return n;
    }
    static std::unique_ptr<JsonNode> makeInt(int64_t v) {
        auto n = std::make_unique<JsonNode>();
        n->kind = JsonKind::Int;
        n->i = v;
        return n;
    }
    static std::unique_ptr<JsonNode> makeUint(uint64_t v) {
        auto n = std::make_unique<JsonNode>();
        n->kind = JsonKind::Uint;
        n->u = v;
        return n;
    }
    static std::unique_ptr<JsonNode> makeDouble(double v) {
        auto n = std::make_unique<JsonNode>();
        n->kind = JsonKind::Double;
        n->d = v;
        return n;
    }
    static std::unique_ptr<JsonNode> makeString(std::string v) {
        auto n = std::make_unique<JsonNode>();
        n->kind = JsonKind::String;
        n->s = std::move(v);
        return n;
    }
    static std::unique_ptr<JsonNode> makeArray() {
        auto n = std::make_unique<JsonNode>();
        n->kind = JsonKind::Array;
        return n;
    }
    static std::unique_ptr<JsonNode> makeObject() {
        auto n = std::make_unique<JsonNode>();
        n->kind = JsonKind::Object;
        return n;
    }
};

namespace {

#ifdef _WIN32
_locale_t cLocale() {
    static _locale_t loc = _create_locale(LC_NUMERIC, "C");
    return loc;
}
double strtodC(const char* s, char** end) {
    _locale_t loc = cLocale();
    return loc ? _strtod_l(s, end, loc) : std::strtod(s, end);
}
int formatDoubleC(char* buf, size_t cap, double d) {
    _locale_t loc = cLocale();
    return loc ? _snprintf_l(buf, cap, "%.17g", loc, d) : std::snprintf(buf, cap, "%.17g", d);
}
#else
double strtodC(const char* s, char** end) {
    return std::strtod(s, end);
}
int formatDoubleC(char* buf, size_t cap, double d) {
    return std::snprintf(buf, cap, "%.17g", d);
}
#endif

class JsonParser {
public:
    static constexpr int kMaxDepth = 64;

    explicit JsonParser(std::string_view text)
        : cur_(text.data()), end_(text.data() + text.size()) {}

    std::unique_ptr<JsonNode> parse() {
        skipWs();
        auto root = parseValue();
        if (!root) return nullptr;
        skipWs();
        return cur_ == end_ ? std::move(root) : nullptr;
    }

private:
    const char* cur_;
    const char* end_;
    int depth_ = 0;

    void skipWs() {
        while (cur_ < end_) {
            char c = *cur_;
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++cur_;
            else break;
        }
    }

    bool consumeLiteral(const char* lit, size_t len) {
        if (static_cast<size_t>(end_ - cur_) < len || std::memcmp(cur_, lit, len) != 0) return false;
        cur_ += len;
        return true;
    }

    bool parseHex4(uint32_t& out) {
        if (end_ - cur_ < 4) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            unsigned char c = static_cast<unsigned char>(cur_[i]);
            uint32_t d = 0;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = 10u + (c - 'a');
            else if (c >= 'A' && c <= 'F') d = 10u + (c - 'A');
            else return false;
            v = (v << 4) | d;
        }
        cur_ += 4;
        out = v;
        return true;
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parseString(std::string& out) {
        if (cur_ >= end_ || *cur_ != '"') return false;
        ++cur_;
        const char* seg = cur_;
        while (cur_ < end_) {
            unsigned char c = static_cast<unsigned char>(*cur_);
            if (c == '"') {
                out.append(seg, static_cast<size_t>(cur_ - seg));
                ++cur_;
                return true;
            }
            if (c == '\\') {
                out.append(seg, static_cast<size_t>(cur_ - seg));
                ++cur_;
                if (cur_ >= end_) return false;
                char esc = *cur_++;
                switch (esc) {
                    case '"': case '\\': case '/': out.push_back(esc); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parseHex4(cp)) return false;
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (end_ - cur_ < 6 || cur_[0] != '\\' || cur_[1] != 'u') return false;
                            cur_ += 2;
                            uint32_t lo = 0;
                            if (!parseHex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) return false;
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                            return false;
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: return false;
                }
                seg = cur_;
            } else if (c < 0x20u) {
                return false;
            } else if (c < 0x80u) {
                ++cur_;
            } else {
                const size_t rem = static_cast<size_t>(end_ - cur_);
                if (c >= 0xC2u && c <= 0xDFu) {
                    if (rem < 2 || (static_cast<unsigned char>(cur_[1]) & 0xC0u) != 0x80u) return false;
                    cur_ += 2;
                } else if (c >= 0xE0u && c <= 0xEFu) {
                    if (rem < 3) return false;
                    const unsigned char b1 = static_cast<unsigned char>(cur_[1]);
                    const unsigned char b2 = static_cast<unsigned char>(cur_[2]);
                    if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
                    if (c == 0xE0u && b1 < 0xA0u) return false;
                    if (c == 0xEDu && b1 >= 0xA0u) return false;
                    cur_ += 3;
                } else if (c >= 0xF0u && c <= 0xF4u) {
                    if (rem < 4) return false;
                    const unsigned char b1 = static_cast<unsigned char>(cur_[1]);
                    const unsigned char b2 = static_cast<unsigned char>(cur_[2]);
                    const unsigned char b3 = static_cast<unsigned char>(cur_[3]);
                    if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
                    if (c == 0xF0u && b1 < 0x90u) return false;
                    if (c == 0xF4u && b1 >= 0x90u) return false;
                    cur_ += 4;
                } else {
                    return false;
                }
            }
        }
        return false;
    }

    std::unique_ptr<JsonNode> parseNumber() {
        const char* start = cur_;
        bool neg = false;
        if (cur_ < end_ && *cur_ == '-') {
            neg = true;
            ++cur_;
        }
        if (cur_ >= end_) return nullptr;
        if (*cur_ == '0') {
            ++cur_;
        } else if (*cur_ >= '1' && *cur_ <= '9') {
            while (cur_ < end_ && *cur_ >= '0' && *cur_ <= '9') ++cur_;
        } else {
            return nullptr;
        }
        bool isFloat = false;
        if (cur_ < end_ && *cur_ == '.') {
            isFloat = true;
            ++cur_;
            if (cur_ >= end_ || *cur_ < '0' || *cur_ > '9') return nullptr;
            while (cur_ < end_ && *cur_ >= '0' && *cur_ <= '9') ++cur_;
        }
        if (cur_ < end_ && (*cur_ == 'e' || *cur_ == 'E')) {
            isFloat = true;
            ++cur_;
            if (cur_ < end_ && (*cur_ == '+' || *cur_ == '-')) ++cur_;
            if (cur_ >= end_ || *cur_ < '0' || *cur_ > '9') return nullptr;
            while (cur_ < end_ && *cur_ >= '0' && *cur_ <= '9') ++cur_;
        }
        const char* numEnd = cur_;
        if (!isFloat) {
            uint64_t val = 0;
            bool overflow = false;
            for (const char* p = neg ? start + 1 : start; p < numEnd; ++p) {
                uint64_t d = static_cast<uint64_t>(*p - '0');
                if (val > (std::numeric_limits<uint64_t>::max() - d) / 10u) {
                    overflow = true;
                    break;
                }
                val = val * 10u + d;
            }
            if (!overflow) {
                if (neg) {
                    constexpr uint64_t kMinMag = static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1ULL;
                    if (val == 0) return JsonNode::makeInt(0);
                    if (val < kMinMag) return JsonNode::makeInt(-static_cast<int64_t>(val));
                    if (val == kMinMag) return JsonNode::makeInt(std::numeric_limits<int64_t>::min());
                } else {
                    if (val <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                        return JsonNode::makeInt(static_cast<int64_t>(val));
                    }
                    return JsonNode::makeUint(val);
                }
            }
        }
        const size_t nlen = static_cast<size_t>(numEnd - start);
        char stackBuf[128];
        std::string heapBuf;
        const char* cstr = stackBuf;
        if (nlen < sizeof(stackBuf)) {
            std::memcpy(stackBuf, start, nlen);
            stackBuf[nlen] = '\0';
        } else {
            heapBuf.assign(start, nlen);
            cstr = heapBuf.c_str();
        }
        char* endPtr = nullptr;
        errno = 0;
        const double d = strtodC(cstr, &endPtr);
        if (endPtr != cstr + nlen) return nullptr;
        if (errno == ERANGE) {
            if (std::isinf(d)) return nullptr;
            return JsonNode::makeDouble(d);
        }
        if (!std::isfinite(d)) return nullptr;
        return JsonNode::makeDouble(d);
    }

    std::unique_ptr<JsonNode> parseArray() {
        if (++depth_ > kMaxDepth) return nullptr;
        ++cur_;
        skipWs();
        auto node = JsonNode::makeArray();
        if (cur_ < end_ && *cur_ == ']') {
            ++cur_;
            --depth_;
            return node;
        }
        for (;;) {
            auto item = parseValue();
            if (!item) return nullptr;
            node->arr.push_back(std::move(item));
            skipWs();
            if (cur_ >= end_) return nullptr;
            if (*cur_ == ']') {
                ++cur_;
                --depth_;
                return node;
            }
            if (*cur_ != ',') return nullptr;
            ++cur_;
            skipWs();
        }
    }

    std::unique_ptr<JsonNode> parseObject() {
        if (++depth_ > kMaxDepth) return nullptr;
        ++cur_;
        skipWs();
        auto node = JsonNode::makeObject();
        if (cur_ < end_ && *cur_ == '}') {
            ++cur_;
            --depth_;
            return node;
        }
        for (;;) {
            std::string key;
            if (!parseString(key)) return nullptr;
            skipWs();
            if (cur_ >= end_ || *cur_ != ':') return nullptr;
            ++cur_;
            skipWs();
            auto val = parseValue();
            if (!val) return nullptr;
            bool replaced = false;
            for (auto& kv : node->obj) {
                if (kv.first == key) {
                    kv.second = std::move(val);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) node->obj.emplace_back(std::move(key), std::move(val));
            skipWs();
            if (cur_ >= end_) return nullptr;
            if (*cur_ == '}') {
                ++cur_;
                --depth_;
                return node;
            }
            if (*cur_ != ',') return nullptr;
            ++cur_;
            skipWs();
        }
    }

    std::unique_ptr<JsonNode> parseValue() {
        if (cur_ >= end_) return nullptr;
        switch (*cur_) {
            case '{': return parseObject();
            case '[': return parseArray();
            case '"': {
                std::string s;
                if (!parseString(s)) return nullptr;
                return JsonNode::makeString(std::move(s));
            }
            case 't': return consumeLiteral("true", 4) ? JsonNode::makeBool(true) : nullptr;
            case 'f': return consumeLiteral("false", 5) ? JsonNode::makeBool(false) : nullptr;
            case 'n': return consumeLiteral("null", 4) ? JsonNode::makeNull() : nullptr;
            case '-': case '0': case '1': case '2': case '3': case '4':
            case '5': case '6': case '7': case '8': case '9':
                return parseNumber();
            default:
                return nullptr;
        }
    }
};

void appendHex4(std::string& out, uint32_t v) {
    static constexpr char kHex[] = "0123456789abcdef";
    char buf[6] = {'\\', 'u', kHex[(v >> 12) & 0xFu], kHex[(v >> 8) & 0xFu], kHex[(v >> 4) & 0xFu], kHex[v & 0xFu]};
    out.append(buf, 6);
}

void writeString(std::string_view s, std::string& out) {
    out.push_back('"');
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        switch (c) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20u) {
                    appendHex4(out, c);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void writeValue(const JsonNode& n, std::string& out, bool pretty, int indent) {
    char buf[64];
    switch (n.kind) {
        case JsonKind::Null:
            out.append("null");
            break;
        case JsonKind::Bool:
            out.append(n.b ? "true" : "false");
            break;
        case JsonKind::Int: {
            auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), n.i);
            if (ec == std::errc{}) out.append(buf, p);
            else out.append("0");
            break;
        }
        case JsonKind::Uint: {
            auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), n.u);
            if (ec == std::errc{}) out.append(buf, p);
            else out.append("0");
            break;
        }
        case JsonKind::Double:
            if (!std::isfinite(n.d)) {
                out.append("null");
            } else {
                const int written = formatDoubleC(buf, sizeof(buf), n.d);
                if (written > 0 && static_cast<size_t>(written) < sizeof(buf)) out.append(buf, static_cast<size_t>(written));
                else out.append("null");
            }
            break;
        case JsonKind::String:
            writeString(n.s, out);
            break;
        case JsonKind::Array:
            if (n.arr.empty()) {
                out.append("[]");
                break;
            }
            out.push_back('[');
            for (size_t i = 0; i < n.arr.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (pretty) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>(indent + 2), ' ');
                }
                if (n.arr[i]) writeValue(*n.arr[i], out, pretty, indent + 2);
                else out.append("null");
            }
            if (pretty) {
                out.push_back('\n');
                out.append(static_cast<size_t>(indent), ' ');
            }
            out.push_back(']');
            break;
        case JsonKind::Object:
            if (n.obj.empty()) {
                out.append("{}");
                break;
            }
            out.push_back('{');
            for (size_t i = 0; i < n.obj.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (pretty) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>(indent + 2), ' ');
                }
                writeString(n.obj[i].first, out);
                out.append(pretty ? ": " : ":");
                if (n.obj[i].second) writeValue(*n.obj[i].second, out, pretty, indent + 2);
                else out.append("null");
            }
            if (pretty) {
                out.push_back('\n');
                out.append(static_cast<size_t>(indent), ' ');
            }
            out.push_back('}');
            break;
    }
}

std::string dumpJson(const JsonNode& n, bool pretty) {
    std::string out;
    out.reserve(128);
    writeValue(n, out, pretty, 0);
    return out;
}

} // namespace
} // namespace detail

bool JsonVal::isObject() const { return v_ && v_->kind == detail::JsonKind::Object; }
bool JsonVal::isArray() const { return v_ && v_->kind == detail::JsonKind::Array; }
bool JsonVal::isString() const { return v_ && v_->kind == detail::JsonKind::String; }
bool JsonVal::isBool() const { return v_ && v_->kind == detail::JsonKind::Bool; }
bool JsonVal::isNum() const {
    return v_ && (v_->kind == detail::JsonKind::Int || v_->kind == detail::JsonKind::Uint ||
                  v_->kind == detail::JsonKind::Double);
}
bool JsonVal::isInt() const {
    return v_ && (v_->kind == detail::JsonKind::Int || v_->kind == detail::JsonKind::Uint);
}
bool JsonVal::isNull() const { return !v_ || v_->kind == detail::JsonKind::Null; }

size_t JsonVal::size() const {
    if (!v_) return 0;
    if (v_->kind == detail::JsonKind::Array) return v_->arr.size();
    if (v_->kind == detail::JsonKind::Object) return v_->obj.size();
    return 0;
}

JsonVal JsonVal::get(const char* key) const {
    return key ? get(std::string_view(key)) : JsonVal();
}

JsonVal JsonVal::get(std::string_view key) const {
    if (!isObject()) return JsonVal();
    for (const auto& kv : v_->obj) {
        if (kv.first == key) return JsonVal(kv.second.get());
    }
    return JsonVal();
}

std::string JsonVal::str(std::string_view def) const {
    return isString() ? v_->s : std::string(def);
}
std::string JsonVal::str(const char* key, std::string_view def) const {
    return get(key).str(def);
}

bool JsonVal::boolean(bool def) const {
    return isBool() ? v_->b : def;
}
bool JsonVal::boolean(const char* key, bool def) const {
    return get(key).boolean(def);
}

int64_t JsonVal::i64(int64_t def) const {
    if (!v_) return def;
    if (v_->kind == detail::JsonKind::Int) return v_->i;
    if (v_->kind == detail::JsonKind::Uint) return static_cast<int64_t>(v_->u);
    if (v_->kind == detail::JsonKind::Double) return static_cast<int64_t>(v_->d);
    return def;
}
int64_t JsonVal::i64(const char* key, int64_t def) const {
    return get(key).i64(def);
}

int JsonVal::i32(int def) const { return static_cast<int>(i64(def)); }
int JsonVal::i32(const char* key, int def) const { return static_cast<int>(get(key).i64(def)); }

double JsonVal::num(double def) const {
    if (!v_) return def;
    if (v_->kind == detail::JsonKind::Int) return static_cast<double>(v_->i);
    if (v_->kind == detail::JsonKind::Uint) return static_cast<double>(v_->u);
    if (v_->kind == detail::JsonKind::Double) return v_->d;
    return def;
}
double JsonVal::num(const char* key, double def) const {
    return get(key).num(def);
}

JsonVal JsonVal::arrayAt(size_t index) const {
    if (!isArray() || index >= v_->arr.size()) return JsonVal();
    return JsonVal(v_->arr[index].get());
}

std::string_view JsonVal::objectKeyAt(size_t index) const {
    if (!isObject() || index >= v_->obj.size()) return {};
    return v_->obj[index].first;
}

JsonVal JsonVal::objectValAt(size_t index) const {
    if (!isObject() || index >= v_->obj.size()) return JsonVal();
    return JsonVal(v_->obj[index].second.get());
}

JsonDoc::JsonDoc() noexcept = default;
JsonDoc::JsonDoc(std::unique_ptr<detail::JsonNode> d) noexcept : doc_(std::move(d)) {}
JsonDoc::~JsonDoc() = default;
JsonDoc::JsonDoc(JsonDoc&&) noexcept = default;
JsonDoc& JsonDoc::operator=(JsonDoc&&) noexcept = default;

JsonDoc JsonDoc::parse(std::string_view text) {
    if (text.empty()) return {};
    return JsonDoc(detail::JsonParser(text).parse());
}

std::string JsonDoc::dump(bool pretty) const {
    if (!doc_) return "{}";
    return detail::dumpJson(*doc_, pretty);
}

MutJsonVal& MutJsonVal::set(const char* key, std::unique_ptr<detail::JsonNode> v) {
    if (val_ && val_->kind == detail::JsonKind::Object && key && v) {
        for (auto& kv : val_->obj) {
            if (kv.first == key) {
                kv.second = std::move(v);
                return *this;
            }
        }
        val_->obj.emplace_back(key, std::move(v));
    }
    return *this;
}
MutJsonVal& MutJsonVal::set(const char* key, bool v) { return set(key, detail::JsonNode::makeBool(v)); }
MutJsonVal& MutJsonVal::set(const char* key, int v) { return set(key, detail::JsonNode::makeInt(v)); }
MutJsonVal& MutJsonVal::set(const char* key, uint16_t v) { return set(key, detail::JsonNode::makeUint(v)); }
MutJsonVal& MutJsonVal::set(const char* key, int64_t v) { return set(key, detail::JsonNode::makeInt(v)); }
MutJsonVal& MutJsonVal::set(const char* key, uint64_t v) { return set(key, detail::JsonNode::makeUint(v)); }
MutJsonVal& MutJsonVal::set(const char* key, double v) { return set(key, detail::JsonNode::makeDouble(v)); }
MutJsonVal& MutJsonVal::set(const char* key, const char* v) {
    return set(key, detail::JsonNode::makeString(v ? v : ""));
}
MutJsonVal& MutJsonVal::set(const char* key, std::string_view v) {
    return set(key, detail::JsonNode::makeString(std::string(v)));
}
MutJsonVal& MutJsonVal::set(const char* key, const std::string& v) {
    return set(key, detail::JsonNode::makeString(v));
}

void MutJsonVal::erase(const char* key) {
    if (!val_ || val_->kind != detail::JsonKind::Object || !key) return;
    for (auto it = val_->obj.begin(); it != val_->obj.end(); ++it) {
        if (it->first == key) {
            val_->obj.erase(it);
            return;
        }
    }
}

MutJsonVal MutJsonVal::addObj(const char* key) {
    if (!val_ || val_->kind != detail::JsonKind::Object || !key) return {};
    auto o = detail::JsonNode::makeObject();
    auto* raw = o.get();
    set(key, std::move(o));
    return MutJsonVal(raw);
}

MutJsonVal MutJsonVal::ensureObj(const char* key) {
    if (!val_ || val_->kind != detail::JsonKind::Object || !key) return {};
    for (auto& kv : val_->obj) {
        if (kv.first == key) {
            if (kv.second && kv.second->kind == detail::JsonKind::Object) {
                return MutJsonVal(kv.second.get());
            }
            kv.second = detail::JsonNode::makeObject();
            return MutJsonVal(kv.second.get());
        }
    }
    return addObj(key);
}

MutJsonVal MutJsonVal::addArr(const char* key) {
    if (!val_ || val_->kind != detail::JsonKind::Object || !key) return {};
    auto a = detail::JsonNode::makeArray();
    auto* raw = a.get();
    set(key, std::move(a));
    return MutJsonVal(raw);
}

MutJsonVal& MutJsonVal::push(std::unique_ptr<detail::JsonNode> v) {
    if (val_ && val_->kind == detail::JsonKind::Array && v) {
        val_->arr.push_back(std::move(v));
    }
    return *this;
}
MutJsonVal& MutJsonVal::push(bool v) { return push(detail::JsonNode::makeBool(v)); }
MutJsonVal& MutJsonVal::push(int v) { return push(detail::JsonNode::makeInt(v)); }
MutJsonVal& MutJsonVal::push(int64_t v) { return push(detail::JsonNode::makeInt(v)); }
MutJsonVal& MutJsonVal::push(uint64_t v) { return push(detail::JsonNode::makeUint(v)); }
MutJsonVal& MutJsonVal::push(double v) { return push(detail::JsonNode::makeDouble(v)); }
MutJsonVal& MutJsonVal::push(const char* v) { return push(detail::JsonNode::makeString(v ? v : "")); }
MutJsonVal& MutJsonVal::push(std::string_view v) { return push(detail::JsonNode::makeString(std::string(v))); }
MutJsonVal& MutJsonVal::push(const std::string& v) { return push(detail::JsonNode::makeString(v)); }

MutJsonVal MutJsonVal::pushObj() {
    if (!val_ || val_->kind != detail::JsonKind::Array) return {};
    auto o = detail::JsonNode::makeObject();
    auto* raw = o.get();
    val_->arr.push_back(std::move(o));
    return MutJsonVal(raw);
}

MutJsonDoc::MutJsonDoc() noexcept = default;
MutJsonDoc::MutJsonDoc(std::unique_ptr<detail::JsonNode> d) noexcept : doc_(std::move(d)) {}
MutJsonDoc::~MutJsonDoc() = default;
MutJsonDoc::MutJsonDoc(MutJsonDoc&&) noexcept = default;
MutJsonDoc& MutJsonDoc::operator=(MutJsonDoc&&) noexcept = default;

MutJsonDoc MutJsonDoc::object() { return MutJsonDoc(detail::JsonNode::makeObject()); }
MutJsonDoc MutJsonDoc::array() { return MutJsonDoc(detail::JsonNode::makeArray()); }

MutJsonDoc MutJsonDoc::parseObjectOrEmpty(std::string_view text) {
    if (!text.empty()) {
        if (auto root = detail::JsonParser(text).parse(); root && root->kind == detail::JsonKind::Object) {
            return MutJsonDoc(std::move(root));
        }
    }
    return object();
}

std::string MutJsonDoc::dump(bool pretty) const {
    if (!doc_) return "{}";
    return detail::dumpJson(*doc_, pretty);
}

} // namespace tv
