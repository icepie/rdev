#include "Input.h"
#include "media/DesktopSync.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

namespace tv {
namespace {
constexpr uint8_t kControlLeftScan = 0x1Du;
constexpr uint8_t kPauseSlot = 0x45u;
constexpr uint8_t kHangulSlot = 0x7Fu;
constexpr uint8_t kHanjaSlot = 0xFFu;
constexpr double kMagnifyWheelScale = 600.0;

void syncDesktop(bool force = false) {
    thread_local auto lastSync = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (!force && lastSync.time_since_epoch().count() != 0 &&
        now - lastSync < std::chrono::milliseconds(500)) {
        return;
    }
    lastSync = now;
    syncThreadInputDesktop();
}

// Encodes an IBM PC AT Set-1 physical scan code in 1 byte (0 = unmapped):
// bits 0..6 = scan code (0x01..0x7E), bit 7 (0x80) = extended E0 prefix.
// Reserved slots 0x45 (unused by NumLock, which is extended 0xC5), 0x7F, and 0xFF map to VK_PAUSE, VK_HANGUL, and VK_HANJA.
uint8_t scanCode(std::string_view code) {
    if (code.size() == 4 && code.starts_with("Key") && code[3] >= 'A' && code[3] <= 'Z') {
        static constexpr uint8_t kLetterScans[26] = {
            0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
            0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
        };
        return kLetterScans[code[3] - 'A'];
    }
    if (code.size() == 6 && code.starts_with("Digit") && code[5] >= '0' && code[5] <= '9') {
        return code[5] == '0' ? uint8_t(0x0Bu) : static_cast<uint8_t>(0x02u + (code[5] - '1'));
    }
    if (code.size() == 7 && code.starts_with("Numpad") && code[6] >= '0' && code[6] <= '9') {
        static constexpr uint8_t kNumpadDigitScans[10] = {
            0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49,
        };
        return kNumpadDigitScans[code[6] - '0'];
    }
    if (code.size() >= 2 && code.size() <= 3 && code[0] == 'F' && code[1] >= '1' && code[1] <= '9') {
        int n = code[1] - '0';
        if (code.size() == 3) {
            if (code[2] < '0' || code[2] > '9') return 0;
            n = n * 10 + (code[2] - '0');
        }
        if (n >= 1 && n <= 24) {
            static constexpr uint8_t kFuncScans[24] = {
                0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,
                0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x76,
            };
            return kFuncScans[n - 1];
        }
    }
    struct ScanEntry { std::string_view name; uint8_t encoded; };
    static constexpr ScanEntry keys[] = {
        {"Escape", 0x01}, {"Minus", 0x0C}, {"Equal", 0x0D}, {"Backspace", 0x0E}, {"Tab", 0x0F},
        {"BracketLeft", 0x1A}, {"BracketRight", 0x1B}, {"Enter", 0x1C}, {"ControlLeft", 0x1D},
        {"Semicolon", 0x27}, {"Quote", 0x28}, {"Backquote", 0x29}, {"ShiftLeft", 0x2A},
        {"Backslash", 0x2B}, {"IntlHash", 0x2B}, {"Comma", 0x33}, {"Period", 0x34},
        {"Slash", 0x35}, {"ShiftRight", 0x36}, {"NumpadMultiply", 0x37}, {"AltLeft", 0x38},
        {"Space", 0x39}, {"CapsLock", 0x3A}, {"Pause", kPauseSlot}, {"ScrollLock", 0x46},
        {"NumpadSubtract", 0x4A}, {"NumpadAdd", 0x4E}, {"NumpadDecimal", 0x53},
        {"IntlBackslash", 0x56}, {"NumpadEqual", 0x59}, {"KanaMode", 0x70}, {"IntlRo", 0x73},
        {"Convert", 0x79}, {"NonConvert", 0x7B}, {"IntlYen", 0x7D}, {"NumpadComma", 0x7E},
        {"Lang1", kHangulSlot}, {"Lang2", kHanjaSlot},
        // Extended (E0-prefixed) keys: bit 7 set
        {"MediaTrackPrevious", 0x90}, {"MediaTrackNext", 0x99}, {"NumpadEnter", 0x9C},
        {"ControlRight", 0x9D}, {"AudioVolumeMute", 0xA0}, {"MediaPlayPause", 0xA2},
        {"MediaStop", 0xA4}, {"AudioVolumeDown", 0xAE}, {"AudioVolumeUp", 0xB0},
        {"NumpadDivide", 0xB5},
        {"PrintScreen", 0xB7}, {"AltRight", 0xB8}, {"NumLock", 0xC5}, {"Home", 0xC7},
        {"ArrowUp", 0xC8}, {"PageUp", 0xC9}, {"ArrowLeft", 0xCB}, {"ArrowRight", 0xCD},
        {"End", 0xCF}, {"ArrowDown", 0xD0}, {"PageDown", 0xD1}, {"Insert", 0xD2},
        {"Delete", 0xD3}, {"MetaLeft", 0xDB}, {"MetaRight", 0xDC}, {"ContextMenu", 0xDD},
    };
    for (const auto& entry : keys) {
        if (entry.name == code) return entry.encoded;
    }
    return 0;
}
constexpr unsigned kMouseButtonCount = 5;
constexpr DWORD downFlags[kMouseButtonCount] = {
    MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN,
};
constexpr DWORD upFlags[kMouseButtonCount] = {
    MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_XUP, MOUSEEVENTF_XUP,
};
constexpr DWORD buttonData[kMouseButtonCount] = {0, 0, 0, XBUTTON1, XBUTTON2};
uint16_t readLE16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}
uint32_t readLE32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0])
        | (static_cast<uint32_t>(p[1]) << 8)
        | (static_cast<uint32_t>(p[2]) << 16)
        | (static_cast<uint32_t>(p[3]) << 24);
}
float readLEFloat(const uint8_t* p) {
    const uint32_t bits = readLE32(p);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}
LONG normCoord(double norm, LONG lo, LONG hi, int origin, int extent) {
    const double clamped = std::isfinite(norm) ? std::clamp(norm, 0.0, 1.0) : 0.0;
    const double pixel = static_cast<double>(lo) + clamped * static_cast<double>(std::max<LONG>(0, hi - lo - 1));
    const double vOrigin = static_cast<double>(GetSystemMetrics(origin));
    const double vExtent = static_cast<double>(std::max(1, GetSystemMetrics(extent)));
    const double mapped = std::clamp(((pixel - vOrigin) + 0.5) * 65536.0 / vExtent, 0.0, 65535.0);
    return static_cast<LONG>(std::lround(mapped));
}
LONG stepAxis(double& acc, double delta) {
    constexpr double kEps = 1e-5;
    const double clamped = std::clamp(delta, -2000.0, 2000.0);
    if ((acc > 0.0 && clamped < 0.0) || (acc < 0.0 && clamped > 0.0)) {
        acc = 0.0;
    }
    acc = std::clamp(acc + clamped, -2000.0, 2000.0);
    const auto whole = static_cast<LONG>(std::trunc(acc + (acc >= 0.0 ? kEps : -kEps)));
    if (whole != 0) {
        acc -= static_cast<double>(whole);
        if (std::abs(acc) < kEps) acc = 0.0;
    }
    return whole;
}
}
void Input::sendInputs(UINT count, INPUT* events) {
    if (sink_) {
        sink_(sinkCtx_, count, events);
        return;
    }
    if (SendInput(count, events, sizeof(INPUT)) == 0) {
        syncDesktop(true);
        SendInput(count, events, sizeof(INPUT));
    }
}
void Input::mouse(DWORD flags, LONG x, LONG y, DWORD data) {
    INPUT e{};
    e.type = INPUT_MOUSE;
    e.mi = {x, y, data, flags, 0, 0};
    sendInputs(1, &e);
}
void Input::mouseButton(uint8_t button, bool down) {
    const uint8_t mask = static_cast<uint8_t>(1u << button);
    if (down && !(buttons_ & mask)) {
        buttons_ |= mask;
        mouse(downFlags[button], 0, 0, buttonData[button]);
    } else if (!down && (buttons_ & mask)) {
        buttons_ &= static_cast<uint8_t>(~mask);
        mouse(upFlags[button], 0, 0, buttonData[button]);
    }
}
void Input::sendKey(uint8_t encoded, bool up) {
    INPUT e{};
    e.type = INPUT_KEYBOARD;
    if (encoded == kPauseSlot || encoded == kHangulSlot || encoded == kHanjaSlot) {
        e.ki.wVk = encoded == kPauseSlot ? VK_PAUSE : (encoded == kHangulSlot ? VK_HANGUL : VK_HANJA);
        e.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0u;
    } else {
        e.ki.wScan = static_cast<WORD>(encoded & 0x7Fu);
        e.ki.dwFlags = KEYEVENTF_SCANCODE
            | ((encoded & 0x80u) ? KEYEVENTF_EXTENDEDKEY : 0u)
            | (up ? KEYEVENTF_KEYUP : 0u);
    }
    sendInputs(1, &e);
}
bool Input::isKeyHeld(uint8_t encoded) const {
    return (keys_[encoded >> 6u] & (1ULL << (encoded & 63u))) != 0;
}
void Input::releaseMagnifyCtrl() {
    if (magnifySynthCtrl_) {
        magnifySynthCtrl_ = false;
        if (!isKeyHeld(kControlLeftScan)) {
            sendKey(kControlLeftScan, true);
        }
    }
}
void Input::handleKey(std::string_view code, bool down) {
    const uint8_t encoded = scanCode(code);
    if (!encoded) return;
    const uint64_t bit = 1ULL << (encoded & 63u);
    uint64_t& word = keys_[encoded >> 6u];
    if (down) {
        if (encoded == kControlLeftScan && magnifySynthCtrl_) {
            magnifySynthCtrl_ = false;
        }
        sendKey(encoded, false);
        word |= bit;
    } else if (word & bit) {
        word &= ~bit;
        sendKey(encoded, true);
    }
}
void Input::handleWheel(double dxRaw, double dyRaw) {
    if (!std::isfinite(dxRaw) || !std::isfinite(dyRaw)) return;
    const LONG dy = stepAxis(wheelY_, -dyRaw);
    const LONG dx = stepAxis(wheelX_, dxRaw);
    if (dy) mouse(MOUSEEVENTF_WHEEL, 0, 0, static_cast<DWORD>(dy));
    if (dx) mouse(MOUSEEVENTF_HWHEEL, 0, 0, static_cast<DWORD>(dx));
}
void Input::handleMagnify(uint8_t phase, bool hasPos, double x, double y, double amount) {
    if (phase == 2) {
        releaseMagnifyCtrl();
        magnifyActive_ = false;
        magnifyAccum_ = 0.0;
        return;
    }
    if (phase != 0 && phase != 1) return;
    if (hasPos && std::isfinite(x) && std::isfinite(y)) {
        mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
            normCoord(x, bounds_.left, bounds_.right, SM_XVIRTUALSCREEN, SM_CXVIRTUALSCREEN),
            normCoord(y, bounds_.top, bounds_.bottom, SM_YVIRTUALSCREEN, SM_CYVIRTUALSCREEN));
    }
    if (phase == 0) {
        magnifyAccum_ = 0.0;
    }
    magnifyActive_ = true;
    if (!magnifySynthCtrl_ && !isKeyHeld(kControlLeftScan)) {
        sendKey(kControlLeftScan, false);
        magnifySynthCtrl_ = true;
    }
    if (std::isfinite(amount) && amount != 0.0) {
        const double scaled = std::clamp(amount, -4.0, 4.0) * kMagnifyWheelScale;
        const LONG delta = stepAxis(magnifyAccum_, scaled);
        if (delta) mouse(MOUSEEVENTF_WHEEL, 0, 0, static_cast<DWORD>(delta));
    }
}
void Input::receiveBinary(const uint8_t* data, size_t len) {
    if (!data || len == 0) return;
    const uint8_t tag = data[0];
    std::lock_guard lock(mutex_);
    if (closed_) return;
    if (!sink_) syncDesktop();
    switch (tag) {
    case 0x01: { // mousemove: type(u8=1), mods(u8), x(u16), y(u16), seq(u32)
        if (len != 10) return;
        const uint16_t xRaw = readLE16(data + 2);
        const uint16_t yRaw = readLE16(data + 4);
        const uint32_t seq = readLE32(data + 6);
        if (seq != 0) {
            if (hasPointerSeq_ && static_cast<int32_t>(seq - lastPointerSeq_) <= 0) return;
            lastPointerSeq_ = seq;
            hasPointerSeq_ = true;
        }
        mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
            normCoord(static_cast<double>(xRaw) / 65535.0, bounds_.left, bounds_.right, SM_XVIRTUALSCREEN, SM_CXVIRTUALSCREEN),
            normCoord(static_cast<double>(yRaw) / 65535.0, bounds_.top, bounds_.bottom, SM_YVIRTUALSCREEN, SM_CYVIRTUALSCREEN));
        break;
    }
    case 0x02:   // mousedown: type(u8=2), mods(u8), button(u8), x(u16), y(u16), seq(u32)
    case 0x03: { // mouseup:   type(u8=3), mods(u8), button(u8), x(u16), y(u16), seq(u32)
        if (len != 11) return;
        const uint8_t button = data[2];
        if (button >= kMouseButtonCount) return;
        const uint16_t xRaw = readLE16(data + 3);
        const uint16_t yRaw = readLE16(data + 5);
        const uint32_t seq = readLE32(data + 7);
        if (seq != 0) {
            if (!hasPointerSeq_ || static_cast<int32_t>(seq - lastPointerSeq_) > 0) {
                lastPointerSeq_ = seq;
                hasPointerSeq_ = true;
            }
        }
        mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
            normCoord(static_cast<double>(xRaw) / 65535.0, bounds_.left, bounds_.right, SM_XVIRTUALSCREEN, SM_CXVIRTUALSCREEN),
            normCoord(static_cast<double>(yRaw) / 65535.0, bounds_.top, bounds_.bottom, SM_YVIRTUALSCREEN, SM_CYVIRTUALSCREEN));
        mouseButton(button, tag == 0x02);
        break;
    }
    case 0x04: { // wheel: type(u8=4), mods(u8), flags(u8: bit0=pixel, bit1=hasCoords), x(u16), y(u16), dx(f32), dy(f32)
        if (len != 15) return;
        const uint8_t flags = data[2];
        const uint16_t xRaw = readLE16(data + 3);
        const uint16_t yRaw = readLE16(data + 5);
        const float dxRaw = readLEFloat(data + 7);
        const float dyRaw = readLEFloat(data + 11);
        if (!std::isfinite(dxRaw) || !std::isfinite(dyRaw)) return;
        if (flags & 0x02u) {
            mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                normCoord(static_cast<double>(xRaw) / 65535.0, bounds_.left, bounds_.right, SM_XVIRTUALSCREEN, SM_CXVIRTUALSCREEN),
                normCoord(static_cast<double>(yRaw) / 65535.0, bounds_.top, bounds_.bottom, SM_YVIRTUALSCREEN, SM_CYVIRTUALSCREEN));
        }
        handleWheel(static_cast<double>(dxRaw), static_cast<double>(dyRaw));
        break;
    }
    case 0x05:   // keydown: type(u8=5), mods(u8), repeat(u8), codeLen(u8), utf8(code)
    case 0x06: { // keyup:   type(u8=6), mods(u8), repeat(u8), codeLen(u8), utf8(code)
        if (len < 4) return;
        const uint8_t codeLen = data[3];
        if (codeLen == 0 || len != static_cast<size_t>(4u + codeLen)) return;
        std::string_view code(reinterpret_cast<const char*>(data + 4), codeLen);
        handleKey(code, tag == 0x05);
        break;
    }
    case 0x07: { // text: type(u8=7), byteLen(u16le), utf8(text)
        if (len < 3) return;
        const uint16_t byteLen = readLE16(data + 1);
        if (byteLen == 0 || len < static_cast<size_t>(3u + byteLen)) return;
        const char* textPtr = reinterpret_cast<const char*>(data + 3);
        const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, textPtr, static_cast<int>(byteLen), nullptr, 0);
        if (size <= 0) return;
        std::wstring chars(static_cast<size_t>(size), L'\0');
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, textPtr, static_cast<int>(byteLen), chars.data(), size) <= 0) return;
        for (wchar_t c : chars) {
            INPUT pair[2]{};
            for (auto& event : pair) {
                event.type = INPUT_KEYBOARD;
                event.ki.wScan = c;
                event.ki.dwFlags = KEYEVENTF_UNICODE;
            }
            pair[1].ki.dwFlags |= KEYEVENTF_KEYUP;
            sendInputs(2, pair);
        }
        break;
    }
    case 0x08: { // magnify: type(u8=8), phase(u8), flags(u8: bit0=hasPos), x(u16le), y(u16le), amount(f32le)
        if (len != 11) return;
        const uint8_t phase = data[1];
        const bool hasPos = (data[2] & 0x01u) != 0;
        const uint16_t xRaw = readLE16(data + 3);
        const uint16_t yRaw = readLE16(data + 5);
        const float amount = readLEFloat(data + 7);
        if (!std::isfinite(amount)) return;
        handleMagnify(phase, hasPos,
            static_cast<double>(xRaw) / 65535.0,
            static_cast<double>(yRaw) / 65535.0,
            static_cast<double>(amount));
        break;
    }
    default:
        break;
    }
}
void Input::releaseLocked() {
    for (unsigned w = 0; w < 4; ++w) {
        uint64_t bits = keys_[w];
        keys_[w] = 0;
        for (unsigned b = 0; bits; ++b, bits >>= 1u) {
            if (bits & 1ULL) sendKey(static_cast<uint8_t>(w * 64u + b), true);
        }
    }
    releaseMagnifyCtrl();
    for (unsigned btn = 0; btn < kMouseButtonCount; ++btn) {
        if (buttons_ & (1u << btn)) mouse(upFlags[btn], 0, 0, buttonData[btn]);
    }
    buttons_ = 0;
    wheelX_ = 0.0;
    wheelY_ = 0.0;
    magnifyActive_ = false;
    magnifyAccum_ = 0.0;
}
void Input::release() {
    std::lock_guard lock(mutex_);
    releaseLocked();
}
void Input::close() {
    std::lock_guard lock(mutex_);
    closed_ = true;
    releaseLocked();
}
}
