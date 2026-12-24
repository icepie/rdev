#include "../host/json/Json.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

using namespace tv;

static int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

static void testTailscaleStatusRoundTrip() {
    const std::string raw = R"({
  "Version": "1.78.1",
  "TUN": true,
  "BackendState": "Running",
  "CertDomains": ["workstation.tail1234.ts.net"],
  "Self": {
    "ID": "n12345",
    "HostName": "DEV-WIN11",
    "DNSName": "workstation.tail1234.ts.net.",
    "OS": "windows",
    "TailscaleIPs": ["100.64.0.10", "fd7a:115c:a1e0::10"],
    "Online": true,
    "ExitNodeOption": false,
    "Relay": "hkg",
    "Capabilities": ["https://tailscale.com/cap/file-sharing"]
  },
  "Peer": {
    "nodekey:aaaa": {
      "HostName": "macbook-pro",
      "DNSName": "macbook-pro.tail1234.ts.net.",
      "OS": "macOS",
      "TailscaleIPs": ["100.64.0.11"],
      "Online": true,
      "RxBytes": 123456789012,
      "TxBytes": 9876543210,
      "Active": true,
      "Expired": null
    },
    "nodekey:bbbb": {
      "HostName": "iphone",
      "DNSName": "iphone.tail1234.ts.net.",
      "OS": "iOS",
      "TailscaleIPs": ["100.64.0.12"],
      "Online": false,
      "RxBytes": 0,
      "TxBytes": 0
    }
  }
})";

    auto doc = JsonDoc::parse(raw);
    CHECK(static_cast<bool>(doc));
    CHECK(doc.isObject());
    CHECK(!doc.isArray());

    auto root = doc.root();
    CHECK(root.str("Version") == "1.78.1");
    CHECK(root.boolean("TUN") == true);
    CHECK(root["Self"].str("HostName") == "DEV-WIN11");
    CHECK(root["Self"]["TailscaleIPs"].isArray());
    CHECK(root["Self"]["TailscaleIPs"].size() == 2);

    std::vector<std::string> ips;
    root["Self"]["TailscaleIPs"].forEachArray([&](JsonVal v) {
        CHECK(v.isString());
        ips.push_back(v.str());
    });
    CHECK(ips.size() == 2);
    CHECK(ips[0] == "100.64.0.10");
    CHECK(ips[1] == "fd7a:115c:a1e0::10");

    CHECK(root["Peer"].isObject());
    CHECK(root["Peer"].size() == 2);
    int peerCount = 0;
    root["Peer"].forEachObject([&](std::string_view k, JsonVal node) {
        ++peerCount;
        if (k == "nodekey:aaaa") {
            CHECK(node.str("HostName") == "macbook-pro");
            CHECK(node.i64("RxBytes") == 123456789012LL);
            CHECK(node.contains("Expired"));
            CHECK(node["Expired"].isNull());
            CHECK(!node.contains("NonExistent"));
            CHECK(node["NonExistent"].isNull());
        } else {
            CHECK(k == "nodekey:bbbb");
            CHECK(node.boolean("Online") == false);
        }
    });
    CHECK(peerCount == 2);

    // Round-trip compact and pretty
    auto compact = doc.dump(false);
    auto pretty = doc.dump(true);
    auto reparsed1 = JsonDoc::parse(compact);
    auto reparsed2 = JsonDoc::parse(pretty);
    CHECK(static_cast<bool>(reparsed1));
    CHECK(static_cast<bool>(reparsed2));
    CHECK(reparsed1.dump(false) == compact);
    CHECK(reparsed2.dump(true) == pretty);
}

static void testLatestJsonUnicodeAndEscapes() {
    // Realistic latest.json with CJK, emoji, quotes, backslashes, surrogate pairs
    const std::string utf8Json =
        "{\"version\":\"1.2.3\",\"notes\":\"\xE6\x9B\xB4\xE6\x96\xB0\xE6\x97\xA5\xE5\xBF\x97: "
        "\xF0\x9F\x9A\x80 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4\\n"
        "Line 2 \\\"quoted\\\" C:\\\\Program Files\\\\TailRemote\\/bin\\t\\b\\f\\r\","
        "\"surrogate\":\"\\uD83D\\uDE80\\u4E2D\\u6587\","
        "\"urls\":[\"https://example.com/a\",\"https://example.com/b\"]}";

    auto doc = JsonDoc::parse(utf8Json);
    CHECK(static_cast<bool>(doc));
    CHECK(doc["version"].str() == "1.2.3");
    CHECK(doc["surrogate"].str() == "\xF0\x9F\x9A\x80\xE4\xB8\xAD\xE6\x96\x87");
    CHECK(doc["notes"].str().find("\"quoted\"") != std::string::npos);
    CHECK(doc["notes"].str().find("C:\\Program Files\\TailRemote/bin\t\b\f\r") != std::string::npos);

    // Re-parse dumped UTF-8 JSON and verify exact UTF-8 equality
    auto reparsed = JsonDoc::parse(doc.dump(false));
    CHECK(static_cast<bool>(reparsed));
    CHECK(reparsed["notes"].str() == doc["notes"].str());
    CHECK(reparsed["surrogate"].str() == doc["surrogate"].str());

    // Embedded NUL and control characters
    auto nulDoc = JsonDoc::parse(R"({"s":"a\u0000b\u0001c\u001fd"})");
    CHECK(static_cast<bool>(nulDoc));
    std::string expected = std::string("a", 1) + std::string("\0", 1) + "b\x01" + "c\x1f" + "d";
    CHECK(nulDoc["s"].str() == expected);
    auto nulDumped = nulDoc.dump(false);
    CHECK(nulDumped == R"({"s":"a\u0000b\u0001c\u001fd"})");
    auto nulReparsed = JsonDoc::parse(nulDumped);
    CHECK(static_cast<bool>(nulReparsed));
    CHECK(nulReparsed["s"].str() == expected);
}

static void testPrettyPrinting() {
    auto doc = MutJsonDoc::object();
    auto r = doc.root();
    r.set("a", 1);
    r.addObj("emptyObj");
    r.addArr("emptyArr");
    auto arr = r.addArr("items");
    arr.push("x").push(true);
    auto sub = arr.pushObj();
    sub.set("k", "v");

    const std::string expectedPretty =
        "{\n"
        "  \"a\": 1,\n"
        "  \"emptyObj\": {},\n"
        "  \"emptyArr\": [],\n"
        "  \"items\": [\n"
        "    \"x\",\n"
        "    true,\n"
        "    {\n"
        "      \"k\": \"v\"\n"
        "    }\n"
        "  ]\n"
        "}";
    CHECK(doc.dump(true) == expectedPretty);

    const std::string expectedCompact =
        R"({"a":1,"emptyObj":{},"emptyArr":[],"items":["x",true,{"k":"v"}]})";
    CHECK(doc.dump(false) == expectedCompact);
}

static void testNumbers() {
    const std::string j = R"({
        "zero": 0,
        "negZero": -0,
        "i64Min": -9223372036854775808,
        "i64Max": 9223372036854775807,
        "u64Mid": 9223372036854775808,
        "u64Max": 18446744073709551615,
        "bigPos": 18446744073709551616,
        "bigNeg": -9223372036854775809,
        "pi": 3.141592653589793,
        "sciPos": 1.5e+10,
        "sciNeg": -2.5E-6,
        "underflow": 1e-400
    })";
    auto doc = JsonDoc::parse(j);
    CHECK(static_cast<bool>(doc));
    CHECK(doc["zero"].isInt());
    CHECK(doc["zero"].i64() == 0);
    CHECK(doc["negZero"].isInt());
    CHECK(doc["negZero"].i64() == 0);
    CHECK(doc["i64Min"].isInt());
    CHECK(doc["i64Min"].i64() == std::numeric_limits<int64_t>::min());
    CHECK(doc["i64Max"].isInt());
    CHECK(doc["i64Max"].i64() == std::numeric_limits<int64_t>::max());
    CHECK(doc["u64Mid"].isInt());
    CHECK(doc["u64Max"].isInt());
    CHECK(doc["bigPos"].isNum() && !doc["bigPos"].isInt());
    CHECK(doc["bigNeg"].isNum() && !doc["bigNeg"].isInt());
    CHECK(std::abs(doc["pi"].num() - 3.141592653589793) < 1e-15);
    CHECK(doc["pi"].i32() == 3);
    CHECK(std::abs(doc["sciPos"].num() - 1.5e10) < 1.0);
    CHECK(std::abs(doc["sciNeg"].num() - (-2.5e-6)) < 1e-15);
    CHECK(doc["underflow"].num() == 0.0);

    // Check uint64_t exact round-trip in dump
    auto dumped = doc.dump(false);
    CHECK(dumped.find("18446744073709551615") != std::string::npos);
    CHECK(dumped.find("-9223372036854775808") != std::string::npos);

    // Huge mantissa with negative exponent still overflows -> must reject; tiny decimal without exponent -> 0.0
    std::string hugeNegExp = "1" + std::string(400, '0') + "e-1";
    CHECK(!static_cast<bool>(JsonDoc::parse(hugeNegExp)));
    std::string tinyFrac = "0." + std::string(400, '0') + "1";
    auto tinyDoc = JsonDoc::parse(tinyFrac);
    CHECK(static_cast<bool>(tinyDoc) && tinyDoc.root().num() == 0.0);

    // NaN / +Inf / -Inf serialize as null
    auto m = MutJsonDoc::object();
    m.root()
        .set("nan", std::numeric_limits<double>::quiet_NaN())
        .set("inf", std::numeric_limits<double>::infinity())
        .set("ninf", -std::numeric_limits<double>::infinity())
        .set("u16", static_cast<uint16_t>(65535))
        .set("u64", std::numeric_limits<uint64_t>::max());
    CHECK(m.dump(false) ==
          R"({"nan":null,"inf":null,"ninf":null,"u16":65535,"u64":18446744073709551615})");
}

static void testMalformedJsonRejection() {
    const char* bad[] = {
        "",
        "   \t\r\n  ",
        "{",
        "}",
        "[",
        "]",
        "{}{}",
        "123 456",
        "true false",
        "[1,]",
        "{\"a\":1,}",
        "{\"a\"}",
        "{\"a\":}",
        "{a:1}",
        "'hello'",
        "01",
        "-01",
        "00",
        "+1",
        "1.",
        ".5",
        "-",
        "1e",
        "1e+",
        "1E-",
        "1e400",
        "-1e400",
        "NaN",
        "Infinity",
        "-Infinity",
        "undefined",
        "True",
        "FALSE",
        "NULL",
        "\"unterminated",
        "\"line\nbreak\"",
        "\"tab\there\"",
        "\"ctrl\x01\"",
        "\"\\a\"",
        "\"\\x20\"",
        "\"\\'\"",
        "\"\\u123\"",
        "\"\\u123g\"",
        "\"\\uD800\"",
        "\"\\uD83Dabc\"",
        "\"\\uDC00\"",
        "\"\\uD800\\u0041\"",
        "\x0b{}",
        "\x0c{}",
        "[,]",
        "{\"a\":1 \"b\":2}",
    };
    for (const char* s : bad) {
        auto d = JsonDoc::parse(s);
        if (static_cast<bool>(d)) {
            std::fprintf(stderr, "Should have rejected: %s\n", s);
            CHECK(false);
        }
    }
}

static void testNestingDepthGuard() {
    auto makeNestedArrays = [](int depth) {
        std::string s(static_cast<size_t>(depth), '[');
        s.append(static_cast<size_t>(depth), ']');
        return s;
    };
    auto makeNestedObjects = [](int depth) {
        std::string s;
        for (int i = 0; i < depth; ++i) s += "{\"a\":";
        s += "1";
        s.append(static_cast<size_t>(depth), '}');
        return s;
    };

    CHECK(static_cast<bool>(JsonDoc::parse(makeNestedArrays(64))));
    CHECK(!static_cast<bool>(JsonDoc::parse(makeNestedArrays(65))));
    CHECK(!static_cast<bool>(JsonDoc::parse(makeNestedArrays(500))));

    CHECK(static_cast<bool>(JsonDoc::parse(makeNestedObjects(64))));
    CHECK(!static_cast<bool>(JsonDoc::parse(makeNestedObjects(65))));
    CHECK(!static_cast<bool>(JsonDoc::parse(makeNestedObjects(500))));
}

static void testDuplicateKeys() {
    auto doc = JsonDoc::parse(R"({"a":1,"b":2,"a":3,"c":4,"b":5})");
    CHECK(static_cast<bool>(doc));
    CHECK(doc.root().size() == 3);
    CHECK(doc["a"].i32() == 3);
    CHECK(doc["b"].i32() == 5);
    CHECK(doc["c"].i32() == 4);
    CHECK(doc.dump(false) == R"({"a":3,"b":5,"c":4})");
}

static void testMutCopyRawAndMutations() {
    auto statusDoc = JsonDoc::parse(R"({"name":"PC","networkError":"old","displays":[{"id":1}]})");
    CHECK(static_cast<bool>(statusDoc));

    auto enriched = MutJsonDoc::parseObjectOrEmpty(R"({"name":"PC","networkError":"old","displays":[{"id":1}]})");
    auto root = enriched.root();
    root.erase("networkError");
    root.set("running", true).set("ready", true);
    root.set("name", "PC-Renamed"); // overwrite in place
    auto arr = root.addArr("actionRequired");
    arr.push("step1").push(std::string_view("step2"));

    // Pointer stability when adding many sibling objects (forces vector reallocation)
    auto first = root.addObj("first");
    for (int i = 0; i < 64; ++i) {
        std::string k = "pad_" + std::to_string(i);
        root.set(k.c_str(), i);
    }
    first.set("stillValid", true);

    auto out = enriched.dump(false);
    auto reparsed = JsonDoc::parse(out);
    CHECK(static_cast<bool>(reparsed));
    CHECK(reparsed["name"].str() == "PC-Renamed");
    CHECK(!reparsed.root().contains("networkError"));
    CHECK(reparsed["running"].boolean() == true);
    CHECK(reparsed["first"]["stillValid"].boolean() == true);
    CHECK(reparsed["actionRequired"].size() == 2);

    // Empty doc dump
    JsonDoc emptyDoc;
    CHECK(emptyDoc.dump() == "{}");

    // MutJsonDoc::parseObjectOrEmpty
    auto m1 = MutJsonDoc::parseObjectOrEmpty(R"({"k":1})");
    m1.root().set("k2", 2);
    CHECK(m1.dump() == R"({"k":1,"k2":2})");

    auto m2 = MutJsonDoc::parseObjectOrEmpty("[1,2,3]");
    CHECK(m2.dump() == "{}");
    auto m3 = MutJsonDoc::parseObjectOrEmpty("{invalid");
    CHECK(m3.dump() == "{}");
    auto m4 = MutJsonDoc::parseObjectOrEmpty("");
    CHECK(m4.dump() == "{}");

    // Move semantics
    auto movedDoc = std::move(statusDoc);
    CHECK(!static_cast<bool>(statusDoc));
    CHECK(static_cast<bool>(movedDoc));
    CHECK(movedDoc["name"].str() == "PC");
}

static void testInvalidUtf8Rejection() {
    const std::string bad[] = {
        std::string("\"\x80\""),                 // lone continuation byte
        std::string("\"\xC0\xAF\""),             // overlong 2-byte '/'
        std::string("\"\xC1\xBF\""),             // overlong 2-byte
        std::string("\"\xE0\x80\xAF\""),         // overlong 3-byte
        std::string("\"\xED\xA0\x80\""),         // UTF-8 encoded high surrogate U+D800
        std::string("\"\xED\xBF\xBF\""),         // UTF-8 encoded low surrogate U+DFFF
        std::string("\"\xF0\x80\x80\xAF\""),     // overlong 4-byte
        std::string("\"\xF4\x90\x80\x80\""),     // U+110000 (> U+10FFFF)
        std::string("\"\xF5\x80\x80\x80\""),     // invalid lead >= 0xF5
        std::string("\"\xC2\""),                 // truncated 2-byte
        std::string("\"\xE2\x82\""),             // truncated 3-byte
        std::string("\"\xF0\x9F\x98\""),         // truncated 4-byte
    };
    for (const auto& s : bad) {
        CHECK(!static_cast<bool>(JsonDoc::parse(s)));
    }
    // Valid boundary code points: U+0080, U+07FF, U+0800, U+D7FF, U+E000, U+10000, U+10FFFF
    const std::string good = "\"\xC2\x80\xDF\xBF\xE0\xA0\x80\xED\x9F\xBF\xEE\x80\x80\xF0\x90\x80\x80\xF4\x8F\xBF\xBF\"";
    CHECK(static_cast<bool>(JsonDoc::parse(good)));
}

int main() {
    testTailscaleStatusRoundTrip();
    testLatestJsonUnicodeAndEscapes();
    testPrettyPrinting();
    testNumbers();
    testMalformedJsonRejection();
    testInvalidUtf8Rejection();
    testNestingDepthGuard();
    testDuplicateKeys();
    testMutCopyRawAndMutations();
    std::printf("PASS: %d checks passed.\n", g_checks);
    return 0;
}
