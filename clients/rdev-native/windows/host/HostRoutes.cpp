#include "HostInternal.h"
#include "DisplayModes.h"
#include "media/DesktopSync.h"
#include "Service.h"
#include "VirtualDisplay.h"
#include "WakeOnLAN.h"
#include "WinFs.h"
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>

namespace tv::host_detail {
namespace {
std::string renderAppleTouchIconPng() {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC grpRes = FindResourceW(mod, MAKEINTRESOURCEW(101), RT_GROUP_ICON);
    if (!grpRes) return {};
    HGLOBAL grpMem = LoadResource(mod, grpRes);
    if (!grpMem) return {};
    auto* grpBytes = static_cast<PBYTE>(LockResource(grpMem));
    DWORD grpSize = SizeofResource(mod, grpRes);
    if (!grpBytes || grpSize < 6) return {};
    const uint16_t idCount = static_cast<uint16_t>(grpBytes[4]) | (static_cast<uint16_t>(grpBytes[5]) << 8);
    if (idCount == 0 || grpSize < 6u + static_cast<size_t>(idCount) * 14u) return {};
    int iconId = LookupIconIdFromDirectoryEx(grpBytes, TRUE, 256, 256, LR_DEFAULTCOLOR);
    if (iconId <= 0) return {};
    HRSRC iconRes = FindResourceW(mod, MAKEINTRESOURCEW(iconId), RT_ICON);
    if (!iconRes) return {};
    HGLOBAL iconMem = LoadResource(mod, iconRes);
    if (!iconMem) return {};
    auto* iconBytes = static_cast<BYTE*>(LockResource(iconMem));
    DWORD iconSize = SizeofResource(mod, iconRes);
    if (!iconBytes || iconSize < 8) return {};

    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct ComGuard {
        bool uninit;
        ~ComGuard() { if (uninit) CoUninitialize(); }
    } comGuard{SUCCEEDED(hrInit)};
    if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE) return {};

    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return {};

    ComPtr<IWICStream> inStream;
    if (FAILED(factory->CreateStream(&inStream)) ||
        FAILED(inStream->InitializeFromMemory(iconBytes, iconSize))) return {};

    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(factory->CreateDecoderFromStream(inStream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame))) return {};

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};

    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(converter.Get(), 180, 180, WICBitmapInterpolationModeHighQualityCubic))) return {};

    ComPtr<IStream> outStream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &outStream))) return {};

    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frameEncode;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(outStream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frameEncode, nullptr)) ||
        FAILED(frameEncode->Initialize(nullptr)) ||
        FAILED(frameEncode->SetSize(180, 180)) ||
        FAILED(frameEncode->SetPixelFormat(&fmt)) ||
        FAILED(frameEncode->WriteSource(scaler.Get(), nullptr)) ||
        FAILED(frameEncode->Commit()) ||
        FAILED(encoder->Commit())) return {};

    STATSTG st{};
    if (FAILED(outStream->Stat(&st, STATFLAG_NONAME)) || st.cbSize.QuadPart == 0) return {};
    HGLOBAL hMem = nullptr;
    if (FAILED(GetHGlobalFromStream(outStream.Get(), &hMem)) || !hMem) return {};
    const SIZE_T memSize = GlobalSize(hMem);
    if (st.cbSize.QuadPart > memSize) return {};
    const auto* raw = static_cast<const char*>(GlobalLock(hMem));
    if (!raw) return {};
    std::string png(raw, static_cast<size_t>(st.cbSize.QuadPart));
    GlobalUnlock(hMem);
    return png;
}
std::string cachedAppleTouchIconPng() {
    static std::mutex mu;
    static std::string cached;
    std::lock_guard lock(mu);
    if (cached.empty()) {
        cached = renderAppleTouchIconPng();
    }
    return cached;
}
std::string readSmallFile(const std::wstring& path, size_t maxBytes = 512 * 1024) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER sz{};
    std::string out;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && static_cast<uint64_t>(sz.QuadPart) <= maxBytes) {
        out.resize(static_cast<size_t>(sz.QuadPart));
        DWORD got = 0;
        if (!ReadFile(f, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) || got != out.size()) {
            out.clear();
        }
    }
    CloseHandle(f);
    return out;
}
std::string escapeInlineJson(std::string_view json) {
    std::string out;
    out.reserve(json.size() + 16);
    for (size_t i = 0; i < json.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(json[i]);
        if (c == '<') out.append("\\u003c");
        else if (c == '>') out.append("\\u003e");
        else if (c == '&') out.append("\\u0026");
        else if (c == 0xE2 && i + 2 < json.size() &&
                 static_cast<unsigned char>(json[i + 1]) == 0x80 &&
                 (static_cast<unsigned char>(json[i + 2]) == 0xA8 ||
                  static_cast<unsigned char>(json[i + 2]) == 0xA9)) {
            out.append(static_cast<unsigned char>(json[i + 2]) == 0xA8 ? "\\u2028" : "\\u2029");
            i += 2;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}
}
void replyEmpty(Res& res, int status) {
    res.status = status;
    res.set_content("{}", "application/json");
}
void writeUpdateStatus(MutJsonVal out, const updater::RemoteSnapshot& s) {
    out.set("current", s.current);
    const char* stateStr = "idle";
    switch (s.phase) {
    case updater::RemotePhase::Idle:        stateStr = "idle"; break;
    case updater::RemotePhase::Available:   stateStr = "available"; break;
    case updater::RemotePhase::Downloading: stateStr = "downloading"; break;
    case updater::RemotePhase::Verifying:   stateStr = "verifying"; break;
    case updater::RemotePhase::Installing:  stateStr = "installing"; break;
    case updater::RemotePhase::Error:       stateStr = "error"; break;
    }
    out.set("state", stateStr);
    if (s.phase == updater::RemotePhase::Downloading) {
        out.set("progress", std::clamp(s.progress, 0.0, 1.0));
    }
    if (s.phase == updater::RemotePhase::Error && !s.error.empty()) {
        out.set("error", s.error);
    }
    if (s.phase != updater::RemotePhase::Idle && !s.available.empty()) {
        out.set("available", s.available);
        if (!s.notes.empty()) out.set("notes", s.notes);
    }
}

void registerCommonRoutes(http::Server& srv, bool isDirect, HostState& state) {
    auto& test = state.test;
    auto& physicalModes = state.physicalModes;
    auto& web = state.web;
    auto& local = state.local;
    auto& available = state.available;
    auto& mutex = state.mutex;
    auto& net = state.net;
    auto& rtc = state.rtc;
    auto& transfer = state.transfer;
    auto& updaterMgr = state.updaterMgr;
    auto& sessions = state.sessions;
    auto& directCfg = state.directCfg;
    auto& directError = state.directError;
    auto& lastSessionError = state.lastSessionError;
    auto& lastSessionErrorAtMs = state.lastSessionErrorAtMs;
    auto& restorePending = state.restorePending;
    auto& idleSince = state.idleSince;
    auto ownerOf = [isDirect](const Req& r) { return isDirect ? directPeerIP(r) : peerIP(r); };
    auto writeLanList = [](MutJsonVal arr, const std::vector<LanInterface>& lans) {
        for (const auto& iface : lans) {
            auto row = arr.pushObj();
            row.set("mac", iface.mac)
               .set("ip", iface.ip)
               .set("broadcast", iface.broadcast)
               .set("subnet", iface.subnet);
        }
    };
    srv.Get("/api/device", [&, ownerOf, isDirect, writeLanList](const Req& r, Res& res){
        const std::string caller = ownerOf(r);
        bool viewing = false;
        if (!caller.empty()) {
            std::lock_guard lock(mutex);
            for (const auto& [sid, active] : sessions) {
                if (active.owner == caller) { viewing = true; break; }
            }
        }
        auto doc = MutJsonDoc::object();
        doc.root().set("service", "nx")
                  .set("name", deviceName())
                  .set("deviceType", deviceType())
                  .set("viewing", viewing);
        if (!isDirect) {
            writeLanList(doc.root().addArr("lan"), wol::activeLanInterfaces());
        }
        reply(res, doc);
    });
    auto buildStatusDoc = [&, isDirect](const Req& r) {
        auto doc = MutJsonDoc::object();
        auto payload = doc.root();
        const bool hostLocal = !isDirect && local(r) && r.get_header_value("X-RDev-Tunnel") != "1";
        auto outputs = available();
        const auto vddState = vdd::queryDriverState();
        const bool loginLaunch = launchAtLogin();
        const bool hasService = serviceInstalled();
        const auto childExit = hasService ? lastServiceChildExit() : ServiceChildExit{};
        const bool sessionLocked = isCurrentProcessSessionLocked();
        const auto localLans = wol::activeLanInterfaces();
        const auto cachedPeers =
            (!isDirect && !localLans.empty()) ? wol::loadCachedPeers() : decltype(wol::loadCachedPeers()){};
        const std::string skippedVer = hostLocal ? skippedUpdateVersion() : std::string{};
        const auto updateSnap = updaterMgr.snapshot();

        std::string netAuthority;
        std::string netError;
        std::string sessionErr;
        std::string sessionErrCode;
        std::string vddInstallErr;
        DirectConfig directCfgSnap;
        std::string directErrSnap;
        std::vector<TailnetPeer> peersSnap;
        struct SessionRow {
            std::string id;
            bool direct = false;
            SessionDiag diag;
            std::string peerId;
            std::string networkPath;
        };
        std::vector<SessionRow> sessionRows;
        {
            std::lock_guard lock(mutex);
            netAuthority = net.authority;
            netError = net.error;
            sessionRows.reserve(sessions.size());
            for (const auto& [sid, active] : sessions) {
                SessionRow row;
                row.id = sid;
                row.direct = active.direct;
                row.diag = active.session->diagnostics();
                recordSessionDiagLocked(state, row.diag);
                if (!active.direct) {
                    auto info = lookupPeerNetworkInfo(net.peers, active.owner);
                    row.peerId = std::move(info.peerId);
                    row.networkPath = std::move(info.networkPath);
                }
                sessionRows.push_back(std::move(row));
            }
            if (state.lastSessionErrorCode == "session-locked" && !sessionLocked) {
                state.lastSessionErrorCode.clear();
            }
            sessionErr = lastSessionError;
            sessionErrCode = state.lastSessionErrorCode;
            if (vddState != vdd::DriverState::NotInstalled) {
                state.lastVddInstallError.clear();
            } else {
                vddInstallErr = state.lastVddInstallError;
            }
            directCfgSnap = directCfg;
            directErrSnap = directError;
            if (!cachedPeers.empty()) {
                peersSnap = net.peers;
            }
        }

        payload.set("name", deviceName())
               .set("platform", "windows")
               .set("deviceType", deviceType())
               .set("url", netAuthority.empty() ? std::string() : "https://" + netAuthority)
               .set("screenRecording", !outputs.empty())
               .set("accessibility", true);
        auto codecs = payload.addArr("codecs");
        if (rtc.hevcSupported()) codecs.push("H265");
        codecs.push("H264");
        payload.set("sameDevice", hostLocal && !test)
               .set("localSettings", hostLocal);
        auto screens = payload.addArr("displays");
        for (auto& d : outputs) {
            auto row = screens.pushObj();
            if (physicalModes) { modes::writeRow(row, d); continue; }
            int w = d.bounds.right - d.bounds.left, h = d.bounds.bottom - d.bounds.top;
            row.set("id", d.id).set("name", d.id)
               .set("width", MulDiv(w, 96, d.dpi)).set("height", MulDiv(h, 96, d.dpi))
               .set("pixelWidth", w).set("pixelHeight", h)
               .set("refreshRate", d.refreshRate).set("primary", d.primary).set("isVirtual", false)
               .set("gpu", d.gpu).set("hdr", d.hdr);
        }
        payload.set("connections", static_cast<uint64_t>(sessionRows.size()))
               .set("networkError", netError)
               .set("launchAtLogin", loginLaunch)
               .set("remoteUnlock", hasService)
               .set("displayModes", physicalModes)
               .set("virtualDisplays", physicalModes)
               .set("virtualDisplayDriverInstalled", vddState != vdd::DriverState::NotInstalled)
               .set("virtualDisplayDriverDisabled", vddState == vdd::DriverState::Disabled);
        auto sessArr = payload.addArr("sessions");
        for (const auto& row : sessionRows) {
            const auto& d = row.diag;
            auto item = sessArr.pushObj();
            item.set("id", row.id)
                .set("direct", row.direct)
                .set("connectionState", d.connectionState)
                .set("iceState", d.iceState)
                .set("width", d.width)
                .set("height", d.height)
                .set("fps", d.fps)
                .set("framesEncoded", d.framesEncoded);
            if (!d.encoder.empty()) item.set("encoder", d.encoder);
            if (!d.capture.empty()) item.set("capture", d.capture);
            if (!d.colorConvert.empty()) item.set("colorConvert", d.colorConvert);
            if (!row.peerId.empty()) item.set("peerId", row.peerId);
            if (!row.networkPath.empty()) item.set("networkPath", row.networkPath);
        }
        if (!sessionErr.empty()) {
            payload.set("lastSessionError", sessionErr);
        }
        if (!sessionErrCode.empty()) {
            payload.set("lastSessionErrorCode", sessionErrCode);
        }
        if (!vddInstallErr.empty()) {
            payload.set("lastVddInstallError", vddInstallErr);
        }
        if (hasService) {
            if (childExit.hasExitCode) payload.set("lastServiceChildExitCode", static_cast<uint64_t>(childExit.exitCode));
            if (!childExit.at.empty()) payload.set("lastServiceChildExitAt", childExit.at);
        }
        writeUpdateStatus(payload.addObj("update"), updateSnap);
        writeDirectStatus(payload.addObj("direct"), directCfgSnap, directErrSnap, hostLocal);
        writeLanList(payload.addArr("lan"), localLans);
        if (!cachedPeers.empty()) {
            struct WakeableRow {
                std::string id, name, deviceType, mac, broadcast, subnet, lastSeen;
            };
            std::vector<WakeableRow> wakeable;
            for (const auto& entry : cachedPeers) {
                bool isOnline = false;
                std::string lastSeen;
                for (const auto& p : peersSnap) {
                    if (p.id == entry.id || (!entry.dns.empty() && p.dns == entry.dns)) {
                        if (p.online) {
                            isOnline = true;
                        } else {
                            lastSeen = p.lastSeen;
                        }
                        break;
                    }
                }
                if (isOnline) continue;
                for (const auto& iface : entry.lan) {
                    if (wol::matchesSubnet(localLans, iface.subnet, iface.ip)) {
                        wakeable.push_back({entry.id, entry.name, entry.deviceType, iface.mac, iface.broadcast, iface.subnet, std::move(lastSeen)});
                        break;
                    }
                }
            }
            if (!wakeable.empty()) {
                tv::insertionSort(wakeable.begin(), wakeable.end(), [](const WakeableRow& a, const WakeableRow& b) {
                    return a.name < b.name;
                });
                auto arr = payload.addArr("wakeablePeers");
                for (const auto& w : wakeable) {
                    auto row = arr.pushObj();
                    row.set("id", w.id)
                       .set("name", w.name)
                       .set("mac", w.mac)
                       .set("broadcast", w.broadcast)
                       .set("subnet", w.subnet);
                    if (!w.deviceType.empty()) row.set("deviceType", w.deviceType);
                    if (!w.lastSeen.empty() && w.lastSeen.rfind("0001-", 0) != 0) row.set("lastSeen", w.lastSeen);
                }
            }
        }
        if (hostLocal) {
            payload.set("skippedUpdateVersion", skippedVer);
        }
        return doc;
    };
    srv.Get("/api/status", [buildStatusDoc](const Req& r, Res& res){
        auto doc = buildStatusDoc(r);
        reply(res, doc);
    });
    srv.Get("/api/webrtc-config", [](const Req&, Res& res) {
        std::string raw = "{\"iceServers\":[]}";
        const char* ices = std::getenv("TAILREMOTE_ICE_SERVERS");
        if (ices && ices[0] == '[') {
            raw = std::string("{\"iceServers\":") + ices + "}";
        } else {
            const char* turn = std::getenv("TAILREMOTE_TURN_URL");
            const char* user = std::getenv("TAILREMOTE_TURN_USERNAME");
            const char* cred = std::getenv("TAILREMOTE_TURN_CREDENTIAL");
            if (turn && turn[0]) {
                raw = std::string("{\"iceServers\":[{\"urls\":[\"") + turn +
                      "\"],\"username\":\"" + (user ? user : "") +
                      "\",\"credential\":\"" + (cred ? cred : "") + "\"}]}";
            }
        }
        const char* policy = std::getenv("TAILREMOTE_ICE_TRANSPORT_POLICY");
        if (policy && std::string(policy) == "relay" && raw.size() > 1 && raw.back() == '}') {
            raw.pop_back();
            raw += ",\"iceTransportPolicy\":\"relay\"}";
        }
        reply(res, MutJsonDoc::parseObjectOrEmpty(raw));
    });
    srv.Post("/api/wake", [&, isDirect](const Req& r, Res& res) {
        if (isDirect) return replyError(res, "Tailnet access required.", 403);
        auto bodyDoc = parseBody(r.body);
        if (!bodyDoc || !bodyDoc.root().isObject()) {
            return replyError(res, "Invalid JSON body.", 400);
        }
        auto body = bodyDoc.root();
        const bool hostLocal = local(r);
        const std::string peerQuery = hostLocal ? body.str("peer") : std::string();
        if (!peerQuery.empty()) {
            auto cached = wol::findCachedPeer(peerQuery);
            auto targetInterfaces = wol::resolveInterfaces(peerQuery, cached ? &*cached : nullptr);
            if (!targetInterfaces.empty()) {
                std::vector<TailnetPeer> peersSnap;
                {
                    std::lock_guard lock(mutex);
                    peersSnap = net.peers;
                }
                const auto localLans = wol::activeLanInterfaces();
                bool hasLocalMatch = false;
                for (const auto& iface : targetInterfaces) {
                    if (wol::matchesSubnet(localLans, iface.subnet, iface.ip)) {
                        hasLocalMatch = true;
                        break;
                    }
                }
                std::vector<TailnetPeer> onlinePeers;
                if (!hasLocalMatch) {
                    onlinePeers = availableDesktops(peersSnap);
                }
                auto wr = wol::wakeInterfaces(targetInterfaces, {}, onlinePeers, deviceName());
                if (!wr.ok) return replyError(res, wr.error, wr.httpStatus);
                auto out = MutJsonDoc::object();
                out.root().set("ok", true).set("mac", wr.mac).set("via", wr.via).set("relayed", wr.relayed);
                reply(res, out);
                return;
            }
            auto rawMac = wol::normalizeMac(peerQuery);
            if (!rawMac) {
                return replyError(res, "No cached MAC address found for '" + peerQuery + "'.", 404);
            }
            std::string err;
            int status = 500;
            if (!wol::sendMagicPacket(*rawMac, {}, &err, &status)) {
                return replyError(res, err.empty() ? "Could not send Wake-on-LAN packet." : err, status);
            }
            auto out = MutJsonDoc::object();
            out.root().set("ok", true).set("mac", *rawMac).set("via", deviceName()).set("relayed", false);
            reply(res, out);
            return;
        }
        auto mac = wol::normalizeMac(body.str("mac"));
        if (!mac) {
            return replyError(res, "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.", 400);
        }
        const std::string broadcast = body.str("broadcast");
        std::string err;
        int status = 500;
        if (!wol::sendMagicPacket(*mac, broadcast, &err, &status)) {
            return replyError(res, err.empty() ? "Could not send Wake-on-LAN packet." : err, status);
        }
        auto out = MutJsonDoc::object();
        out.root().set("ok", true).set("mac", *mac).set("via", deviceName()).set("relayed", false);
        reply(res, out);
    });
    srv.Post("/api/update/check", [&, isDirect](const Req& r, Res& res) {
        if (isDirect || !local(r)) return replyError(res, "Local access required.", 403);
        bool manual = true;
        if (!r.body.empty()) {
            auto bodyDoc = JsonDoc::parse(r.body);
            if (bodyDoc.root().isObject()) manual = bodyDoc.root().boolean("manual", true);
        }
        auto check = updaterMgr.checkNow(resolvedLanguage(), manual, skippedUpdateVersion());
        auto doc = MutJsonDoc::object();
        doc.root().set("ok", check.ok)
                  .set("updateAvailable", check.updateAvailable)
                  .set("currentVersion", check.currentVersion)
                  .set("error", check.error);
        writeUpdateStatus(doc.root().addObj("update"), updaterMgr.snapshot());
        reply(res, doc);
    });
    srv.Post("/api/update/install", [&, isDirect](const Req& r, Res& res) {
        const bool hostLocal = !isDirect && local(r);
        bool relaunchPanel = false;
        unsigned long panelPid = 0;
        std::string manualLang;
        if (hostLocal && !r.body.empty()) {
            auto bodyDoc = JsonDoc::parse(r.body);
            auto body = bodyDoc.root();
            if (body.isObject()) {
                relaunchPanel = body.boolean("relaunchPanel", false);
                int64_t pidVal = body.i64("panelPid", 0);
                if (pidVal > 0) panelPid = static_cast<unsigned long>(pidVal);
                if (body.boolean("manual", false)) manualLang = resolvedLanguage();
            }
        }
        if (!updaterMgr.installAvailable(relaunchPanel, panelPid, manualLang)) {
            return replyError(res, "No update available.", 409);
        }
        auto doc = MutJsonDoc::object();
        writeUpdateStatus(doc.root().addObj("update"), updaterMgr.snapshot());
        reply(res, doc);
    });
    auto displayModeRoute = [&, ownerOf](const Req& r, Res& res) {
        if (!physicalModes) return replyError(res, "Physical display modes unavailable", 404);
        const std::string reqId = r.segment;
        auto findDisplay = [&](std::vector<Display>& list) {
            if (reqId == "virtual")
                return std::find_if(list.begin(), list.end(), [](const auto& d){ return vdd::isVirtualOutput(d.name); });
            return std::find_if(list.begin(), list.end(), [&](const auto& d){ return d.id == reqId; });
        };
        if (r.method == "GET" || r.method == "HEAD") {
            auto list = available();
            auto d = findDisplay(list);
            if (d == list.end()) return replyError(res, "Display unavailable", 404);
            auto doc = MutJsonDoc::array();
            std::string choiceErr;
            if (!modes::writeChoices(doc.root(), *d, &choiceErr)) {
                return replyError(res, choiceErr.empty() ? "Display is no longer available" : choiceErr, 400);
            }
            return reply(res, doc);
        }
        auto bodyDoc = parseBody(r.body);
        if (!bodyDoc) return replyError(res, "Invalid JSON body", 400);
        auto body = bodyDoc.root();
        if (!body.isObject()) return replyError(res, "Expected a mode request", 400);

        std::unique_lock modeLock(state.displayModeMutex);
        auto list = available();
        auto d = findDisplay(list);
        if (d == list.end()) return replyError(res, "Display unavailable", 404);
        const bool isVirt = vdd::isVirtualOutput(d->name);
        bool ok = false;
        if (body.boolean("restore", false)) {
            ok = isVirt ? true : modes::restore(*d);
        } else {
            auto dimension = [&](const char* field, int& outVal) -> bool {
                auto v = body[field];
                if (!v.isInt() || v.i64() < 1 || v.i64() > 32768) return false;
                outVal = v.i32();
                return true;
            };
            int reqW = 0, reqH = 0;
            if (!dimension("width", reqW) || !dimension("height", reqH))
                return replyError(res, "Invalid display dimensions", 400);
            bool hiDPI = body.boolean("hiDPI", false);
            if (isVirt) {
                std::string vErr;
                ok = vdd::setVirtualDisplay(reqW, reqH, hiDPI, vErr);
                if (!ok) return replyError(res, vErr.empty() ? "Could not update virtual display mode." : vErr, 422);
            } else {
                int scale = hiDPI ? 2 : 1;
                std::string modeErr;
                ok = modes::change(*d, reqW * scale, reqH * scale, &modeErr);
                if (!ok && !modeErr.empty()) return replyError(res, modeErr, 400);
            }
        }
        if (!ok) return replyError(res, "This monitor does not support that resolution at a compatible refresh rate.", 422);
        const std::string beforeId = d->id;
        auto before = list;
        list = available();
        d = findDisplay(list);
        if (d == list.end()) {
            {
                std::lock_guard lock(mutex);
                restorePending = true;
                idleSince.reset();
            }
            return replyError(res, "Display disconnected", 404);
        }
        const auto initiator = body.str("sessionID");
        const auto reqOwner = ownerOf(r);
        std::vector<std::shared_ptr<Session>> toNotify;
        std::shared_ptr<Session> initiatorToSwitch;
        std::string expectedDisplayId;
        Display switchedDisplay{};
        auto responseDoc = MutJsonDoc::object();
        {
            std::lock_guard lock(mutex);
            restorePending = true;
            idleSince.reset();
            for (const auto& [key, active] : sessions) {
                const auto activeDisplayId = active.session->currentDisplayId();
                auto matches = [&](auto& disp){ return disp.id == activeDisplayId; };
                auto old = std::find_if(before.begin(), before.end(), matches);
                if (key == initiator && active.owner == reqOwner &&
                    (activeDisplayId == d->id || activeDisplayId == beforeId)) {
                    const bool idChanged = activeDisplayId != d->id;
                    if (idChanged || old == before.end() ||
                        !EqualRect(&old->bounds, &d->bounds) || old->refreshRate != d->refreshRate) {
                        initiatorToSwitch = active.session;
                        expectedDisplayId = activeDisplayId;
                        switchedDisplay = *d;
                    }
                    continue;
                }
                auto next = std::find_if(list.begin(), list.end(), matches);
                if (old != before.end() && next != list.end() && !EqualRect(&old->bounds, &next->bounds))
                    toNotify.push_back(active.session);
            }
        }
        modes::writeRow(responseDoc.root(), *d);
        modeLock.unlock();
        if (initiatorToSwitch &&
            !initiatorToSwitch->switchDisplay(switchedDisplay, std::nullopt, std::nullopt,
                                              std::nullopt, expectedDisplayId)) {
            responseDoc.root().set("reconnectRequired", true);
        }
        for (const auto& s : toNotify) s->displayChanged();
        reply(res, responseDoc);
    };
    srv.Post("/api/displays", [&](const Req& r, Res& res) {
        if (!physicalModes) return replyError(res, "Virtual displays unavailable", 404);
        auto bodyDoc = parseBody(r.body);
        if (!bodyDoc) return replyError(res, "Invalid JSON body", 400);
        auto body = bodyDoc.root();
        if (!body.isObject()) return replyError(res, "Expected a virtual display request", 400);
        auto dim = [&](const char* field, int fallback, int& outVal) -> bool {
            auto v = body[field];
            if (v.isNull()) { outVal = fallback; return true; }
            if (!v.isInt() || v.i64() < 640 || v.i64() > 32768) return false;
            outVal = v.i32();
            return true;
        };
        int reqW = 1920, reqH = 1080;
        if (!dim("width", 1920, reqW) || !dim("height", 1080, reqH))
            return replyError(res, "Invalid display dimensions", 400);
        bool hiDPI = body.boolean("hiDPI", false);
        std::unique_lock modeLock(state.displayModeMutex);
        if (!vdd::isDriverInstalled()) {
            if (vdd::isProcessElevated()) {
                int pxW = std::clamp(reqW * (hiDPI ? 2 : 1), 640, 5120) & ~1;
                int pxH = std::clamp(reqH * (hiDPI ? 2 : 1), 480, 2880) & ~1;
                auto inst = vdd::downloadAndInstallDriverSilent(pxW, pxH, true);
                if (!inst.ok) {
                    {
                        std::lock_guard lock(mutex);
                        state.lastVddInstallError = inst.detail.empty() ? inst.error : inst.detail;
                    }
                    return replyError(res, inst.error.empty() ? "Could not install Virtual Display Driver." : inst.error, 500);
                }
                {
                    std::lock_guard lock(mutex);
                    state.lastVddInstallError.clear();
                }
                auto list = available();
                auto d = std::find_if(list.begin(), list.end(), [](const auto& item){ return vdd::isVirtualOutput(item.name); });
                if (d != list.end() &&
                    (d->bounds.right - d->bounds.left) == pxW &&
                    (d->bounds.bottom - d->bounds.top) == pxH) {
                    auto outDoc = MutJsonDoc::object();
                    modes::writeRow(outDoc.root(), *d);
                    modeLock.unlock();
                    return reply(res, outDoc);
                }
            } else {
                auto outDoc = MutJsonDoc::object();
                outDoc.root().set("error", "Virtual Display Driver is not installed. Click Add Virtual Display in the NX panel on Windows to install it in one click.")
                             .set("code", "vdd-not-installed");
                return reply(res, outDoc, 412);
            }
        }
        std::string err;
        if (!vdd::setVirtualDisplay(reqW, reqH, hiDPI, err)) {
            return replyError(res, err.empty() ? "Could not create virtual display." : err, 500);
        }
        auto list = available();
        auto d = std::find_if(list.begin(), list.end(), [](const auto& item){ return vdd::isVirtualOutput(item.name); });
        if (d == list.end()) return replyError(res, "The virtual display is unavailable.", 500);
        auto outDoc = MutJsonDoc::object();
        modes::writeRow(outDoc.root(), *d);
        modeLock.unlock();
        reply(res, outDoc);
    });
    srv.Delete("/api/displays/{id}", [&](const Req& r, Res& res) {
        if (!physicalModes) return replyError(res, "Virtual displays unavailable", 404);
        const std::string reqId = r.segment;
        std::vector<std::shared_ptr<Session>> ended;
        {
            std::unique_lock modeLock(state.displayModeMutex);
            auto list = available();
            auto d = (reqId == "virtual")
                ? std::find_if(list.begin(), list.end(), [](const auto& item){ return vdd::isVirtualOutput(item.name); })
                : std::find_if(list.begin(), list.end(), [&](const auto& item){ return item.id == reqId && vdd::isVirtualOutput(item.name); });
            if (d == list.end()) return replyError(res, "Virtual display not found.", 404);
            const std::string removedId = d->id;
            std::string err;
            if (!vdd::removeVirtualDisplay(err))
                return replyError(res, err.empty() ? "Could not remove virtual display." : err, 500);
            {
                std::lock_guard lock(mutex);
                for (auto it = sessions.begin(); it != sessions.end(); ) {
                    if (it->second.session->currentDisplayId() == removedId) {
                        ended.push_back(std::move(it->second.session));
                        it = sessions.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
        }
        for (const auto& s : ended) s->displayChanged();
        replyEmpty(res);
    });
    srv.Get("/api/displays/{id}/modes",displayModeRoute);
    srv.Post("/api/displays/{id}/mode",displayModeRoute);
    registerSessionRoutes(srv, isDirect, state);
    srv.Get("/icon-180.png", [web](const Req&, Res& res){
        if (res.file(fs::join(web, L"icon-180.png"), "image/png")) return;
        auto png = cachedAppleTouchIconPng();
        if (png.empty()) { res.status = 404; return; }
        res.set_content(std::move(png), "image/png");
        res.set_header("Cache-Control", "public, max-age=86400");
    });
    auto serveIndexHtml = [&, web, isDirect, buildStatusDoc](const Req& r, Res& res) {
        bool allowInline = !isDirect;
        if (isDirect) {
            std::string tok;
            { std::lock_guard lock(mutex); tok = directCfg.token; }
            auto sc = res.headers.find("Set-Cookie");
            bool bootstrapped = (sc != res.headers.end() && sc->second.find("Max-Age=0") == std::string::npos);
            allowInline = bootstrapped || isDirectCookieValid(r, tok);
        }
        if (allowInline && r.method == "GET") {
            std::string html = readSmallFile(fs::join(web, L"index.html"));
            auto pos = html.find("<script");
            if (!html.empty() && pos != std::string::npos) {
                auto statusDoc = buildStatusDoc(r);
                std::string safeJson = escapeInlineJson(statusDoc.dump());
                html.insert(pos, "<script>window.__trInitialStatus=" + safeJson + ";</script>");
                res.set_header("Cache-Control", "no-store");
                res.set_content(std::move(html), "text/html; charset=utf-8");
                return;
            }
        }
        if (!res.file(fs::join(web, L"index.html"), "text/html; charset=utf-8")) res.status = 404;
    };
    srv.Get("/", serveIndexHtml);
    srv.Get("/index.html", serveIndexHtml);
    srv.Get("/display/{id}", serveIndexHtml);
    srv.mount(web);
}
} // namespace tv::host_detail
