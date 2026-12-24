#include "rtc/Session.h"
#include <winsock2.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            std::abort();                                                                          \
        }                                                                                          \
    } while (0)

namespace tv {

struct SessionBitrateTestAccess {
    static void startVideo(Session& s) {
        s.rateConfigured_ = true;
        s.startVideoLocked(VideoCodec::H264, H264Profile::Baseline, CaptureFitPolicy{});
    }
    static void onTargetBitrate(Session& s, uint32_t bps) {
        Session::onTargetBitrateCb(&s, bps);
    }
    static int videoTarget(Session& s) {
        std::lock_guard lock(s.videoMutex_);
        CHECK(s.video_ != nullptr);
        return s.video_->targetBitrate();
    }
    static int lastTarget(Session& s) {
        std::lock_guard lock(s.videoMutex_);
        return s.lastTargetBitrate_;
    }
    static int maxLimit(Session& s) {
        std::lock_guard lock(s.videoMutex_);
        return s.maxBitrateLimit_;
    }
    static void onDataChannelMessage(Session& s, const uint8_t* data, size_t len) {
        Session::onDataChannelMessageCb(&s, data, len);
    }
    static void onDisconnected(Session& s) {
        Session::onDisconnectedCb(&s);
    }
};

} // namespace tv

namespace {

tv::Display makeTestDisplay() {
    tv::Display d{};
    d.id = "test-display";
    d.name = L"Test Display";
    d.bounds = RECT{0, 0, 1920, 1080};
    return d;
}

} // namespace

int main() {
    WSADATA wsa{};
    const int wsaRc = WSAStartup(MAKEWORD(2, 2), &wsa);
    CHECK(wsaRc == 0);

    tv::Rtc rtc;

    // 1. Concurrent BWE callbacks and stream reconfigurations stay consistent.
    {
        tv::Session s(rtc, makeTestDisplay(), 60, 25000000);
        CHECK(s.valid());
        tv::SessionBitrateTestAccess::startVideo(s);

        std::atomic<bool> start{false};
        std::thread bweThread([&] {
            while (!start.load(std::memory_order_acquire)) {}
            for (int i = 0; i < 4000; ++i) {
                const uint32_t bps = 500000u + static_cast<uint32_t>((i * 7919) % 39500000);
                tv::SessionBitrateTestAccess::onTargetBitrate(s, bps);
            }
        });
        std::thread cfgThread([&] {
            while (!start.load(std::memory_order_acquire)) {}
            for (int i = 0; i < 4000; ++i) {
                const int fps = (i % 3 == 0) ? 30 : ((i % 3 == 1) ? 60 : 120);
                const int cap = 1000000 + ((i * 104729) % 49000000);
                const bool ok = s.updateStream(fps, cap);
                CHECK(ok);
            }
        });
        start.store(true, std::memory_order_release);
        bweThread.join();
        cfgThread.join();

        const int target = tv::SessionBitrateTestAccess::videoTarget(s);
        const int last = tv::SessionBitrateTestAccess::lastTarget(s);
        const int limit = tv::SessionBitrateTestAccess::maxLimit(s);
        CHECK(target == last);
        CHECK(target >= 300000 && target <= limit);
    }

    // 2. Disconnect releases held keys and mouse buttons immediately and ignores subsequent input.
    {
        struct Sink {
            std::mutex m;
            std::vector<INPUT> events;
            static void cb(void* ctx, UINT count, const INPUT* ev) {
                auto* self = static_cast<Sink*>(ctx);
                std::lock_guard lock(self->m);
                for (UINT i = 0; i < count; ++i) self->events.push_back(ev[i]);
            }
        } sink;
        {
            tv::Session s(rtc, makeTestDisplay(), 60, 25000000, false, &Sink::cb, &sink);
            CHECK(s.valid());
            const uint8_t keyDown[] = {0x05u, 0u, 0u, 4u, 'K', 'e', 'y', 'A'};
            const uint8_t btnDown[] = {0x02u, 0u, 0u, 0x00u, 0x80u, 0x00u, 0x80u, 0u, 0u, 0u, 0u};
            tv::SessionBitrateTestAccess::onDataChannelMessage(s, keyDown, sizeof(keyDown));
            tv::SessionBitrateTestAccess::onDataChannelMessage(s, btnDown, sizeof(btnDown));
            {
                std::lock_guard lock(sink.m);
                sink.events.clear();
            }
            tv::SessionBitrateTestAccess::onDisconnected(s);
            bool sawKeyUp = false, sawBtnUp = false;
            {
                std::lock_guard lock(sink.m);
                for (const auto& ev : sink.events) {
                    if (ev.type == INPUT_KEYBOARD && (ev.ki.dwFlags & KEYEVENTF_KEYUP)) sawKeyUp = true;
                    if (ev.type == INPUT_MOUSE && (ev.mi.dwFlags & MOUSEEVENTF_LEFTUP)) sawBtnUp = true;
                }
                sink.events.clear();
            }
            CHECK(sawKeyUp && sawBtnUp);
            tv::SessionBitrateTestAccess::onDataChannelMessage(s, keyDown, sizeof(keyDown));
            {
                std::lock_guard lock(sink.m);
                CHECK(sink.events.empty());
            }
        }
        // Destruction emits no duplicate releases.
        std::lock_guard lock(sink.m);
        CHECK(sink.events.empty());
    }

    WSACleanup();
    std::printf("test_session_bitrate: all tests passed\n");
    return 0;
}
