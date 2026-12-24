#pragma once

#include <d3d11.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace tv {
void runWgcTrayBridgeServer(const std::atomic_bool& quitting);
enum class BridgeResult { Frame, Timeout, Recreate, Disconnected };
enum class BridgeConnectStatus { Connected, Transient, Unsupported };

class WgcBridgeClient {
public:
    static uint32_t probeServerPid();
    static std::unique_ptr<WgcBridgeClient> connect(ID3D11Device* device, LUID adapter,
        const std::wstring& displayName, UINT width, UINT height, bool showCursor,
        bool hdr = false, BridgeConnectStatus* statusOut = nullptr);
    ~WgcBridgeClient();
    BridgeResult read(unsigned timeout, bool showCursor, const std::function<bool(ID3D11Texture2D*)>& convert);
private:
    struct State;
    explicit WgcBridgeClient(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};
}
