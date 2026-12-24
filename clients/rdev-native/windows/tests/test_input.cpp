#include "../host/rtc/Input.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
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

namespace {

struct RecordedSink {
    std::vector<INPUT> events;
    static void callback(void* ctx, UINT count, const INPUT* ev) {
        auto* self = static_cast<RecordedSink*>(ctx);
        for (UINT i = 0; i < count; ++i) self->events.push_back(ev[i]);
    }
    void clear() { events.clear(); }
};

std::vector<uint8_t> makeBinaryKey(bool down, std::string_view code, uint8_t mods = 0, uint8_t repeat = 0) {
    std::vector<uint8_t> buf;
    buf.reserve(4 + code.size());
    buf.push_back(down ? 0x05u : 0x06u);
    buf.push_back(mods);
    buf.push_back(repeat);
    buf.push_back(static_cast<uint8_t>(code.size()));
    for (char c : code) buf.push_back(static_cast<uint8_t>(c));
    return buf;
}

std::vector<uint8_t> makeBinaryText(std::string_view text) {
    std::vector<uint8_t> buf;
    buf.reserve(3 + text.size());
    buf.push_back(0x07u);
    const uint16_t len = static_cast<uint16_t>(text.size());
    buf.push_back(static_cast<uint8_t>(len & 0xFFu));
    buf.push_back(static_cast<uint8_t>((len >> 8) & 0xFFu));
    for (char c : text) buf.push_back(static_cast<uint8_t>(c));
    return buf;
}

std::vector<uint8_t> makeBinaryMagnify(uint8_t phase, bool hasPos, uint16_t x, uint16_t y, float amount) {
    std::vector<uint8_t> buf(11, 0);
    buf[0] = 0x08u;
    buf[1] = phase;
    buf[2] = hasPos ? 1u : 0u;
    buf[3] = static_cast<uint8_t>(x & 0xFFu);
    buf[4] = static_cast<uint8_t>((x >> 8) & 0xFFu);
    buf[5] = static_cast<uint8_t>(y & 0xFFu);
    buf[6] = static_cast<uint8_t>((y >> 8) & 0xFFu);
    std::memcpy(buf.data() + 7, &amount, sizeof(float));
    return buf;
}

void sendBinKey(Input& input, bool down, std::string_view code) {
    auto buf = makeBinaryKey(down, code);
    input.receiveBinary(buf.data(), buf.size());
}

void assertScanKey(Input& input, RecordedSink& sink, std::string_view code, WORD expectedScan, bool extended) {
    sink.clear();
    sendBinKey(input, true, code);
    sendBinKey(input, false, code);
    CHECK(sink.events.size() == 2);
    const DWORD baseFlags = KEYEVENTF_SCANCODE | (extended ? KEYEVENTF_EXTENDEDKEY : 0u);
    CHECK(sink.events[0].type == INPUT_KEYBOARD);
    CHECK(sink.events[0].ki.wVk == 0);
    CHECK(sink.events[0].ki.wScan == expectedScan);
    CHECK(sink.events[0].ki.dwFlags == baseFlags);
    CHECK(sink.events[1].type == INPUT_KEYBOARD);
    CHECK(sink.events[1].ki.wVk == 0);
    CHECK(sink.events[1].ki.wScan == expectedScan);
    CHECK(sink.events[1].ki.dwFlags == (baseFlags | KEYEVENTF_KEYUP));
}

void testScanCodeMapping() {
    RecordedSink sink;
    Input input(RECT{0, 0, 1920, 1080}, &RecordedSink::callback, &sink);

    // Letters, digits, numpad digits, function keys
    assertScanKey(input, sink, "KeyA", 0x1E, false);
    assertScanKey(input, sink, "KeyQ", 0x10, false);
    assertScanKey(input, sink, "KeyZ", 0x2C, false);
    assertScanKey(input, sink, "KeyM", 0x32, false);
    assertScanKey(input, sink, "Digit1", 0x02, false);
    assertScanKey(input, sink, "Digit9", 0x0A, false);
    assertScanKey(input, sink, "Digit0", 0x0B, false);
    assertScanKey(input, sink, "Numpad0", 0x52, false);
    assertScanKey(input, sink, "Numpad7", 0x47, false);
    assertScanKey(input, sink, "F1", 0x3B, false);
    assertScanKey(input, sink, "F12", 0x58, false);
    assertScanKey(input, sink, "F13", 0x64, false);
    assertScanKey(input, sink, "F23", 0x6E, false);
    assertScanKey(input, sink, "F24", 0x76, false);

    // Punctuation & international keys
    assertScanKey(input, sink, "Semicolon", 0x27, false);
    assertScanKey(input, sink, "Quote", 0x28, false);
    assertScanKey(input, sink, "Backquote", 0x29, false);
    assertScanKey(input, sink, "Minus", 0x0C, false);
    assertScanKey(input, sink, "Equal", 0x0D, false);
    assertScanKey(input, sink, "BracketLeft", 0x1A, false);
    assertScanKey(input, sink, "BracketRight", 0x1B, false);
    assertScanKey(input, sink, "Backslash", 0x2B, false);
    assertScanKey(input, sink, "IntlHash", 0x2B, false);
    assertScanKey(input, sink, "Comma", 0x33, false);
    assertScanKey(input, sink, "Period", 0x34, false);
    assertScanKey(input, sink, "Slash", 0x35, false);
    assertScanKey(input, sink, "IntlBackslash", 0x56, false);
    assertScanKey(input, sink, "KanaMode", 0x70, false);
    assertScanKey(input, sink, "IntlRo", 0x73, false);
    assertScanKey(input, sink, "Convert", 0x79, false);
    assertScanKey(input, sink, "NonConvert", 0x7B, false);
    assertScanKey(input, sink, "IntlYen", 0x7D, false);
    assertScanKey(input, sink, "NumpadEqual", 0x59, false);
    assertScanKey(input, sink, "NumpadComma", 0x7E, false);

    // ShiftRight is non-extended!
    assertScanKey(input, sink, "ShiftLeft", 0x2A, false);
    assertScanKey(input, sink, "ShiftRight", 0x36, false);

    // Extended (E0) keys
    assertScanKey(input, sink, "Enter", 0x1C, false);
    assertScanKey(input, sink, "NumpadEnter", 0x1C, true);
    assertScanKey(input, sink, "ControlLeft", 0x1D, false);
    assertScanKey(input, sink, "ControlRight", 0x1D, true);
    assertScanKey(input, sink, "AltLeft", 0x38, false);
    assertScanKey(input, sink, "AltRight", 0x38, true);
    assertScanKey(input, sink, "NumLock", 0x45, true);
    assertScanKey(input, sink, "NumpadDivide", 0x35, true);
    assertScanKey(input, sink, "PrintScreen", 0x37, true);
    assertScanKey(input, sink, "ArrowLeft", 0x4B, true);
    assertScanKey(input, sink, "ArrowRight", 0x4D, true);
    assertScanKey(input, sink, "ArrowUp", 0x48, true);
    assertScanKey(input, sink, "ArrowDown", 0x50, true);
    assertScanKey(input, sink, "Home", 0x47, true);
    assertScanKey(input, sink, "End", 0x4F, true);
    assertScanKey(input, sink, "PageUp", 0x49, true);
    assertScanKey(input, sink, "PageDown", 0x51, true);
    assertScanKey(input, sink, "Insert", 0x52, true);
    assertScanKey(input, sink, "Delete", 0x53, true);
    assertScanKey(input, sink, "MetaLeft", 0x5B, true);
    assertScanKey(input, sink, "MetaRight", 0x5C, true);
    assertScanKey(input, sink, "ContextMenu", 0x5D, true);
    assertScanKey(input, sink, "AudioVolumeMute", 0x20, true);
    assertScanKey(input, sink, "AudioVolumeDown", 0x2E, true);
    assertScanKey(input, sink, "AudioVolumeUp", 0x30, true);
    assertScanKey(input, sink, "MediaTrackPrevious", 0x10, true);
    assertScanKey(input, sink, "MediaTrackNext", 0x19, true);
    assertScanKey(input, sink, "MediaPlayPause", 0x22, true);
    assertScanKey(input, sink, "MediaStop", 0x24, true);

    // Pause uses VK_PAUSE without KEYEVENTF_SCANCODE
    sink.clear();
    sendBinKey(input, true, "Pause");
    sendBinKey(input, false, "Pause");
    CHECK(sink.events.size() == 2);
    CHECK(sink.events[0].ki.wVk == VK_PAUSE && sink.events[0].ki.wScan == 0 && sink.events[0].ki.dwFlags == 0);
    CHECK(sink.events[1].ki.wVk == VK_PAUSE && sink.events[1].ki.wScan == 0 && sink.events[1].ki.dwFlags == KEYEVENTF_KEYUP);

    // Lang1 (VK_HANGUL) and Lang2 (VK_HANJA) dispatch by VK without KEYEVENTF_SCANCODE
    struct VkCase { std::string_view code; WORD vk; };
    for (const VkCase c : {VkCase{"Lang1", VK_HANGUL}, VkCase{"Lang2", VK_HANJA}}) {
        sink.clear();
        sendBinKey(input, true, c.code);
        sendBinKey(input, false, c.code);
        CHECK(sink.events.size() == 2);
        CHECK(sink.events[0].type == INPUT_KEYBOARD && sink.events[0].ki.wVk == c.vk && sink.events[0].ki.wScan == 0 && sink.events[0].ki.dwFlags == 0);
        CHECK(sink.events[1].type == INPUT_KEYBOARD && sink.events[1].ki.wVk == c.vk && sink.events[1].ki.wScan == 0 && sink.events[1].ki.dwFlags == KEYEVENTF_KEYUP);
    }
}

void testHeldKeysRepeatReleaseAndMalformed() {
    RecordedSink sink;
    Input input(RECT{0, 0, 1920, 1080}, &RecordedSink::callback, &sink);

    // Invalid / unmapped codes dropped cleanly
    for (std::string_view bad : {"", "Unidentified", "F0", "F01", "F25", "Key1", "DigitA", "NumpadA", "UnknownKey"}) {
        sendBinKey(input, true, bad);
    }
    // Truncated / malformed binary frames
    const uint8_t shortKey[] = {0x05, 0, 0};
    const uint8_t badLenKey[] = {0x05, 0, 0, 5, 'K', 'e', 'y'};
    const uint8_t zeroLenKey[] = {0x05, 0, 0, 0};
    const uint8_t shortText[] = {0x07, 1};
    const uint8_t truncText[] = {0x07, 4, 0, 'a', 'b'};
    const uint8_t badUtf8Text[] = {0x07, 2, 0, 0xFF, 0xFE};
    const uint8_t shortMagnify[] = {0x08, 0, 0, 0, 0};
    input.receiveBinary(shortKey, sizeof(shortKey));
    input.receiveBinary(badLenKey, sizeof(badLenKey));
    input.receiveBinary(zeroLenKey, sizeof(zeroLenKey));
    input.receiveBinary(shortText, sizeof(shortText));
    input.receiveBinary(truncText, sizeof(truncText));
    input.receiveBinary(badUtf8Text, sizeof(badUtf8Text));
    input.receiveBinary(shortMagnify, sizeof(shortMagnify));
    input.receiveBinary(nullptr, 0);
    CHECK(sink.events.empty());

    // Enter and NumpadEnter are tracked independently; repeat keydown passes through;
    // duplicate keyup is suppressed.
    sendBinKey(input, true, "Enter");
    sendBinKey(input, true, "Enter"); // repeat
    sendBinKey(input, true, "NumpadEnter");
    sendBinKey(input, false, "Enter");
    sendBinKey(input, false, "Enter"); // duplicate up -> suppressed
    CHECK(sink.events.size() == 4);

    // Hold AltRight (extended), IntlBackslash (non-extended), Pause (VK_PAUSE), Lang1 (VK_HANGUL), Lang2 (VK_HANJA) and call release()
    sink.clear();
    sendBinKey(input, true, "AltRight");
    sendBinKey(input, true, "IntlBackslash");
    sendBinKey(input, true, "Lang1");
    sendBinKey(input, true, "Lang2");
    sendBinKey(input, true, "Pause");
    CHECK(sink.events.size() == 5);

    sink.clear();
    input.release();
    // Should release NumpadEnter (0x9C), AltRight (0xB8), IntlBackslash (0x56), Pause (0x45), Lang1 (0x7F), Lang2 (0xFF)
    CHECK(sink.events.size() == 6);
    bool sawNumpadEnter = false, sawAltRight = false, sawIso = false, sawPause = false, sawHangul = false, sawHanja = false;
    for (const auto& ev : sink.events) {
        CHECK(ev.type == INPUT_KEYBOARD);
        CHECK((ev.ki.dwFlags & KEYEVENTF_KEYUP) != 0);
        if (ev.ki.wVk == VK_PAUSE) {
            CHECK(ev.ki.wScan == 0 && ev.ki.dwFlags == KEYEVENTF_KEYUP);
            sawPause = true;
        } else if (ev.ki.wVk == VK_HANGUL) {
            CHECK(ev.ki.wScan == 0 && ev.ki.dwFlags == KEYEVENTF_KEYUP);
            sawHangul = true;
        } else if (ev.ki.wVk == VK_HANJA) {
            CHECK(ev.ki.wScan == 0 && ev.ki.dwFlags == KEYEVENTF_KEYUP);
            sawHanja = true;
        } else if (ev.ki.wScan == 0x1C && (ev.ki.dwFlags & KEYEVENTF_EXTENDEDKEY)) {
            sawNumpadEnter = true;
        } else if (ev.ki.wScan == 0x38 && (ev.ki.dwFlags & KEYEVENTF_EXTENDEDKEY)) {
            sawAltRight = true;
        } else if (ev.ki.wScan == 0x56 && !(ev.ki.dwFlags & KEYEVENTF_EXTENDEDKEY)) {
            sawIso = true;
        }
    }
    CHECK(sawNumpadEnter && sawAltRight && sawIso && sawPause && sawHangul && sawHanja);

    // Second release is a no-op
    sink.clear();
    input.release();
    CHECK(sink.events.empty());
}

std::vector<uint8_t> makeBinaryMouseButton(bool down, uint8_t button, uint16_t x = 0x8000, uint16_t y = 0x8000, uint32_t seq = 0) {
    return {
        static_cast<uint8_t>(down ? 0x02u : 0x03u),
        0u,
        button,
        static_cast<uint8_t>(x & 0xFFu),
        static_cast<uint8_t>((x >> 8) & 0xFFu),
        static_cast<uint8_t>(y & 0xFFu),
        static_cast<uint8_t>((y >> 8) & 0xFFu),
        static_cast<uint8_t>(seq & 0xFFu),
        static_cast<uint8_t>((seq >> 8) & 0xFFu),
        static_cast<uint8_t>((seq >> 16) & 0xFFu),
        static_cast<uint8_t>((seq >> 24) & 0xFFu),
    };
}

void testMouseButtonsAndXButtons() {
    RecordedSink sink;
    Input input(RECT{0, 0, 1920, 1080}, &RecordedSink::callback, &sink);

    struct ExpectedButton {
        int button;
        DWORD downFlag;
        DWORD upFlag;
        DWORD data;
    };
    const ExpectedButton cases[] = {
        {0, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0},
        {1, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0},
        {2, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0},
        {3, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON1},
        {4, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON2},
    };

    for (const auto& c : cases) {
        // Binary down/up + duplicate down/orphan up suppression
        sink.clear();
        auto bDown = makeBinaryMouseButton(true, static_cast<uint8_t>(c.button));
        auto bUp = makeBinaryMouseButton(false, static_cast<uint8_t>(c.button));
        input.receiveBinary(bDown.data(), bDown.size());
        input.receiveBinary(bDown.data(), bDown.size()); // duplicate down suppressed (move still emitted)
        input.receiveBinary(bUp.data(), bUp.size());
        input.receiveBinary(bUp.data(), bUp.size()); // orphan up suppressed (move still emitted)
        CHECK(sink.events.size() == 6);
        CHECK(sink.events[1].type == INPUT_MOUSE);
        CHECK(sink.events[1].mi.dwFlags == c.downFlag);
        CHECK(sink.events[1].mi.mouseData == c.data);
        CHECK(sink.events[4].type == INPUT_MOUSE);
        CHECK(sink.events[4].mi.dwFlags == c.upFlag);
        CHECK(sink.events[4].mi.mouseData == c.data);
    }

    // Out-of-range buttons rejected
    sink.clear();
    for (uint8_t bad : {uint8_t(5), uint8_t(255)}) {
        auto frame = makeBinaryMouseButton(true, bad);
        input.receiveBinary(frame.data(), frame.size());
    }
    CHECK(sink.events.empty());

    // release() emits MOUSEEVENTF_XUP with XBUTTON1 and XBUTTON2
    sink.clear();
    auto x1Down = makeBinaryMouseButton(true, 3);
    auto x2Down = makeBinaryMouseButton(true, 4);
    input.receiveBinary(x1Down.data(), x1Down.size());
    input.receiveBinary(x2Down.data(), x2Down.size());
    sink.clear();
    input.release();
    CHECK(sink.events.size() == 2);
    CHECK(sink.events[0].mi.dwFlags == MOUSEEVENTF_XUP && sink.events[0].mi.mouseData == XBUTTON1);
    CHECK(sink.events[1].mi.dwFlags == MOUSEEVENTF_XUP && sink.events[1].mi.mouseData == XBUTTON2);
}

struct ScopedKeyboardLayout {
    HKL hkl = nullptr;
    bool loadedByUs = false;

    explicit ScopedKeyboardLayout(const wchar_t* klid) {
        int count = GetKeyboardLayoutList(0, nullptr);
        std::vector<HKL> existing(count > 0 ? static_cast<size_t>(count) : 0u);
        if (count > 0) GetKeyboardLayoutList(count, existing.data());

        hkl = LoadKeyboardLayoutW(klid, KLF_NOTELLSHELL);
        if (hkl) {
            bool already = false;
            for (HKL cur : existing) {
                if (cur == hkl) { already = true; break; }
            }
            loadedByUs = !already;
        }
    }
    ~ScopedKeyboardLayout() {
        if (loadedByUs && hkl) UnloadKeyboardLayout(hkl);
    }
};

std::wstring translateEmittedKey(HKL hkl, const INPUT& ev, bool shift, bool altGr) {
    CHECK(ev.type == INPUT_KEYBOARD);
    CHECK((ev.ki.dwFlags & KEYEVENTF_SCANCODE) != 0);
    const UINT scan = ev.ki.wScan | ((ev.ki.dwFlags & KEYEVENTF_EXTENDEDKEY) ? 0xE000u : 0u);
    const UINT vk = MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK_EX, hkl);
    CHECK(vk != 0);
    BYTE state[256]{};
    if (shift) {
        state[VK_SHIFT] = 0x80;
        state[VK_LSHIFT] = 0x80;
    }
    if (altGr) {
        state[VK_CONTROL] = 0x80;
        state[VK_LCONTROL] = 0x80;
        state[VK_MENU] = 0x80;
        state[VK_RMENU] = 0x80;
    }
    wchar_t out[8]{};
    const int rc = ToUnicodeEx(vk, ev.ki.wScan, state, out, 8, 0, hkl);
    if (rc > 0) return std::wstring(out, static_cast<size_t>(rc));
    return {};
}

std::wstring pressAndTranslate(Input& input, RecordedSink& sink, HKL hkl, std::string_view code, bool shift = false, bool altGr = false) {
    sink.clear();
    auto down = makeBinaryKey(true, code);
    auto up = makeBinaryKey(false, code);
    input.receiveBinary(down.data(), down.size());
    input.receiveBinary(up.data(), up.size());
    CHECK(sink.events.size() == 2);
    return translateEmittedKey(hkl, sink.events[0], shift, altGr);
}

bool isInteractiveWindowStation() {
    HWINSTA ws = GetProcessWindowStation();
    if (!ws) return false;
    USEROBJECTFLAGS flags{};
    DWORD needed = 0;
    return GetUserObjectInformationW(ws, UOI_FLAGS, &flags, sizeof(flags), &needed) != FALSE &&
           (flags.dwFlags & WSF_VISIBLE) != 0;
}

void testLayoutTranslationMatrix() {
    RecordedSink sink;
    Input input(RECT{0, 0, 1920, 1080}, &RecordedSink::callback, &sink);

    // Spanish (Spain) 0000040A
    {
        ScopedKeyboardLayout es(L"0000040A");
        if (!es.hkl && !isInteractiveWindowStation()) {
            std::printf("SKIP testLayoutTranslationMatrix (non-interactive window station)\n");
            return;
        }
        CHECK(es.hkl != nullptr);
        CHECK(pressAndTranslate(input, sink, es.hkl, "Semicolon", false) == L"\u00F1"); // ñ
        CHECK(pressAndTranslate(input, sink, es.hkl, "Semicolon", true) == L"\u00D1");  // Ñ
        CHECK(pressAndTranslate(input, sink, es.hkl, "IntlBackslash", false) == L"<");
        CHECK(pressAndTranslate(input, sink, es.hkl, "IntlBackslash", true) == L">");
        CHECK(pressAndTranslate(input, sink, es.hkl, "Minus", false) == L"'");
        CHECK(pressAndTranslate(input, sink, es.hkl, "Minus", true) == L"?");
        CHECK(pressAndTranslate(input, sink, es.hkl, "Equal", false) == L"\u00A1");     // ¡
        CHECK(pressAndTranslate(input, sink, es.hkl, "Equal", true) == L"\u00BF");      // ¿
        CHECK(pressAndTranslate(input, sink, es.hkl, "Slash", false) == L"-");
        CHECK(pressAndTranslate(input, sink, es.hkl, "Slash", true) == L"_");
        CHECK(pressAndTranslate(input, sink, es.hkl, "Backslash", false) == L"\u00E7"); // ç
        CHECK(pressAndTranslate(input, sink, es.hkl, "Backslash", true) == L"\u00C7");  // Ç
        CHECK(pressAndTranslate(input, sink, es.hkl, "Backquote", false) == L"\u00BA"); // º
        CHECK(pressAndTranslate(input, sink, es.hkl, "Backquote", true) == L"\u00AA");  // ª
        CHECK(pressAndTranslate(input, sink, es.hkl, "BracketRight", false) == L"+");
        CHECK(pressAndTranslate(input, sink, es.hkl, "BracketRight", true) == L"*");

        // Dead key composition: ´ + a -> á, ¨ + u -> ü, ` + e -> è
        CHECK(pressAndTranslate(input, sink, es.hkl, "Quote", false).empty());
        CHECK(pressAndTranslate(input, sink, es.hkl, "KeyA", false) == L"\u00E1");      // á
        CHECK(pressAndTranslate(input, sink, es.hkl, "Quote", true).empty());
        CHECK(pressAndTranslate(input, sink, es.hkl, "KeyU", false) == L"\u00FC");      // ü
        CHECK(pressAndTranslate(input, sink, es.hkl, "BracketLeft", false).empty());
        CHECK(pressAndTranslate(input, sink, es.hkl, "KeyE", false) == L"\u00E8");      // è

        // AltGr combinations
        CHECK(pressAndTranslate(input, sink, es.hkl, "Digit2", false, true) == L"@");
        CHECK(pressAndTranslate(input, sink, es.hkl, "KeyE", false, true) == L"\u20AC"); // €
    }

    // US English 00000409
    {
        ScopedKeyboardLayout us(L"00000409");
        CHECK(us.hkl != nullptr);
        CHECK(pressAndTranslate(input, sink, us.hkl, "Semicolon", false) == L";");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Semicolon", true) == L":");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Slash", false) == L"/");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Slash", true) == L"?");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Minus", false) == L"-");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Minus", true) == L"_");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Equal", false) == L"=");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Equal", true) == L"+");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Quote", false) == L"'");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Quote", true) == L"\"");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Backquote", false) == L"`");
        CHECK(pressAndTranslate(input, sink, us.hkl, "Backquote", true) == L"~");
    }
}

struct LiveCapture {
    std::wstring chars;
    std::vector<WPARAM> keydowns;
    bool ctrlDownOnKeyC = false;
};

LRESULT CALLBACK liveWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* cap = reinterpret_cast<LiveCapture*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (cap) {
        if (msg == WM_CHAR) {
            cap->chars.push_back(static_cast<wchar_t>(wp));
            return 0;
        }
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            cap->keydowns.push_back(wp);
            if (wp == 'C' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                cap->ctrlDownOnKeyC = true;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void pumpMessages(DWORD ms) {
    const ULONGLONG deadline = GetTickCount64() + ms;
    MSG msg{};
    while (GetTickCount64() < deadline) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(5);
    }
}

void liveTap(Input& input, std::string_view code) {
    sendBinKey(input, true, code);
    pumpMessages(20);
    sendBinKey(input, false, code);
    pumpMessages(30);
}

void testLiveSendInput() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = liveWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TailRemoteInputLiveTest";
    RegisterClassW(&wc);

    LiveCapture cap;
    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST, wc.lpszClassName, L"TailRemote Input Live Test",
        WS_POPUP | WS_VISIBLE, 40, 40, 240, 120,
        nullptr, nullptr, wc.hInstance, nullptr);
    CHECK(hwnd != nullptr);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&cap));
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    pumpMessages(100);
    if (GetForegroundWindow() != hwnd) {
        std::fprintf(stderr, "FAIL: live test window did not acquire foreground focus (interactive desktop required)\n");
        DestroyWindow(hwnd);
        std::exit(1);
    }

    const HKL origLayout = GetKeyboardLayout(0);
    Input input(RECT{0, 0, 1920, 1080});
    struct Guard {
        Input* in;
        HKL orig;
        HWND hwnd;
        ~Guard() {
            in->release();
            ActivateKeyboardLayout(orig, 0);
            DestroyWindow(hwnd);
        }
    } guard{&input, origLayout, hwnd};

    // Spanish layout live test
    {
        ScopedKeyboardLayout es(L"0000040A");
        CHECK(es.hkl != nullptr);
        CHECK(ActivateKeyboardLayout(es.hkl, 0) != nullptr);
        pumpMessages(50);

        cap.chars.clear();
        liveTap(input, "Semicolon");     // ñ
        sendBinKey(input, true, "ShiftLeft");
        pumpMessages(20);
        liveTap(input, "Semicolon");      // Ñ
        input.release();                        // verify release clears ShiftLeft
        pumpMessages(30);
        liveTap(input, "IntlBackslash");  // <
        sendBinKey(input, true, "ShiftLeft");
        pumpMessages(20);
        liveTap(input, "IntlBackslash"); // >
        sendBinKey(input, false, "ShiftLeft");
        pumpMessages(20);
        liveTap(input, "Slash");          // -
        liveTap(input, "Quote");          // dead ´
        liveTap(input, "KeyA");          // á
        liveTap(input, "BracketLeft");   // dead `
        liveTap(input, "KeyA");           // à

        CHECK(cap.chars == L"\u00F1\u00D1<>-\u00E1\u00E0");

        // Standalone AltRight (E0 38) + Digit2 -> @, AltRight + KeyE -> €
        cap.chars.clear();
        sendBinKey(input, true, "AltRight");
        pumpMessages(20);
        liveTap(input, "Digit2");
        liveTap(input, "KeyE");
        sendBinKey(input, false, "AltRight");
        pumpMessages(30);
        CHECK(cap.chars == L"@\u20AC");

        // Navigation keys + Ctrl+C shortcut
        cap.keydowns.clear();
        cap.ctrlDownOnKeyC = false;
        liveTap(input, "ArrowLeft");
        liveTap(input, "Home");
        liveTap(input, "Delete");
        liveTap(input, "NumpadEnter");
        sendBinKey(input, true, "ControlLeft");
        pumpMessages(20);
        liveTap(input, "KeyC");
        sendBinKey(input, false, "ControlLeft");
        pumpMessages(20);
        auto hasVk = [&](WPARAM vk) {
            for (WPARAM w : cap.keydowns) if (w == vk) return true;
            return false;
        };
        CHECK(hasVk(VK_LEFT));
        CHECK(hasVk(VK_HOME));
        CHECK(hasVk(VK_DELETE));
        CHECK(hasVk(VK_RETURN));
        CHECK(cap.ctrlDownOnKeyC);
    }

    // US layout live test
    {
        ScopedKeyboardLayout us(L"00000409");
        CHECK(us.hkl != nullptr);
        CHECK(ActivateKeyboardLayout(us.hkl, 0) != nullptr);
        pumpMessages(50);

        cap.chars.clear();
        liveTap(input, "Semicolon"); // ;
        liveTap(input, "Slash");      // /
        liveTap(input, "Quote");     // '
        CHECK(cap.chars == L";/'");
    }
}

void testFractionalWheelAndClose() {
    auto makeBinaryWheel = [](float dx, float dy) {
        std::vector<uint8_t> buf(15, 0);
        buf[0] = 0x04u;
        std::memcpy(buf.data() + 7, &dx, sizeof(float));
        std::memcpy(buf.data() + 11, &dy, sizeof(float));
        return buf;
    };

    RecordedSink sink;
    Input input(RECT{0, 0, 1920, 1080}, &RecordedSink::callback, &sink);

    // Four 0.25 binary wheel ticks accumulate to a single -1 vertical / +1 horizontal step.
    auto tick = makeBinaryWheel(0.25f, 0.25f);
    for (int i = 0; i < 3; ++i) {
        input.receiveBinary(tick.data(), tick.size());
    }
    CHECK(sink.events.empty());
    input.receiveBinary(tick.data(), tick.size());
    CHECK(sink.events.size() == 2);
    CHECK(sink.events[0].mi.dwFlags == MOUSEEVENTF_WHEEL && static_cast<LONG>(sink.events[0].mi.mouseData) == -1);
    CHECK(sink.events[1].mi.dwFlags == MOUSEEVENTF_HWHEEL && static_cast<LONG>(sink.events[1].mi.mouseData) == 1);

    // Ten binary float32 1.4 vertical ticks total -14.
    sink.clear();
    LONG binSumY = 0;
    auto bin14 = makeBinaryWheel(0.0f, 1.4f);
    for (int i = 0; i < 10; ++i) {
        input.receiveBinary(bin14.data(), bin14.size());
    }
    for (const auto& ev : sink.events) {
        if (ev.type == INPUT_MOUSE && (ev.mi.dwFlags & MOUSEEVENTF_WHEEL)) {
            binSumY += static_cast<LONG>(ev.mi.mouseData);
        }
    }
    CHECK(binSumY == -14);

    // Direction reversal clears opposite-sign residual without clearing orthogonal axis.
    sink.clear();
    auto sub = makeBinaryWheel(0.6f, 0.6f);
    input.receiveBinary(sub.data(), sub.size());
    CHECK(sink.events.empty());
    auto revY = makeBinaryWheel(0.0f, -1.0f);
    input.receiveBinary(revY.data(), revY.size());
    CHECK(sink.events.size() == 1);
    CHECK(sink.events[0].mi.dwFlags == MOUSEEVENTF_WHEEL && static_cast<LONG>(sink.events[0].mi.mouseData) == 1);
    auto finishX = makeBinaryWheel(0.4f, 0.0f);
    sink.clear();
    input.receiveBinary(finishX.data(), finishX.size());
    CHECK(sink.events.size() == 1);
    CHECK(sink.events[0].mi.dwFlags == MOUSEEVENTF_HWHEEL && static_cast<LONG>(sink.events[0].mi.mouseData) == 1);

    // Non-finite values are rejected and release() clears residual accumulators.
    sink.clear();
    auto nanTick = makeBinaryWheel(std::numeric_limits<float>::quiet_NaN(), 1.0f);
    input.receiveBinary(nanTick.data(), nanTick.size());
    CHECK(sink.events.empty());
    input.receiveBinary(sub.data(), sub.size());
    input.release();
    input.receiveBinary(sub.data(), sub.size());
    CHECK(sink.events.empty());

    // close() releases held keys/buttons and drops subsequent inputs.
    sink.clear();
    sendBinKey(input, true, "KeyA");
    auto leftDown = makeBinaryMouseButton(true, 0);
    input.receiveBinary(leftDown.data(), leftDown.size());
    sink.clear();
    input.close();
    bool sawKeyUp = false, sawLeftUp = false;
    for (const auto& ev : sink.events) {
        if (ev.type == INPUT_KEYBOARD && (ev.ki.dwFlags & KEYEVENTF_KEYUP)) sawKeyUp = true;
        if (ev.type == INPUT_MOUSE && (ev.mi.dwFlags & MOUSEEVENTF_LEFTUP)) sawLeftUp = true;
    }
    CHECK(sawKeyUp && sawLeftUp);
    sink.clear();
    sendBinKey(input, true, "KeyA");
    sendBinKey(input, true, "KeyB");
    CHECK(sink.events.empty());
}

void testBinaryText() {
    RecordedSink sink;
    Input input(RECT{0, 0, 1920, 1080}, &RecordedSink::callback, &sink);

    auto frame = makeBinaryText("Hi\xC3\xA9"); // "Hié"
    input.receiveBinary(frame.data(), frame.size());
    CHECK(sink.events.size() == 6);
    const wchar_t expected[] = {L'H', L'i', L'\u00E9'};
    for (size_t i = 0; i < 3; ++i) {
        CHECK(sink.events[i * 2].type == INPUT_KEYBOARD);
        CHECK(sink.events[i * 2].ki.wScan == expected[i]);
        CHECK(sink.events[i * 2].ki.dwFlags == KEYEVENTF_UNICODE);
        CHECK(sink.events[i * 2 + 1].type == INPUT_KEYBOARD);
        CHECK(sink.events[i * 2 + 1].ki.wScan == expected[i]);
        CHECK(sink.events[i * 2 + 1].ki.dwFlags == (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP));
    }
}

void testMagnify() {
    RecordedSink sink;
    Input input(RECT{0, 0, 1920, 1080}, &RecordedSink::callback, &sink);
    auto sendMag = [&](uint8_t phase, bool hasPos, float amount) {
        auto frame = makeBinaryMagnify(phase, hasPos, 0x8000u, 0x8000u, amount);
        input.receiveBinary(frame.data(), frame.size());
    };
    auto isCtrl = [](const INPUT& ev, bool up) {
        return ev.type == INPUT_KEYBOARD && ev.ki.wScan == 0x1D &&
               ev.ki.dwFlags == (KEYEVENTF_SCANCODE | (up ? KEYEVENTF_KEYUP : 0u));
    };
    auto isWheel = [](const INPUT& ev, LONG d) {
        return ev.type == INPUT_MOUSE && ev.mi.dwFlags == MOUSEEVENTF_WHEEL && static_cast<LONG>(ev.mi.mouseData) == d;
    };
    sendMag(0, true, 0.0f);
    CHECK(sink.events.size() == 2 && (sink.events[0].mi.dwFlags & MOUSEEVENTF_MOVE) && isCtrl(sink.events[1], false));
    sink.clear(); sendMag(1, true, 0.001f);
    CHECK(sink.events.size() == 1 && (sink.events[0].mi.dwFlags & MOUSEEVENTF_MOVE));
    sink.clear(); sendMag(1, false, 0.001f);
    CHECK(sink.events.size() == 1 && isWheel(sink.events[0], 1));
    sink.clear(); sendMag(1, false, -0.1f);
    CHECK(sink.events.size() == 1 && isWheel(sink.events[0], -60));
    sink.clear(); sendMag(1, false, 999.0f);
    CHECK(sink.events.size() == 1 && isWheel(sink.events[0], 2000));
    sink.clear(); sendMag(1, false, std::numeric_limits<float>::quiet_NaN());
    CHECK(sink.events.empty());
    sink.clear(); sendMag(2, true, 0.0f);
    CHECK(sink.events.size() == 1 && isCtrl(sink.events[0], true));
    sink.clear(); sendMag(2, false, 0.0f);
    CHECK(sink.events.empty());
    sendBinKey(input, true, "ControlLeft");
    sink.clear();
    sendMag(0, false, 0.0f);
    sendMag(1, false, 0.1f);
    sendMag(2, false, 0.0f);
    CHECK(sink.events.size() == 1 && isWheel(sink.events[0], 60));
    sendBinKey(input, false, "ControlLeft");
    sendMag(0, false, 0.0f);
    sendBinKey(input, true, "ControlLeft");
    sink.clear(); sendMag(2, false, 0.0f);
    CHECK(sink.events.empty());
    sendBinKey(input, false, "ControlLeft");
    sendMag(0, false, 0.0f);
    sink.clear(); input.release();
    CHECK(sink.events.size() == 1 && isCtrl(sink.events[0], true));
    sendMag(0, false, 0.0f);
    sink.clear(); input.close();
    CHECK(sink.events.size() == 1 && isCtrl(sink.events[0], true));
}

} // namespace

int main(int argc, char** argv) {
    testScanCodeMapping();
    testHeldKeysRepeatReleaseAndMalformed();
    testMouseButtonsAndXButtons();
    testLayoutTranslationMatrix();
    testFractionalWheelAndClose();
    testBinaryText();
    testMagnify();
    if (argc > 1 && std::strcmp(argv[1], "--live") == 0) {
        testLiveSendInput();
        std::printf("PASS test_input + --live (%d checks)\n", g_checks);
    } else {
        std::printf("PASS test_input (%d checks)\n", g_checks);
    }
    return 0;
}
