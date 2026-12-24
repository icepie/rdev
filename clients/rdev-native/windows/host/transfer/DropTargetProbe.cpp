#include "DropTargetProbe.h"
#include "media/DesktopSync.h"
#include "I18n.h"
#include "WinFs.h"
#include <objbase.h>
#include <exdisp.h>
#include <servprov.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <vector>

namespace tv {
namespace {

using Microsoft::WRL::ComPtr;

struct CoInitGuard {
    bool initialized = false;
    CoInitGuard() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        initialized = (hr == S_OK || hr == S_FALSE);
    }
    ~CoInitGuard() {
        if (initialized) CoUninitialize();
    }
    CoInitGuard(const CoInitGuard&) = delete;
    CoInitGuard& operator=(const CoInitGuard&) = delete;
};

POINT toScreenPoint(double normX, double normY, const RECT& bounds) {
    const double cx = std::clamp(normX, 0.0, 1.0);
    const double cy = std::clamp(normY, 0.0, 1.0);
    const LONG w = std::max<LONG>(1, bounds.right - bounds.left);
    const LONG h = std::max<LONG>(1, bounds.bottom - bounds.top);
    POINT pt{};
    pt.x = bounds.left + static_cast<LONG>(std::lround(cx * static_cast<double>(w - 1)));
    pt.y = bounds.top + static_cast<LONG>(std::lround(cy * static_cast<double>(h - 1)));
    return pt;
}

std::wstring windowClassName(HWND hwnd) {
    wchar_t buf[128]{};
    int n = GetClassNameW(hwnd, buf, static_cast<int>(std::size(buf)));
    return n > 0 ? std::wstring(buf, static_cast<size_t>(n)) : std::wstring{};
}

bool isDesktopWindow(HWND hit, HWND root) {
    const auto rootCls = windowClassName(root);
    if (rootCls == L"Progman" || rootCls == L"WorkerW") return true;
    const auto hitCls = windowClassName(hit);
    if (hitCls == L"SysListView32") {
        HWND parent = GetParent(hit);
        if (parent && windowClassName(parent) == L"SHELLDLL_DefView") return true;
    }
    return false;
}

bool isExplorerWindow(HWND root) {
    const auto cls = windowClassName(root);
    return cls == L"CabinetWClass" || cls == L"ExploreWClass";
}

bool queryExplorerFolderPath(HWND rootHwnd, std::wstring& outPath) {
    CoInitGuard com;
    ComPtr<IShellWindows> shellWindows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&shellWindows))) || !shellWindows) {
        return false;
    }
    long count = 0;
    if (FAILED(shellWindows->get_Count(&count)) || count <= 0) return false;

    for (long i = 0; i < count; ++i) {
        VARIANT idx{};
        idx.vt = VT_I4;
        idx.lVal = i;
        ComPtr<IDispatch> disp;
        if (FAILED(shellWindows->Item(idx, &disp)) || !disp) continue;

        ComPtr<IWebBrowserApp> browser;
        if (FAILED(disp.As(&browser)) || !browser) continue;

        SHANDLE_PTR hwndVal = 0;
        if (FAILED(browser->get_HWND(&hwndVal))) continue;
        if (reinterpret_cast<HWND>(hwndVal) != rootHwnd) continue;

        ComPtr<IServiceProvider> sp;
        if (FAILED(browser.As(&sp)) || !sp) return false;

        ComPtr<IShellBrowser> shellBrowser;
        if (FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&shellBrowser))) || !shellBrowser) {
            return false;
        }

        ComPtr<IShellView> shellView;
        if (FAILED(shellBrowser->QueryActiveShellView(&shellView)) || !shellView) return false;

        ComPtr<IFolderView> folderView;
        if (FAILED(shellView.As(&folderView)) || !folderView) return false;

        ComPtr<IPersistFolder2> persistFolder;
        if (FAILED(folderView->GetFolder(IID_PPV_ARGS(&persistFolder))) || !persistFolder) return false;

        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(persistFolder->GetCurFolder(&pidl)) || !pidl) return false;

        wchar_t pathBuf[MAX_PATH * 4]{};
        const BOOL ok = SHGetPathFromIDListW(pidl, pathBuf);
        CoTaskMemFree(pidl);
        if (!ok || pathBuf[0] == L'\0') return false;

        std::wstring candidate(pathBuf);
        DWORD attrs = GetFileAttributesW(candidate.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) return false;
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
        if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
        outPath = std::move(candidate);
        return true;
    }
    return false;
}

std::wstring queryProcessImagePath(DWORD pid) {
    if (pid == 0) return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    wchar_t pathBuf[MAX_PATH * 2]{};
    DWORD size = static_cast<DWORD>(std::size(pathBuf));
    const BOOL ok = QueryFullProcessImageNameW(proc, 0, pathBuf, &size);
    CloseHandle(proc);
    return (ok && size > 0) ? std::wstring(pathBuf, size) : std::wstring{};
}

const std::wstring& currentProcessImagePath() {
    static const std::wstring kPath = [] {
        wchar_t pathBuf[MAX_PATH * 2]{};
        DWORD size = static_cast<DWORD>(std::size(pathBuf));
        const BOOL ok = QueryFullProcessImageNameW(GetCurrentProcess(), 0, pathBuf, &size);
        return (ok && size > 0) ? std::wstring(pathBuf, size) : std::wstring{};
    }();
    return kPath;
}

bool equalsIgnoreCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

bool isOwnWindow(HWND root) {
    DWORD pid = 0;
    GetWindowThreadProcessId(root, &pid);
    if (pid == GetCurrentProcessId()) return true;
    if (windowClassName(root) == L"TailRemote.NativePanel") return true;
    if (pid != 0) {
        const auto& selfPath = currentProcessImagePath();
        if (!selfPath.empty()) {
            const auto targetPath = queryProcessImagePath(pid);
            if (!targetPath.empty() && equalsIgnoreCase(targetPath, selfPath)) {
                return true;
            }
        }
    }
    return false;
}

std::string queryAppLabel(HWND rootHwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(rootHwnd, &pid);
    const std::wstring imagePath = queryProcessImagePath(pid);
    if (!imagePath.empty()) {
        std::wstring stem = fs::filename(imagePath);
        if (stem.size() > 4) {
            std::wstring tail = stem.substr(stem.size() - 4);
            for (auto& ch : tail) ch = static_cast<wchar_t>(std::towlower(ch));
            if (tail == L".exe") stem.resize(stem.size() - 4);
        }
        if (!stem.empty()) {
            if (stem[0] >= L'a' && stem[0] <= L'z') {
                stem[0] = static_cast<wchar_t>(stem[0] - L'a' + L'A');
            }
            return i18n::toUtf8(stem);
        }
    }
    wchar_t titleBuf[128]{};
    int len = GetWindowTextW(rootHwnd, titleBuf, static_cast<int>(std::size(titleBuf)));
    if (len > 0) {
        return i18n::toUtf8(std::wstring_view(titleBuf, static_cast<size_t>(len)));
    }
    return {};
}

} // namespace

DropTargetResult probeDropTarget(double normX, double normY, const RECT& displayBounds) {
    DropTargetResult fallback;
    if (displayBounds.right <= displayBounds.left || displayBounds.bottom <= displayBounds.top) {
        return fallback;
    }
    syncThreadInputDesktop();

    const POINT pt = toScreenPoint(normX, normY, displayBounds);
    HWND hit = WindowFromPoint(pt);
    if (!hit) return fallback;

    HWND root = GetAncestor(hit, GA_ROOT);
    if (!root) root = hit;

    // Ignore our own host and panel windows.
    if (isOwnWindow(root)) return fallback;

    if (isDesktopWindow(hit, root)) {
        return DropTargetResult{"desktop", "Desktop", {}};
    }

    if (isExplorerWindow(root)) {
        std::wstring folderPath;
        if (queryExplorerFolderPath(root, folderPath)) {
            std::wstring labelW = fs::filename(folderPath);
            if (labelW.empty()) labelW = folderPath;
            return DropTargetResult{"folder", i18n::toUtf8(labelW), i18n::toUtf8(folderPath)};
        }
        return fallback;
    }

    const std::string appLabel = queryAppLabel(root);
    if (!appLabel.empty()) {
        return DropTargetResult{"app", appLabel, {}};
    }
    return fallback;
}

bool pasteAtDropPoint(double normX, double normY, const RECT& displayBounds) {
    if (displayBounds.right <= displayBounds.left || displayBounds.bottom <= displayBounds.top) {
        return false;
    }
    syncThreadInputDesktop();

    const POINT pt = toScreenPoint(normX, normY, displayBounds);
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
    const LONG absX = static_cast<LONG>(std::lround(((pt.x - vx) * 65535.0) / std::max(1, vw - 1)));
    const LONG absY = static_cast<LONG>(std::lround(((pt.y - vy) * 65535.0) / std::max(1, vh - 1)));

    INPUT click[3]{};
    click[0].type = INPUT_MOUSE;
    click[0].mi.dx = absX;
    click[0].mi.dy = absY;
    click[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    click[1].type = INPUT_MOUSE;
    click[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    click[2].type = INPUT_MOUSE;
    click[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    if (SendInput(3, click, sizeof(INPUT)) != 3) return false;

    Sleep(45);

    INPUT keys[4]{};
    keys[0].type = INPUT_KEYBOARD;
    keys[0].ki.wVk = VK_CONTROL;
    keys[1].type = INPUT_KEYBOARD;
    keys[1].ki.wVk = 'V';
    keys[2].type = INPUT_KEYBOARD;
    keys[2].ki.wVk = 'V';
    keys[2].ki.dwFlags = KEYEVENTF_KEYUP;
    keys[3].type = INPUT_KEYBOARD;
    keys[3].ki.wVk = VK_CONTROL;
    keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    return SendInput(4, keys, sizeof(INPUT)) == 4;
}

} // namespace tv
