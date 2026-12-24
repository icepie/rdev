#include "HttpClient.h"
#include "SmallContainers.h"
#include "Tailnet.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <thread>
namespace tv {
namespace {
const tv::http::Session& sharedSession() {
    static const tv::http::Session session(true, 1500, 1500, 2000, 2000);
    return session;
}
bool validDns(const std::string& dns) {
    return !dns.empty() &&
           dns.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == std::string::npos;
}
JsonDoc requestOnConnection(const tv::http::Connection& connect, const std::wstring& host, const wchar_t* path, bool post) {
    auto origin = L"Origin: https://" + host + L":7443\r\n";
    tv::http::RequestOptions opts;
    opts.method = post ? L"POST" : L"GET";
    opts.path = path;
    opts.headers = post ? origin.c_str() : nullptr;
    opts.secure = true;
    opts.maxBytes = 32768;
    auto resp = connect.send(opts);
    if (!resp.transportOk || resp.truncated || resp.status != 200) return {};
    return JsonDoc::parse(resp.body);
}
JsonDoc request(const std::string& dns, const wchar_t* path, bool post) {
    if (!validDns(dns)) return {};
    const auto& session = sharedSession();
    if (!session) return {};
    std::wstring name(dns.begin(), dns.end());
    auto connect = session.connect(name.c_str(), 7443);
    if (!connect) return {};
    return requestOnConnection(connect, name, path, post);
}
bool isDesktopOs(const std::string& os) {
    std::string low;
    low.reserve(os.size());
    for (unsigned char c : os) low.push_back(static_cast<char>(std::tolower(c)));
    return low == "macos" || low == "windows" || low == "linux";
}
void sortPeersByName(std::vector<TailnetPeer>& list) {
    auto lessIgnoreCase = [](const std::string& a, const std::string& b) {
        const size_t n = std::min(a.size(), b.size());
        for (size_t i = 0; i < n; ++i) {
            unsigned char ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a[i])));
            unsigned char cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b[i])));
            if (ca != cb) return ca < cb;
        }
        return a.size() < b.size();
    };
    insertionSort(list.begin(), list.end(), [&](const TailnetPeer& a, const TailnetPeer& b) {
        if (a.available != b.available) return a.available;
        if (lessIgnoreCase(a.name, b.name)) return true;
        if (lessIgnoreCase(b.name, a.name)) return false;
        return a.dns < b.dns;
    });
}
}
std::vector<TailnetPeer> availableDesktops(
    const std::vector<TailnetPeer>& peers,
    std::function<void(const std::vector<TailnetPeer>&)> onPartial) {
    std::vector<TailnetPeer> desktopPeers;
    desktopPeers.reserve(peers.size());
    for (const auto& p : peers) {
        if (p.online && isDesktopOs(p.os) && validDns(p.dns)) {
            desktopPeers.push_back(p);
        }
    }

    const bool streaming = static_cast<bool>(onPartial);
    auto probePeer = [streaming](const TailnetPeer& peer) -> std::optional<TailnetPeer> {
        const auto& session = sharedSession();
        if (!session) return std::nullopt;
        std::wstring name(peer.dns.begin(), peer.dns.end());
        auto connect = session.connect(name.c_str(), 7443);
        if (!connect) return std::nullopt;
        const auto started = std::chrono::steady_clock::now();
        auto response = requestOnConnection(connect, name, L"/api/device", false);
        if (response.isObject() && response.root().str("service") == "tailremote") {
            double elapsedMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started).count();
            bool viewing = response.root().boolean("viewing", false);
            // On background refreshes, take a warm 1-RTT sample if the first probe paid cold TCP + TLS cost.
            if (elapsedMs > 100.0 && !streaming) {
                const auto warmStarted = std::chrono::steady_clock::now();
                auto warm = requestOnConnection(connect, name, L"/api/device", false);
                if (warm.isObject() && warm.root().str("service") == "tailremote") {
                    elapsedMs = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - warmStarted).count();
                    viewing = warm.root().boolean("viewing", viewing);
                }
            }
            TailnetPeer out;
            out.id = peer.id.empty() ? peer.dns : peer.id;
            const std::string rawName = response.root().str("name");
            out.hostName = rawName.empty() ? peer.hostName : rawName;
            out.name = resolvePeerDisplayName(rawName, peer.dns, peer.hostName);
            out.dns = peer.dns;
            out.os = peer.os;
            out.url = "https://" + peer.dns + ":7443";
            out.deviceType = response.root().str("deviceType", "laptop") == "desktop" ? "desktop" : "laptop";
            out.available = true;
            out.viewing = viewing;
            out.latencyMs = std::max(1, static_cast<int>(std::lround(elapsedMs)));
            out.networkPath = peer.activeNetworkPath();
            response.root()["lan"].forEachArray([&](JsonVal item) {
                if (!item.isObject()) return;
                auto mac = wol::normalizeMac(item.str("mac"));
                std::string ip = item.str("ip");
                std::string bcast = item.str("broadcast");
                std::string sub = item.str("subnet");
                uint32_t dummy = 0;
                if (!mac || !wol::parseIPv4(ip, dummy) || !wol::isValidBroadcastIPv4(bcast)) return;
                out.lan.push_back(LanInterface{"", *mac, std::move(ip), std::move(bcast), std::move(sub)});
            });
            return out;
        }
        return std::nullopt;
    };

    std::vector<TailnetPeer> found;
    std::mutex foundMutex;
    constexpr size_t kBatch = 16;
    for (size_t base = 0; base < desktopPeers.size(); base += kBatch) {
        const size_t count = std::min(kBatch, desktopPeers.size() - base);
        std::vector<std::thread> workers;
        workers.reserve(count);
        struct JoinGuard {
            std::vector<std::thread>& threads;
            ~JoinGuard() {
                for (auto& w : threads) {
                    if (w.joinable()) w.join();
                }
            }
        } joinGuard{workers};
        for (size_t i = 0; i < count; ++i) {
            const TailnetPeer& peer = desktopPeers[base + i];
            workers.emplace_back([&probePeer, &found, &foundMutex, &onPartial, peer]() {
                if (auto item = probePeer(peer)) {
                    std::vector<TailnetPeer> snapshot;
                    {
                        std::lock_guard lock(foundMutex);
                        found.push_back(std::move(*item));
                        sortPeersByName(found);
                        if (onPartial) snapshot = found;
                    }
                    if (onPartial && !snapshot.empty()) {
                        onPartial(snapshot);
                    }
                }
            });
        }
        for (auto& w : workers) {
            if (w.joinable()) w.join();
        }
    }
    // Re-read Tailscale status once after probing so Active/CurAddr/Relay reflect the fresh traffic.
    if (!found.empty()) {
        auto latestRes = readTailnet();
        if (latestRes.ok()) {
            FlatMap<std::string, std::string> pathById, pathByDns;
            for (const auto& node : latestRes.net.peers) {
                auto path = node.activeNetworkPath();
                if (path.empty()) continue;
                if (!node.id.empty()) pathById[node.id] = path;
                if (!node.dns.empty()) pathByDns[node.dns] = path;
            }
            for (auto& p : found) {
                if (auto it = pathById.find(p.id); it != pathById.end()) {
                    p.networkPath = it->second;
                } else if (auto it2 = pathByDns.find(p.dns); it2 != pathByDns.end()) {
                    p.networkPath = it2->second;
                }
            }
        }
        wol::cacheOnlinePeers(found);
    }

    // Merge offline desktop peers that have a cached WoL MAC so the UI can wake them.
    auto cached = wol::loadCachedPeers();
    if (!cached.empty()) {
        std::vector<std::string> onlineKeys;
        onlineKeys.reserve(found.size() * 2);
        for (const auto& p : found) {
            if (!p.id.empty()) onlineKeys.push_back(p.id);
            if (!p.dns.empty()) onlineKeys.push_back(p.dns);
        }
        for (const auto& c : cached) {
            if (c.lan.empty()) continue;
            if ((!c.id.empty() && containsValue(onlineKeys, c.id)) ||
                (!c.dns.empty() && containsValue(onlineKeys, c.dns))) {
                continue;
            }
            TailnetPeer offline;
            offline.id = c.id.empty() ? c.dns : c.id;
            std::string matchedDns = c.dns;
            std::string matchedHostName;
            for (const auto& p : peers) {
                if ((!c.id.empty() && p.id == c.id) || (!c.dns.empty() && p.dns == c.dns)) {
                    offline.lastSeen = p.lastSeen;
                    if (!p.dns.empty()) matchedDns = p.dns;
                    matchedHostName = p.hostName;
                    break;
                }
            }
            offline.hostName = !c.hostName.empty() ? c.hostName : matchedHostName;
            const std::string& rawHost = !c.hostName.empty()
                ? c.hostName
                : (matchedDns.empty() && matchedHostName.empty() ? c.name : std::string{});
            offline.name = resolvePeerDisplayName(rawHost, matchedDns, matchedHostName);
            offline.dns = matchedDns;
            offline.url = matchedDns.empty() ? std::string() : ("https://" + matchedDns + ":7443");
            offline.deviceType = c.deviceType.empty() ? "laptop" : c.deviceType;
            offline.online = false;
            offline.available = false;
            offline.lan = c.lan;
            found.push_back(std::move(offline));
        }
    }
    sortPeersByName(found);
    return found;
}
bool reverseActive(const std::string& dns,bool switchDirection) {
    auto result=request(dns,L"/api/control-state",switchDirection);
    return result.isObject() && result.root().boolean("viewing",false);
}
}
