#include "DisplayModes.h"
#include "SmallContainers.h"
#include "VirtualDisplay.h"
#include <algorithm>
#include <functional>

namespace tv::modes {
namespace {
constexpr auto records = L"Software\\TailRemote\\TemporaryDisplayModes";
struct Mode {
    DWORD width, height, hz, bits, orientation, flags;
    bool operator==(const Mode&) const = default;
};
struct Record { Mode original, applied; };
Mode signature(const DEVMODEW& m) {
    return {m.dmPelsWidth, m.dmPelsHeight, m.dmDisplayFrequency, m.dmBitsPerPel, m.dmDisplayOrientation, m.dmDisplayFlags};
}
bool current(const Display& d, DEVMODEW& m, std::string* err = nullptr) {
    m = {};
    m.dmSize = sizeof(m);
    if (!EnumDisplaySettingsExW(d.name.c_str(), ENUM_CURRENT_SETTINGS, &m, 0)) {
        if (err) *err = "Display is no longer available";
        return false;
    }
    return true;
}
std::wstring identity(const Display& d) {
    DISPLAY_DEVICEW monitor{};
    monitor.cb = sizeof(monitor);
    if (!EnumDisplayDevicesW(d.name.c_str(), 0, &monitor, EDD_GET_DEVICE_INTERFACE_NAME)) return {};
    return monitor.DeviceID;
}
bool read(const std::wstring& id, Record& rec) {
    DWORD size = sizeof(rec);
    return !id.empty() && RegGetValueW(HKEY_CURRENT_USER, records, id.c_str(), RRF_RT_REG_BINARY, nullptr, &rec, &size) == ERROR_SUCCESS && size == sizeof(rec);
}
bool save(const std::wstring& id, const Record& rec, std::string* err = nullptr) {
    if (RegSetKeyValueW(HKEY_CURRENT_USER, records, id.c_str(), REG_BINARY, &rec, sizeof(rec)) != ERROR_SUCCESS) {
        if (err) *err = "Could not save original display mode";
        return false;
    }
    return true;
}
void forget(const std::wstring& id) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, records, id.c_str());
}
template<class F> void enumerate(const Display& d, F visit) {
    DEVMODEW m{};
    m.dmSize = sizeof(m);
    for (DWORD i = 0; EnumDisplaySettingsExW(d.name.c_str(), i, &m, 0); ++i) visit(m);
}
bool compatible(const DEVMODEW& m, const DEVMODEW& active) {
    return m.dmBitsPerPel == active.dmBitsPerPel && m.dmDisplayOrientation == active.dmDisplayOrientation &&
           m.dmDisplayFlags == active.dmDisplayFlags && (m.dmDisplayFrequency == active.dmDisplayFrequency ||
           m.dmDisplayFrequency >= std::min<DWORD>(active.dmDisplayFrequency > 1 ? active.dmDisplayFrequency : 60, 60));
}
bool apply(const Display& d, DEVMODEW mode) {
    // Change only the mode, preserving the monitor's place in the extended desktop.
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL | DM_DISPLAYFLAGS;
    return ChangeDisplaySettingsExW(d.name.c_str(), &mode, nullptr, CDS_TEST, nullptr) == DISP_CHANGE_SUCCESSFUL &&
           ChangeDisplaySettingsExW(d.name.c_str(), &mode, nullptr, 0, nullptr) == DISP_CHANGE_SUCCESSFUL;
}
} // namespace

void writeRow(MutJsonVal out, const Display& d) {
    const int w = d.bounds.right - d.bounds.left, h = d.bounds.bottom - d.bounds.top;
    const bool isVirt = vdd::isVirtualOutput(d.name);
    Record rec{};
    DEVMODEW cur{};
    const bool saved = !isVirt && read(identity(d), rec) && current(d, cur) && signature(cur) == rec.applied;
    out.set("id", d.id)
       .set("name", isVirt ? std::string("Virtual Display") : d.id)
       .set("width", MulDiv(w, 96, d.dpi))
       .set("height", MulDiv(h, 96, d.dpi))
       .set("pixelWidth", w)
       .set("pixelHeight", h)
       .set("refreshRate", d.refreshRate)
       .set("primary", d.primary)
       .set("isVirtual", isVirt)
       .set("canRestore", saved)
       .set("gpu", d.gpu)
       .set("hdr", d.hdr);
}
bool writeChoices(MutJsonVal outArr, const Display& d, std::string* err) {
    DEVMODEW active{};
    if (!current(d, active, err)) return false;
    std::vector<std::pair<int, int>> sizes;
    enumerate(d, [&](auto& m) {
        if (compatible(m, active)) insertUnique(sizes, std::pair<int, int>{int(m.dmPelsWidth), int(m.dmPelsHeight)});
    });
    insertionSort(sizes.begin(), sizes.end(), std::greater<>{});
    for (auto [w, h] : sizes) outArr.pushObj().set("width", w).set("height", h);
    return true;
}
bool change(const Display& d, int w, int h, std::string* err) {
    DEVMODEW active{};
    if (!current(d, active, err)) return false;
    auto before = signature(active);
    if (before.width == DWORD(w) && before.height == DWORD(h)) return true;
    DEVMODEW target{};
    enumerate(d, [&](auto& m) {
        int preferred = active.dmDisplayFrequency > 1 ? int(active.dmDisplayFrequency) : 60;
        if (m.dmPelsWidth == DWORD(w) && m.dmPelsHeight == DWORD(h) && compatible(m, active) &&
            (!target.dmSize || std::abs(int(m.dmDisplayFrequency) - preferred) < std::abs(int(target.dmDisplayFrequency) - preferred)))
            target = m;
    });
    if (!target.dmSize) return false;
    auto id = identity(d);
    if (id.empty()) {
        if (err) *err = "Could not identify physical monitor";
        return false;
    }
    Record previous{};
    bool owned = read(id, previous) && previous.applied == before;
    Record next{owned ? previous.original : before, signature(target)};
    if (!save(id, next, err)) return false;
    if (!apply(d, target)) {
        if (owned) save(id, previous); else forget(id);
        return false;
    }
    if (next.original == next.applied) forget(id);
    return true;
}
bool restore(const Display& d) {
    auto id = identity(d);
    Record rec{};
    if (!read(id, rec)) return true;
    DEVMODEW cur{};
    if (!current(d, cur)) return false;
    if (signature(cur) != rec.applied) { forget(id); return true; }
    DEVMODEW target{};
    enumerate(d, [&](auto& m) { if (signature(m) == rec.original) target = m; });
    if (!target.dmSize || !apply(d, target)) return false;
    forget(id);
    return true;
}
} // namespace tv::modes
