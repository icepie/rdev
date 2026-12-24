#include "Session.h"
#include "media/TimerResolution.h"
#include "Service.h"
#include "TailHTTP.h"
#include <objbase.h>
#include <algorithm>
#include <cctype>
#include <string_view>

namespace tv {
namespace {
constexpr int kMinBitrateBps = 300000;
constexpr int kDefaultBweStartBps = 4000000;

std::string toUpperAscii(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
} // namespace

Rtc::Rtc() = default;

Rtc::~Rtc() {
    if (probeThread_.joinable()) probeThread_.join();
}

void Rtc::startHevcProbe() {
    if (probeStarted_.exchange(true, std::memory_order_acq_rel)) return;
    probeThread_ = std::thread([this] {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ensureHevcSupported();
        if (SUCCEEDED(hr)) CoUninitialize();
    });
}

bool Rtc::ensureHevcSupported() {
    if (hevc_.load(std::memory_order_acquire)) return true;
    if (supportsHardwareHEVC()) {
        hevc_.store(true, std::memory_order_release);
        return true;
    }
    return false;
}

Session::Session(Rtc& rtc, Display display, int fps, int maxBitrate, bool showCursor,
                 Input::InputSink inputSink, void* inputSinkCtx)
    : rtc_(rtc), display_(std::move(display)), input_(display_.bounds, inputSink, inputSinkCtx),
      fps_(fps), maxBitrate_(maxBitrate),
      maxBitrateLimit_(std::max(kMinBitrateBps, maxBitrate)),
      lastTargetBitrate_(std::min(kDefaultBweStartBps, std::max(kMinBitrateBps, maxBitrate))),
      displayId_(display_.id) {
    double width = display_.bounds.right - display_.bounds.left;
    double height = display_.bounds.bottom - display_.bounds.top;
    stats->captureFps.store(fps, std::memory_order_relaxed);
    stats->showCursor.store(showCursor, std::memory_order_relaxed);
    stats->maxBitrate = maxBitrate;
    startBitrate_ = std::clamp(int(width * height * fps * 0.06), 1500000, 16000000);

    tailrtc_config_t cfg{};
    cfg.user_data = this;
    cfg.on_connected = &Session::onConnectedCb;
    cfg.on_disconnected = &Session::onDisconnectedCb;
    cfg.on_request_keyframe = &Session::onRequestKeyframeCb;
    cfg.on_target_bitrate = &Session::onTargetBitrateCb;
    cfg.on_datachannel_open = &Session::onDataChannelOpenCb;
    cfg.on_datachannel_message = &Session::onDataChannelMessageCb;
    cfg.min_bitrate_bps = 300000u;
    cfg.max_bitrate_bps = static_cast<uint32_t>(std::max(300000, maxBitrate_));
    cfg.mtu = 1200u;
    cfg.tailscale_only = 1;

    transport_ = tailrtc_create(&cfg);
    if (!transport_) {
        return;
    }
    allowHighTimerResolution();
    if (timeBeginPeriod(1) == TIMERR_NOERROR) {
        timerPeriodActive_ = true;
    }
    http::globalTransferPacer().sessionStarted();
}

Session::~Session() {
    closeSession();
    const bool hadTransport = (transport_ != nullptr);
    if (hadTransport) http::globalTransferPacer().sessionEnded();
    loopback_.stop();
    std::unique_ptr<VideoPipeline> videoToStop;
    {
        std::lock_guard lock(videoMutex_);
        videoToStop = std::move(video_);
    }
    videoToStop.reset();
    if (transport_) {
        tailrtc_destroy(transport_);
        transport_ = nullptr;
    }
    input_.close();
    if (timerPeriodActive_) {
        timeEndPeriod(1);
        timerPeriodActive_ = false;
    }
}

void Session::closeSession() {
    closed_.store(true, std::memory_order_release);
    input_.close();
}

void Session::onConnectedCb(void* ud) {
    auto* self = static_cast<Session*>(ud);
    self->connected_.store(true, std::memory_order_release);
    self->connectedAtMs_.store(GetTickCount64(), std::memory_order_release);
    self->stats->forceKeyFrame.store(true, std::memory_order_release);
}

void Session::onDisconnectedCb(void* ud) {
    auto* self = static_cast<Session*>(ud);
    self->closeSession();
}

void Session::onRequestKeyframeCb(void* ud) {
    auto* self = static_cast<Session*>(ud);
    self->stats->forceKeyFrame.store(true, std::memory_order_release);
}

void Session::onTargetBitrateCb(void* ud, uint32_t bps) {
    auto* self = static_cast<Session*>(ud);
    bool dropped = false;
    {
        std::lock_guard lock(self->videoMutex_);
        const int cap = std::max(kMinBitrateBps, self->maxBitrateLimit_);
        const int clamped = static_cast<int>(std::clamp<uint32_t>(
            bps, static_cast<uint32_t>(kMinBitrateBps), static_cast<uint32_t>(cap)));
        const int effectivePrev = std::min(self->lastTargetBitrate_, cap);
        self->lastTargetBitrate_ = clamped;
        self->hasTransportTarget_ = true;
        dropped = tr_pacer_bitrate_dropped(effectivePrev, clamped);
        if (self->video_) {
            self->video_->setTargetBitrate(clamped);
        }
    }
    if (dropped) {
        http::globalTransferPacer().noteCongestion();
    }
}

void Session::onDataChannelOpenCb(void* ud, const char* label) {
    auto* self = static_cast<Session*>(ud);
    if (label && std::strcmp(label, "mouse") == 0) return;
    self->dcOpen_.store(true, std::memory_order_release);
}

void Session::onDataChannelMessageCb(void* ud, const uint8_t* data, size_t len) {
    auto* self = static_cast<Session*>(ud);
    if (!data || len == 0 || self->closed_.load(std::memory_order_acquire)) return;
    self->peerEventCount_.fetch_add(1, std::memory_order_relaxed);
    if (data[0] >= 0x01 && data[0] <= 0x08) {
        self->input_.receiveBinary(data, len);
        return;
    }
    std::string_view msg(reinterpret_cast<const char*>(data), len);
    if (msg == "request-keyframe") {
        const uint64_t now = GetTickCount64();
        uint64_t prev = self->lastKeyframeReqMs_.load(std::memory_order_relaxed);
        while (prev == 0 || (now >= prev && (now - prev) >= 300ULL)) {
            const uint64_t next = now == 0 ? 1ULL : now;
            if (self->lastKeyframeReqMs_.compare_exchange_weak(
                    prev, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                self->stats->forceKeyFrame.store(true, std::memory_order_release);
                break;
            }
        }
        return;
    }
    if (msg == "sas") {
        const uint64_t now = GetTickCount64();
        uint64_t prev = self->lastSasReqMs_.load(std::memory_order_relaxed);
        while (prev == 0 || (now >= prev && (now - prev) >= 500ULL)) {
            const uint64_t next = now == 0 ? 1ULL : now;
            if (self->lastSasReqMs_.compare_exchange_weak(
                    prev, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                self->input_.release();
                const bool ok = triggerRemoteSas();
                const uint8_t frame[2] = {0x14u, ok ? uint8_t{1} : uint8_t{0}};
                self->sendBinary(frame, sizeof(frame));
                break;
            }
        }
        return;
    }
}

void Session::startVideoLocked(VideoCodec codec, H264Profile h264Profile, CaptureFitPolicy fitPolicy, bool hdr) {
    int initialRate = 0;
    {
        std::lock_guard lock(videoMutex_);
        if (video_) return;
        const int cap = std::max(kMinBitrateBps, maxBitrateLimit_);
        initialRate = hasTransportTarget_
            ? std::clamp(lastTargetBitrate_, kMinBitrateBps, cap)
            : std::clamp(startBitrate_, kMinBitrateBps, cap);
    }
    auto pipeline = std::make_unique<VideoPipeline>(
        display_, stats, codec, h264Profile, fitPolicy, initialRate,
        [this](const EncodedPacket& p, uint32_t rtpTs90k) {
            if (!transport_ || !p.data || p.size == 0) return;
            tailrtc_video_frame_t vf{};
            vf.codec = negotiatedCodec_;
            vf.data = p.data;
            vf.len = p.size;
            vf.is_avcc = 0; // WMF outputs Annex-B start-code NAL units
            vf.rtp_timestamp_90khz = rtpTs90k;
            vf.is_keyframe = p.key ? 1 : 0;
            tailrtc_send_video_frame_ex(transport_, &vf);
        },
        [this](RECT b) { input_.setBounds(b); },
        [this] { closeSession(); },
        [this](bool embedded) {
            const uint8_t frame[2] = {0x10u, embedded ? uint8_t{1} : uint8_t{0}};
            sendBinary(frame, sizeof(frame));
        },
        [this](const char* shape) {
            if (!shape) return;
            const size_t slen = std::min<size_t>(std::strlen(shape), 255u);
            std::vector<uint8_t> frame(2u + slen);
            frame[0] = 0x11u;
            frame[1] = static_cast<uint8_t>(slen);
            if (slen > 0) std::memcpy(frame.data() + 2, shape, slen);
            sendBinary(frame);
        },
        hdr);
    std::lock_guard lock(videoMutex_);
    video_ = std::move(pipeline);
    if (hasTransportTarget_) {
        const int cap = std::max(kMinBitrateBps, maxBitrateLimit_);
        video_->setTargetBitrate(std::clamp(lastTargetBitrate_, kMinBitrateBps, cap));
    }
}

void Session::syncAudioLocked(bool wantAudio) {
    if (wantAudio) {
        if (!loopback_.running()) {
            loopback_.start([this](const uint8_t* opusData, size_t len, uint32_t rtpTs48k) {
                if (!transport_ || !opusData || len == 0) return;
                tailrtc_send_audio_packet(transport_, opusData, len, rtpTs48k);
            });
        }
    } else if (loopback_.running()) {
        loopback_.stop();
    }
}

bool Session::answer(const std::string& offer, const std::string& ip, bool audio,
                     std::string& sdpOut, std::string& errOut,
                     const std::string& codec, const std::string& preferredCodec, bool direct,
                     int hevcLevel, int maxWidth, int maxHeight, bool hdr) {
    std::lock_guard lock(negotiation_);
    if (!transport_) {
        errOut = "Session is closed";
        return false;
    }
    if (ip.empty()) {
        errOut = direct ? "No local network interface IP available"
                        : "No Tailscale IPv4 address available";
        return false;
    }

    auto extractSdpAttr = [](const std::string& sdp, std::string_view key) -> std::string {
        size_t pos = 0;
        while (pos < sdp.size()) {
            size_t end = sdp.find('\n', pos);
            if (end == std::string::npos) end = sdp.size();
            size_t len = end - pos;
            if (len > 0 && sdp[pos + len - 1] == '\r') --len;
            std::string_view line(sdp.data() + pos, len);
            if (line.size() > key.size() && line.substr(0, key.size()) == key) {
                return std::string(line.substr(key.size()));
            }
            pos = end + 1;
        }
        return {};
    };

    const char* hostIps[1] = { ip.c_str() };
    std::string answerBuf(32768, '\0');

    if (!offered_.load(std::memory_order_acquire)) {
        const std::string requested = toUpperAscii(codec);
        const bool autoSelect = requested.empty() || requested == "AUTO";
        const std::string prefUpper = toUpperAscii(preferredCodec);
        const bool asksH265 = (!autoSelect && (requested == "H265" || requested == "HEVC")) ||
                              (autoSelect && (prefUpper == "H265" || prefUpper == "HEVC" || (hdr && display_.hdr)));
        const bool hasHevc = asksH265 ? rtc_.ensureHevcSupported() : rtc_.hevcSupported();
        const bool wantH265 = asksH265 && hasHevc;
        const bool wantMain10 = hdr && display_.hdr && wantH265;
        if (!autoSelect && (requested == "H265" || requested == "HEVC") && !hasHevc) {
            errOut = "Unsupported host codec: " + requested;
            return false;
        }
        if (!autoSelect && requested != "H264" && requested != "H265" && requested != "HEVC") {
            errOut = "Unsupported host codec: " + requested;
            return false;
        }

        tailrtc_set_preferred_codec(transport_, wantH265 ? "H265" : "H264");
        tailrtc_set_prefer_h265_main10(transport_, wantMain10 ? 1 : 0);
        const bool tailscaleOnly = !direct && ip != "127.0.0.1" && ip != "::1";
        tailrtc_set_tailscale_only(transport_, tailscaleOnly ? 1 : 0);
        tailrtc_set_bitrate_limits(transport_, 300000u, static_cast<uint32_t>(std::max(300000, maxBitrate_)));

        int rc = tailrtc_handle_offer(transport_, offer.c_str(), hostIps, 1,
                                      answerBuf.data(), answerBuf.size());
        if (rc != 0) {
            errOut = "Invalid SDP offer (code " + std::to_string(rc) + ")";
            return false;
        }
        remoteIceUfrag_ = extractSdpAttr(offer, "a=ice-ufrag:");
        remoteIcePwd_ = extractSdpAttr(offer, "a=ice-pwd:");
        offered_.store(true, std::memory_order_release);
        rateConfigured_ = true;

        tailrtc_stats_t st{};
        tailrtc_get_stats(transport_, &st);
        negotiatedCodec_ = st.negotiated_codec;
        const VideoCodec encCodec = (negotiatedCodec_ == TAILRTC_CODEC_H265) ? VideoCodec::H265 : VideoCodec::H264;
        const H264Profile h264Profile = h264ProfileFromLevelId(st.negotiated_profile_level_id);
        const CaptureLimits limits = (encCodec == VideoCodec::H265)
            ? resolveHevcLimits(st.negotiated_fmtp, hevcLevel)
            : resolveH264Limits(st.negotiated_profile_level_id);
        fitPolicy_ = CaptureFitPolicy{limits, maxWidth, maxHeight};
        const int nativeW = std::max(2, static_cast<int>(std::max<LONG>(0, display_.bounds.right - display_.bounds.left)));
        const int nativeH = std::max(2, static_cast<int>(std::max<LONG>(0, display_.bounds.bottom - display_.bounds.top)));
        const PixelSize fitted = fittedPixelSize(nativeW, nativeH, fps_, fitPolicy_.limits,
                                                 fitPolicy_.maxWidth, fitPolicy_.maxHeight);
        startBitrate_ = std::clamp(int(double(fitted.width) * double(fitted.height) * fps_ * 0.06), 1500000, 16000000);
        const bool hdrPipeline = wantMain10 &&
                                 negotiatedCodec_ == TAILRTC_CODEC_H265 &&
                                 st.negotiated_h265_profile_id == 2;
        startVideoLocked(encCodec, h264Profile, fitPolicy_, hdrPipeline);
        syncAudioLocked(audio && st.audio_enabled != 0);
    } else {
        const std::string newUfrag = extractSdpAttr(offer, "a=ice-ufrag:");
        const std::string newPwd = extractSdpAttr(offer, "a=ice-pwd:");
        if ((!remoteIceUfrag_.empty() && !newUfrag.empty() && newUfrag != remoteIceUfrag_) ||
            (!remoteIcePwd_.empty() && !newPwd.empty() && newPwd != remoteIcePwd_)) {
            errOut = "ICE restart requires a new session";
            return false;
        }
        int rc = tailrtc_renegotiate_offer(transport_, offer.c_str(), hostIps, 1,
                                           answerBuf.data(), answerBuf.size());
        if (rc != 0) {
            errOut = "SDP renegotiation failed (code " + std::to_string(rc) + ")";
            return false;
        }
        tailrtc_stats_t st{};
        tailrtc_get_stats(transport_, &st);
        syncAudioLocked(audio && st.audio_enabled != 0);
    }

    answerBuf.resize(std::strlen(answerBuf.c_str()));
    sdpOut = std::move(answerBuf);
    return true;
}

void Session::configureStream(int fps, int cap) {
    fps_ = fps;
    maxBitrate_ = cap;
    const int clampedCap = std::max(kMinBitrateBps, cap);
    rateConfigured_ = true;
    {
        std::lock_guard lock(videoMutex_);
        maxBitrateLimit_ = clampedCap;
        if (lastTargetBitrate_ > clampedCap) {
            lastTargetBitrate_ = clampedCap;
        }
        const int target = hasTransportTarget_
            ? std::clamp(lastTargetBitrate_, kMinBitrateBps, clampedCap)
            : std::clamp(startBitrate_, kMinBitrateBps, clampedCap);
        if (video_) {
            video_->setTargetBitrate(target);
        }
    }
    if (transport_) {
        tailrtc_set_bitrate_limits(transport_, static_cast<uint32_t>(kMinBitrateBps),
                                   static_cast<uint32_t>(clampedCap));
    }
    std::lock_guard lock(stats->mutex);
    stats->captureFps.store(fps, std::memory_order_relaxed);
    stats->maxBitrate = cap;
}

bool Session::updateStream(std::optional<int> fps, std::optional<int> cap, std::optional<bool> showCursor, std::string* err) {
    std::lock_guard lock(negotiation_);
    if (!rateConfigured_) {
        if (err) *err = "Stream is not ready";
        return false;
    }
    if (showCursor) stats->showCursor.store(*showCursor, std::memory_order_relaxed);
    const int nextFps = fps.value_or(fps_), nextCap = cap.value_or(maxBitrate_);
    if (fps_ != nextFps || maxBitrate_ != nextCap) configureStream(nextFps, nextCap);
    return true;
}

bool Session::switchDisplay(Display display, std::optional<int> fps, std::optional<int> cap,
                            std::optional<bool> showCursor,
                            std::optional<std::string> expectedDisplayId) {
    std::lock_guard lock(negotiation_);
    if (closed_.load(std::memory_order_acquire) || !rateConfigured_) return false;
    if (expectedDisplayId && display_.id != *expectedDisplayId && display_.id != display.id) return true;
    VideoPipeline* vp = nullptr;
    {
        std::lock_guard vlock(videoMutex_);
        vp = video_.get();
    }
    if (!vp) return false;

    const int prevFps = fps_;
    const int prevCap = maxBitrate_;
    const int prevStartBitrate = startBitrate_;
    const bool prevCursor = stats->showCursor.load(std::memory_order_relaxed);

    const int nextFps = fps.value_or(fps_);
    const int nextCap = cap.value_or(maxBitrate_);
    const int nativeW = std::max(2, static_cast<int>(std::max<LONG>(0, display.bounds.right - display.bounds.left)));
    const int nativeH = std::max(2, static_cast<int>(std::max<LONG>(0, display.bounds.bottom - display.bounds.top)));
    const PixelSize fitted = fittedPixelSize(nativeW, nativeH, nextFps, fitPolicy_.limits,
                                             fitPolicy_.maxWidth, fitPolicy_.maxHeight);
    startBitrate_ = std::clamp(int(double(fitted.width) * double(fitted.height) * nextFps * 0.06), 1500000, 16000000);
    const bool rateChanged = (fps_ != nextFps || maxBitrate_ != nextCap || startBitrate_ != prevStartBitrate);
    if (showCursor) stats->showCursor.store(*showCursor, std::memory_order_relaxed);
    if (rateChanged) {
        configureStream(nextFps, nextCap);
    }

    if (!vp->switchDisplay(display)) {
        startBitrate_ = prevStartBitrate;
        stats->showCursor.store(prevCursor, std::memory_order_relaxed);
        if (rateChanged) {
            configureStream(prevFps, prevCap);
        }
        return false;
    }

    display_ = std::move(display);
    {
        std::lock_guard dlock(displayIdMutex_);
        displayId_ = display_.id;
    }
    input_.setBounds(display_.bounds);
    return true;
}

std::string Session::currentDisplayId() const {
    std::lock_guard dlock(displayIdMutex_);
    return displayId_;
}

void Session::displayChanged() {
    sendMessage("display-configuration-changed");
}

void Session::sendMessage(const std::string& text) {
    if (!transport_ || !dcOpen_.load(std::memory_order_acquire)) return;
    tailrtc_send_datachannel(transport_, text.data(), text.size());
}

void Session::sendBinary(const uint8_t* data, size_t len) {
    if (!transport_ || !dcOpen_.load(std::memory_order_acquire) || !data || len == 0) return;
    tailrtc_send_datachannel_binary(transport_, data, len);
}

void Session::sendBinary(const std::vector<uint8_t>& data) {
    sendBinary(data.data(), data.size());
}

bool Session::expired() const {
    if (closed_.load(std::memory_order_acquire)) return true;
    if (!connected_.load(std::memory_order_acquire)) {
        return std::chrono::steady_clock::now() - created_ > std::chrono::seconds(40);
    }
    if (!transport_) return true;
    tailrtc_stats_t st{};
    tailrtc_get_stats(transport_, &st);
    const uint64_t signals = st.rtcp_rr_received + st.pli_count + st.fir_count + st.nack_count +
                             peerEventCount_.load(std::memory_order_relaxed);
    std::lock_guard lock(livenessMutex_);
    return isActiveStreamPeerTimedOut(liveness_, GetTickCount64(), st.connected != 0,
                                      st.rtcp_rr_received, signals, st.frames_sent);
}

SessionDiag Session::diagnostics() const {
    SessionDiag d;
    if (closed_.load(std::memory_order_acquire)) {
        d.connectionState = "closed";
        d.iceState = "closed";
    } else if (transport_) {
        tailrtc_stats_t st{};
        tailrtc_get_stats(transport_, &st);
        if (st.connected) {
            d.connectionState = "connected";
            d.iceState = "connected";
        } else if (st.ice_connected) {
            d.connectionState = "connecting";
            d.iceState = "connected";
        } else if (offered_.load(std::memory_order_acquire)) {
            d.connectionState = "connecting";
            d.iceState = "checking";
        } else {
            d.connectionState = "new";
            d.iceState = "new";
        }
    } else {
        d.connectionState = "new";
        d.iceState = "new";
    }
    d.connectedAtMs = connectedAtMs_.load(std::memory_order_relaxed);
    std::lock_guard lock(stats->mutex);
    d.encoder = stats->backend;
    d.capture = stats->capture;
    d.colorConvert = stats->colorConvert;
    d.error = stats->error;
    d.errorCode = stats->errorCode;
    d.width = stats->width;
    d.height = stats->height;
    d.fps = stats->captureFps.load(std::memory_order_relaxed);
    d.framesEncoded = stats->frames;
    d.hdr = stats->hdr;
    return d;
}

} // namespace tv
