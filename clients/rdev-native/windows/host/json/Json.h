#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace tv {

namespace detail {
struct JsonNode;
} // namespace detail

class JsonVal {
public:
    JsonVal() = default;
    explicit JsonVal(const detail::JsonNode* v) : v_(v) {}

    explicit operator bool() const { return v_ != nullptr; }

    bool isObject() const;
    bool isArray() const;
    bool isString() const;
    bool isBool() const;
    bool isNum() const;
    bool isInt() const;
    bool isNull() const;

    size_t size() const;

    JsonVal get(const char* key) const;
    JsonVal get(std::string_view key) const;
    JsonVal operator[](const char* key) const { return get(key); }
    JsonVal operator[](std::string_view key) const { return get(key); }

    bool contains(const char* key) const { return static_cast<bool>(get(key)); }
    bool contains(std::string_view key) const { return static_cast<bool>(get(key)); }

    std::string str(std::string_view def = {}) const;
    std::string str(const char* key, std::string_view def = {}) const;

    bool boolean(bool def = false) const;
    bool boolean(const char* key, bool def = false) const;

    int64_t i64(int64_t def = 0) const;
    int64_t i64(const char* key, int64_t def = 0) const;

    int i32(int def = 0) const;
    int i32(const char* key, int def = 0) const;

    double num(double def = 0.0) const;
    double num(const char* key, double def = 0.0) const;

    template <class Fn>
    void forEachArray(Fn&& fn) const {
        if (!isArray()) return;
        const size_t n = size();
        for (size_t i = 0; i < n; ++i) {
            fn(arrayAt(i));
        }
    }

    template <class Fn>
    void forEachObject(Fn&& fn) const {
        if (!isObject()) return;
        const size_t n = size();
        for (size_t i = 0; i < n; ++i) {
            fn(objectKeyAt(i), objectValAt(i));
        }
    }

private:
    JsonVal arrayAt(size_t index) const;
    std::string_view objectKeyAt(size_t index) const;
    JsonVal objectValAt(size_t index) const;

    const detail::JsonNode* v_ = nullptr;
};

class JsonDoc {
public:
    JsonDoc() noexcept;
    explicit JsonDoc(std::unique_ptr<detail::JsonNode> d) noexcept;
    ~JsonDoc();

    JsonDoc(const JsonDoc&) = delete;
    JsonDoc& operator=(const JsonDoc&) = delete;
    JsonDoc(JsonDoc&&) noexcept;
    JsonDoc& operator=(JsonDoc&&) noexcept;

    static JsonDoc parse(std::string_view text);

    explicit operator bool() const { return doc_ != nullptr; }
    JsonVal root() const { return JsonVal(doc_.get()); }

    bool isObject() const { return root().isObject(); }
    bool isArray() const { return root().isArray(); }
    JsonVal operator[](const char* key) const { return root().get(key); }
    JsonVal operator[](std::string_view key) const { return root().get(key); }

    std::string dump(bool pretty = false) const;

private:
    std::unique_ptr<detail::JsonNode> doc_;
};

class MutJsonVal {
public:
    MutJsonVal() = default;
    explicit MutJsonVal(detail::JsonNode* val) : val_(val) {}

    explicit operator bool() const { return val_ != nullptr; }

    MutJsonVal& set(const char* key, std::unique_ptr<detail::JsonNode> v);
    MutJsonVal& set(const char* key, bool v);
    MutJsonVal& set(const char* key, int v);
    MutJsonVal& set(const char* key, uint16_t v);
    MutJsonVal& set(const char* key, int64_t v);
    MutJsonVal& set(const char* key, uint64_t v);
    MutJsonVal& set(const char* key, double v);
    MutJsonVal& set(const char* key, const char* v);
    MutJsonVal& set(const char* key, std::string_view v);
    MutJsonVal& set(const char* key, const std::string& v);

    void erase(const char* key);

    MutJsonVal addObj(const char* key);
    MutJsonVal ensureObj(const char* key);
    MutJsonVal addArr(const char* key);

    MutJsonVal& push(std::unique_ptr<detail::JsonNode> v);
    MutJsonVal& push(bool v);
    MutJsonVal& push(int v);
    MutJsonVal& push(int64_t v);
    MutJsonVal& push(uint64_t v);
    MutJsonVal& push(double v);
    MutJsonVal& push(const char* v);
    MutJsonVal& push(std::string_view v);
    MutJsonVal& push(const std::string& v);

    MutJsonVal pushObj();

private:
    detail::JsonNode* val_ = nullptr;
};

class MutJsonDoc {
public:
    MutJsonDoc() noexcept;
    explicit MutJsonDoc(std::unique_ptr<detail::JsonNode> d) noexcept;
    ~MutJsonDoc();

    MutJsonDoc(const MutJsonDoc&) = delete;
    MutJsonDoc& operator=(const MutJsonDoc&) = delete;
    MutJsonDoc(MutJsonDoc&&) noexcept;
    MutJsonDoc& operator=(MutJsonDoc&&) noexcept;

    static MutJsonDoc object();
    static MutJsonDoc array();
    static MutJsonDoc parseObjectOrEmpty(std::string_view text);

    MutJsonVal root() const { return MutJsonVal(doc_.get()); }

    std::string dump(bool pretty = false) const;

private:
    std::unique_ptr<detail::JsonNode> doc_;
};

} // namespace tv
