#include "tailrtc_internal.h"
#include "test_common.h"

#include <string.h>

static const char *k_sample_offer =
    "v=0\r\n"
    "o=- 123456789 2 IN IP4 127.0.0.1\r\n"
    "s=-\r\n"
    "t=0 0\r\n"
    "a=group:BUNDLE 0 1\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 96 102 104\r\n"
    "c=IN IP4 0.0.0.0\r\n"
    "a=rtcp:9 IN IP4 0.0.0.0\r\n"
    "a=candidate:1 1 udp 2122260223 127.0.0.1 54321 typ host generation 0\r\n"
    "a=candidate:2 1 tcp 1518280447 127.0.0.1 9 typ host tcptype active\r\n"
    "a=ice-ufrag:remufrag\r\n"
    "a=ice-pwd:remotepassword1234567890\r\n"
    "a=fingerprint:sha-256 11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00\r\n"
    "a=setup:actpass\r\n"
    "a=mid:0\r\n"
    "a=recvonly\r\n"
    "a=rtcp-mux\r\n"
    "a=extmap:5 http://www.webrtc.org/experiments/rtp-hdrext/playout-delay\r\n"
    "a=rtpmap:96 VP8/90000\r\n"
    "a=rtpmap:102 H264/90000\r\n"
    "a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\r\n"
    "a=rtpmap:104 H264/90000\r\n"
    "a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640032\r\n"
    "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
    "c=IN IP4 0.0.0.0\r\n"
    "a=mid:1\r\n"
    "a=sctp-port:5000\r\n";

int main(void)
{
    tailrtc_sdp_offer_t offer;
    int rc = tailrtc_sdp_parse_offer(k_sample_offer, &offer);
    CHECK(rc == 0);
    CHECK(offer.has_video == 1);
    CHECK(strcmp(offer.remote_ufrag, "remufrag") == 0);
    CHECK(strcmp(offer.remote_pwd, "remotepassword1234567890") == 0);
    CHECK(offer.remote_setup == TAILRTC_SETUP_ACTPASS);
    CHECK(strcmp(offer.video_mid, "0") == 0);
    CHECK(offer.rtcp_mux == 1);
    CHECK(offer.playout_delay_ext_id == 5);
    /* Should prefer H.264 High 640032 (PT 104) over Constrained Baseline 42e01f (PT 102) */
    CHECK(offer.h264_pt == 104);
    CHECK(strcmp(offer.h264_profile_level_id, "640032") == 0);
    CHECK(offer.h264_packetization_mode == 1);
    CHECK(offer.msection_count == 2);
    CHECK(offer.candidate_count == 1);
    CHECK(strcmp(offer.candidates[0].ip, "127.0.0.1") == 0);
    CHECK(offer.candidates[0].port == 54321);

    const char *host_ips[] = {"127.0.0.1"};
    tailrtc_sdp_answer_params_t ap;
    memset(&ap, 0, sizeof(ap));
    ap.offer = &offer;
    ap.local_ufrag = "locufrag";
    ap.local_pwd = "localpassword123456789012";
    ap.local_fingerprint = "AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99";
    ap.local_is_dtls_server = 1;
    ap.video_ssrc = 0x12345678u;
    ap.local_port = 40123;
    ap.host_ips = host_ips;
    ap.host_ip_count = 1;

    char answer[4096];
    rc = tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer));
    CHECK(rc == 0);
    CHECK(strstr(answer, "a=group:BUNDLE 0\r\n") != NULL);
    CHECK(strstr(answer, "m=video 40123 UDP/TLS/RTP/SAVPF 104\r\n") != NULL);
    CHECK(strstr(answer, "a=setup:passive\r\n") != NULL);
    CHECK(strstr(answer, "a=sendonly\r\n") != NULL);
    CHECK(strstr(answer, "a=rtcp-mux\r\n") != NULL);
    CHECK(strstr(answer, "a=rtpmap:104 H264/90000\r\n") != NULL);
    CHECK(strstr(answer, "a=extmap:5 http://www.webrtc.org/experiments/rtp-hdrext/playout-delay\r\n") != NULL);
    CHECK(strstr(answer, "a=candidate:1 1 udp ") != NULL);
    CHECK(strstr(answer, " 127.0.0.1 40123 typ host") != NULL);
    CHECK(strstr(answer, "m=application 0 UDP/DTLS/SCTP webrtc-datachannel\r\n") != NULL);

    /* Adversarial 1: NULL / empty inputs */
    CHECK(tailrtc_sdp_parse_offer(NULL, &offer) < 0);
    CHECK(tailrtc_sdp_parse_offer(k_sample_offer, NULL) < 0);
    CHECK(tailrtc_sdp_parse_offer("", &offer) < 0);

    /* Adversarial 2: missing video / creds / fingerprint */
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\nm=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\n", &offer) < 0);
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "a=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\na=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 packetization-mode=1\r\n", &offer) < 0);
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "a=ice-ufrag:u\r\na=fingerprint:sha-256 AA\r\na=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 packetization-mode=1\r\n", &offer) < 0);
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 packetization-mode=1\r\n", &offer) < 0);

    /* Adversarial 3: pt > 127 and non-exact H264/900000 rejected */
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 128\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\n"
        "a=rtpmap:128 H264/90000\r\n"
        "a=fmtp:128 packetization-mode=1\r\n"
        "a=rtpmap:102 H264/900000\r\n"
        "a=fmtp:102 packetization-mode=1\r\n", &offer) < 0);

    /* Adversarial 4: malformed m= line must not increment msection_count, and out-of-range extmap ignored */
    rc = tailrtc_sdp_parse_offer(
        "v=0\r\n"
        "m=broken\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\n"
        "a=extmap:0 http://www.webrtc.org/experiments/rtp-hdrext/playout-delay\r\n"
        "a=extmap:15 http://www.webrtc.org/experiments/rtp-hdrext/playout-delay\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=fmtp:102 packetization-mode=1;profile-level-id=42e01f\r\n", &offer);
    CHECK(rc == 0);
    CHECK(offer.msection_count == 1);
    CHECK(offer.playout_delay_ext_id == 0);

    /* Adversarial 5: direction-qualified extmap (e.g. 7/sendonly) */
    rc = tailrtc_sdp_parse_offer(
        "v=0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\n"
        "a=extmap:7/sendonly http://www.webrtc.org/experiments/rtp-hdrext/playout-delay\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=fmtp:102 packetization-mode=1;profile-level-id=42e01f\r\n", &offer);
    CHECK(rc == 0);
    CHECK(offer.playout_delay_ext_id == 7);

    /* Adversarial 6: order-independent a=fmtp: BEFORE a=rtpmap: */
    rc = tailrtc_sdp_parse_offer(
        "v=0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104 102\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\n"
        "a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640032\r\n"
        "a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=0;profile-level-id=640034\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=rtpmap:102 H264/90000\r\n", &offer);
    CHECK(rc == 0);
    CHECK(offer.h264_pt == 104);
    CHECK(offer.h264_packetization_mode == 1);
    CHECK(strcmp(offer.h264_profile_level_id, "640032") == 0);

    /* Adversarial 7: mode-0-only (or missing packetization-mode=1) H.264 offers rejected cleanly */
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=fmtp:102 packetization-mode=0;profile-level-id=42e01f\r\n", &offer) < 0);
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\n"
        "a=rtpmap:102 H264/90000\r\n", &offer) < 0);

    /* Adversarial 8: truncated answer_buf rejected cleanly */
    char tiny[300];
    ap.offer = &offer;
    CHECK(tailrtc_sdp_generate_answer(&ap, tiny, 100) < 0);
    CHECK(tailrtc_sdp_generate_answer(&ap, tiny, sizeof(tiny)) < 0);

    /* Adversarial 9: RFC 8839 §5.4 256-char ICE credentials preserved; >256 rejected */
    char u256[257], p256[257], u257[258], p257[258];
    memset(u256, 'u', 256); u256[256] = '\0';
    memset(p256, 'p', 256); p256[256] = '\0';
    memset(u257, 'U', 257); u257[257] = '\0';
    memset(p257, 'P', 257); p257[257] = '\0';

    char long_sdp[1536];
    snprintf(long_sdp, sizeof(long_sdp),
             "v=0\r\n"
             "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
             "a=ice-ufrag:%s\r\n"
             "a=ice-pwd:%s\r\n"
             "a=fingerprint:sha-256 AA\r\n"
             "a=rtpmap:102 H264/90000\r\n"
             "a=fmtp:102 packetization-mode=1;profile-level-id=42e01f\r\n",
             u256, p256);
    CHECK(tailrtc_sdp_parse_offer(long_sdp, &offer) == 0);
    CHECK(strlen(offer.remote_ufrag) == 256u && strcmp(offer.remote_ufrag, u256) == 0);
    CHECK(strlen(offer.remote_pwd) == 256u && strcmp(offer.remote_pwd, p256) == 0);

    snprintf(long_sdp, sizeof(long_sdp),
             "v=0\r\n"
             "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
             "a=ice-ufrag:%s\r\n"
             "a=ice-pwd:%s\r\n"
             "a=fingerprint:sha-256 AA\r\n"
             "a=rtpmap:102 H264/90000\r\n"
             "a=fmtp:102 packetization-mode=1;profile-level-id=42e01f\r\n",
             u257, p256);
    CHECK(tailrtc_sdp_parse_offer(long_sdp, &offer) < 0);

    snprintf(long_sdp, sizeof(long_sdp),
             "v=0\r\n"
             "m=video 9 UDP/TLS/RTP/SAVPF 102\r\n"
             "a=ice-ufrag:%s\r\n"
             "a=ice-pwd:%s\r\n"
             "a=fingerprint:sha-256 AA\r\n"
             "a=rtpmap:102 H264/90000\r\n"
             "a=fmtp:102 packetization-mode=1;profile-level-id=42e01f\r\n",
             u256, p257);
    CHECK(tailrtc_sdp_parse_offer(long_sdp, &offer) < 0);

    /* M2: HEVC (H.265) + RTX + TWCC + rtcp-fb negotiation & fallback */
    const char *hevc_offer =
        "v=0\r\n"
        "o=- 999 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102 103 108 109\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:hevcuf\r\n"
        "a=ice-pwd:hevcpassword123456789012\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=extmap:3 http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\r\n"
        "a=extmap:5 http://www.webrtc.org/experiments/rtp-hdrext/playout-delay\r\n"
        "a=rtpmap:102 H264/90000\r\n"
        "a=rtcp-fb:102 nack\r\n"
        "a=rtcp-fb:102 nack pli\r\n"
        "a=rtcp-fb:102 transport-cc\r\n"
        "a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640032\r\n"
        "a=rtpmap:103 rtx/90000\r\n"
        "a=fmtp:103 apt=102\r\n"
        "a=rtpmap:108 H265/90000\r\n"
        "a=rtcp-fb:108 nack\r\n"
        "a=rtcp-fb:108 nack pli\r\n"
        "a=rtcp-fb:108 transport-cc\r\n"
        "a=fmtp:108 level-id=153;profile-id=1;tier-flag=0;tx-mode=SRST\r\n"
        "a=rtpmap:109 rtx/90000\r\n"
        "a=fmtp:109 apt=108\r\n";

    CHECK(tailrtc_sdp_parse_offer_ex(hevc_offer, "H265", &offer) == 0);
    CHECK(offer.video_codec == TAILRTC_CODEC_H265);
    CHECK(offer.video_pt == 108);
    CHECK(offer.rtx_pt == 109);
    CHECK(offer.twcc_ext_id == 3);
    CHECK(offer.playout_delay_ext_id == 5);
    CHECK(offer.fb_nack == 1 && offer.fb_nack_pli == 1 && offer.fb_transport_cc == 1);

    ap.offer = &offer;
    ap.video_ssrc = 0x11112222u;
    ap.rtx_ssrc = 0x33334444u;
    CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "m=video 40123 UDP/TLS/RTP/SAVPF 108 109\r\n") != NULL);
    CHECK(strstr(answer, "a=rtpmap:108 H265/90000\r\n") != NULL);
    CHECK(strstr(answer, "a=rtpmap:109 rtx/90000\r\n") != NULL);
    CHECK(strstr(answer, "a=fmtp:109 apt=108\r\n") != NULL);
    CHECK(strstr(answer, "a=rtcp-fb:108 nack\r\n") != NULL);
    CHECK(strstr(answer, "a=rtcp-fb:108 transport-cc\r\n") != NULL);
    CHECK(strstr(answer, "a=ssrc-group:FID 286335522 858997828\r\n") != NULL);
    CHECK(strstr(answer, "a=extmap:3 http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\r\n") != NULL);

    /* RTX-only NACK advertisement: when rtx_ssrc == 0 (no RTX), a=rtcp-fb:<vpt> nack must NOT be emitted */
    ap.rtx_ssrc = 0;
    CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "a=rtcp-fb:108 nack\r\n") == NULL);
    CHECK(strstr(answer, "a=rtcp-fb:108 nack pli\r\n") != NULL);

    /* Fallback: requesting H265 against an H264-only offer falls back cleanly to H264 */
    CHECK(tailrtc_sdp_parse_offer_ex(k_sample_offer, "H265", &offer) == 0);
    CHECK(offer.video_codec == TAILRTC_CODEC_H264);
    CHECK(offer.video_pt == 104);

    /* Multiple H.265 payload types: prefer highest HEVC level (level-id / max-recv-level-id) */
    const char *multi_hevc_offer =
        "v=0\r\n"
        "o=- 4 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 108 110 111 112\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:0\r\n"
        "a=ice-ufrag:hevcuf2\r\n"
        "a=ice-pwd:hevcpassword123456789012\r\n"
        "a=fingerprint:sha-256 01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF\r\n"
        "a=setup:actpass\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:108 H265/90000\r\n"
        "a=fmtp:108 level-id=93;profile-id=1;tier-flag=0;tx-mode=SRST\r\n"
        "a=rtpmap:110 H265/90000\r\n"
        "a=fmtp:110 level-id=153;profile-id=1;tier-flag=0;tx-mode=SRST\r\n"
        "a=rtpmap:111 H265/90000\r\n"
        "a=fmtp:111 level-id=99999999999999999999;max-recv-level-id=186abc;profile-id=1;tier-flag=0;tx-mode=SRST\r\n"
        "a=rtpmap:112 H265/90000\r\n"
        "a=fmtp:112 level-id=180;profile-id=2;tier-flag=0;tx-mode=SRST\r\n";

    CHECK(tailrtc_sdp_parse_offer_ex(multi_hevc_offer, "H265", &offer) == 0);
    CHECK(offer.video_codec == TAILRTC_CODEC_H265);
    CHECK(offer.video_pt == 110);

    /* Wildcard a=rtcp-fb:* (RFC 4585 §4.2) + HEVC sprop-max-don-diff sanitization (RFC 7798 §4.4) */
    const char *wildcard_donl_offer =
        "v=0\r\n"
        "o=- 888 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 108 109\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:wild\r\n"
        "a=ice-pwd:wildpassword123456789012\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtcp-fb:* nack\r\n"
        "a=rtcp-fb:* nack pli\r\n"
        "a=rtcp-fb:* transport-cc\r\n"
        "a=rtpmap:108 H265/90000\r\n"
        "a=fmtp:108 level-id=153;profile-id=1;sprop-max-don-diff=32767;tx-mode=SRST\r\n"
        "a=rtpmap:109 rtx/90000\r\n"
        "a=fmtp:109 apt=108\r\n";

    CHECK(tailrtc_sdp_parse_offer_ex(wildcard_donl_offer, "H265", &offer) == 0);
    CHECK(offer.video_codec == TAILRTC_CODEC_H265);
    CHECK(offer.video_pt == 108);
    CHECK(offer.rtx_pt == 109);
    CHECK(offer.fb_nack == 1 && offer.fb_nack_pli == 1 && offer.fb_transport_cc == 1);

    ap.offer = &offer;
    ap.video_ssrc = 0x11112222u;
    ap.rtx_ssrc = 0x33334444u;
    CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "a=rtcp-fb:108 nack\r\n") != NULL);
    CHECK(strstr(answer, "a=rtcp-fb:108 nack pli\r\n") != NULL);
    CHECK(strstr(answer, "a=rtcp-fb:108 transport-cc\r\n") != NULL);
    CHECK(strstr(answer, "sprop-max-don-diff=32767") == NULL);
    CHECK(strstr(answer, "a=fmtp:108 level-id=153;profile-id=1;sprop-max-don-diff=0;tx-mode=SRST\r\n") != NULL);

    /* M3: Multi-m-section BUNDLE (video + application + audio) */
    const char *bundle_offer =
        "v=0\r\n"
        "o=- 777 3 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0 1 2\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:m3uf\r\n"
        "a=ice-pwd:m3password12345678901234\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n"
        "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:1\r\n"
        "a=sctp-port:5000\r\n"
        "a=max-message-size:262144\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:2\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=fmtp:111 minptime=10;useinbandfec=1;stereo=1\r\n";

    CHECK(tailrtc_sdp_parse_offer(bundle_offer, &offer) == 0);
    CHECK(offer.has_video == 1 && strcmp(offer.video_mid, "0") == 0);
    CHECK(offer.has_application == 1 && strcmp(offer.app_mid, "1") == 0 && offer.sctp_port == 5000);
    CHECK(offer.has_audio == 1 && strcmp(offer.audio_mid, "2") == 0 && offer.audio_pt == 111 && offer.audio_stereo == 1);

    ap.offer = &offer;
    ap.video_ssrc = 0x11112222u;
    ap.rtx_ssrc = 0;
    ap.audio_ssrc = 0x55556666u;
    ap.accept_application = 1;
    ap.accept_audio = 1;
    ap.sdp_version = 3;
    CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "o=- 4219847261 3 IN IP4 127.0.0.1\r\n") != NULL);
    CHECK(strstr(answer, "a=group:BUNDLE 0 1 2\r\n") != NULL);
    CHECK(strstr(answer, "a=msid-semantic: WMS desktop-video desktop-audio\r\n") != NULL);
    CHECK(strstr(answer, "a=msid:desktop-video ") != NULL && strstr(answer, "a=msid:desktop-audio ") != NULL);
    CHECK(strstr(answer, "m=application 40123 UDP/DTLS/SCTP webrtc-datachannel\r\n") != NULL);
    CHECK(strstr(answer, "a=sctp-port:5000\r\n") != NULL);
    CHECK(strstr(answer, "a=max-message-size:262144\r\n") != NULL);
    CHECK(strstr(answer, "m=audio 40123 UDP/TLS/RTP/SAVPF 111\r\n") != NULL);
    CHECK(strstr(answer, "a=rtpmap:111 opus/48000/2\r\n") != NULL);
    CHECK(strstr(answer, "a=fmtp:111 minptime=10;useinbandfec=1;stereo=1;sprop-stereo=1\r\n") != NULL);
    CHECK(strstr(answer, "a=ssrc:1431660134 cname:tailrtc\r\n") != NULL);

    /* P1-1: a=inactive (and a=sendonly) audio offer -> a=inactive answer (non-zero port) + has_audio == 0 */
    const char *inactive_audio_offer =
        "v=0\r\n"
        "o=- 778 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0 1\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:inactuf\r\n"
        "a=ice-pwd:inactpassword123456789012\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:1\r\n"
        "a=inactive\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:111 opus/48000/2\r\n";

    CHECK(tailrtc_sdp_parse_offer(inactive_audio_offer, &offer) == 0);
    CHECK(offer.has_audio == 0);
    CHECK(offer.audio_mline_idx == 1);
    ap.offer = &offer;
    ap.accept_audio = 0;
    ap.accept_application = 0;
    ap.local_port = 9;
    CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "a=group:BUNDLE 0 1\r\n") != NULL);
    CHECK(strstr(answer, "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n") != NULL);
    {
        const char *audio_sec = strstr(answer, "m=audio 9 ");
        CHECK(audio_sec != NULL);
        CHECK(strstr(audio_sec, "a=inactive\r\n") != NULL);
        CHECK(strstr(audio_sec, "a=sendonly\r\n") == NULL);
        CHECK(strstr(audio_sec, "a=ssrc:") == NULL);
    }

    /* P1-2: a=bundle-only with port 0 (RFC 8843 §7.2) -> active audio & application with port 9 */
    const char *bundle_only_offer =
        "v=0\r\n"
        "o=- 779 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0 1 2\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:bofuf\r\n"
        "a=ice-pwd:bofpassword1234567890123\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n"
        "m=audio 0 UDP/TLS/RTP/SAVPF 111\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:1\r\n"
        "a=bundle-only\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "m=application 0 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:2\r\n"
        "a=bundle-only\r\n"
        "a=sctp-port:5000\r\n";

    CHECK(tailrtc_sdp_parse_offer(bundle_only_offer, &offer) == 0);
    CHECK(offer.has_audio == 1 && offer.audio_mline_idx == 1 && offer.audio_pt == 111);
    CHECK(offer.has_application == 1 && offer.app_mline_idx == 2 && offer.sctp_port == 5000);
    /* Omitted a=max-message-size defaults to 65536 (RFC 8841 §6.1) */
    CHECK(offer.max_message_size == 65536u);
    ap.offer = &offer;
    ap.accept_audio = 1;
    ap.accept_application = 1;
    ap.local_port = 9;
    CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "a=group:BUNDLE 0 1 2\r\n") != NULL);
    CHECK(strstr(answer, "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n") != NULL);
    CHECK(strstr(answer, "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n") != NULL);
    CHECK(strstr(answer, "a=bundle-only") == NULL);

    /* P1-3: Stopped audio m-section (port 0, no bundle-only) followed by active replacement -> unique MIDs */
    const char *replaced_audio_offer =
        "v=0\r\n"
        "o=- 780 4 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0 2\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:repuf\r\n"
        "a=ice-pwd:reppassword1234567890123\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n"
        "m=audio 0 UDP/TLS/RTP/SAVPF 111\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:1\r\n"
        "a=inactive\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:2\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:111 opus/48000/2\r\n";

    CHECK(tailrtc_sdp_parse_offer(replaced_audio_offer, &offer) == 0);
    CHECK(offer.has_audio == 1);
    CHECK(offer.audio_mline_idx == 2);
    CHECK(strcmp(offer.audio_mid, "2") == 0);
    ap.offer = &offer;
    ap.accept_audio = 1;
    ap.accept_application = 0;
    ap.local_port = 40123;
    CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "a=group:BUNDLE 0 2\r\n") != NULL);
    {
        const char *rej_audio = strstr(answer, "m=audio 0 UDP/TLS/RTP/SAVPF 111\r\n");
        const char *acc_audio = strstr(answer, "m=audio 40123 UDP/TLS/RTP/SAVPF 111\r\n");
        CHECK(rej_audio != NULL && acc_audio != NULL && rej_audio < acc_audio);
        /* Rejected first audio slot must keep mid:1; accepted second slot must have mid:2 (no duplicate mid:2) */
        const char *mid1 = strstr(rej_audio, "a=mid:1\r\n");
        const char *mid2_first = strstr(answer, "a=mid:2\r\n");
        CHECK(mid1 != NULL && mid1 < acc_audio);
        CHECK(mid2_first != NULL && mid2_first > acc_audio);
        CHECK(strstr(mid2_first + 9, "a=mid:2\r\n") == NULL);
    }

    /* P1-7: Peer a=max-message-size parsing (explicit smaller value and 0 = unlimited clamped to 262144) */
    const char *small_mms_offer =
        "v=0\r\n"
        "o=- 781 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0 1\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:mmsuf\r\n"
        "a=ice-pwd:mmspassword1234567890123\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n"
        "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:1\r\n"
        "a=sctp-port:5000\r\n"
        "a=max-message-size:4096\r\n";

    CHECK(tailrtc_sdp_parse_offer(small_mms_offer, &offer) == 0);
    CHECK(offer.has_application == 1 && offer.max_message_size == 4096u);

    const char *zero_mms_offer =
        "v=0\r\n"
        "o=- 782 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0 1\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:mmsuf\r\n"
        "a=ice-pwd:mmspassword1234567890123\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:0\r\n"
        "a=recvonly\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n"
        "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:1\r\n"
        "a=sctp-port:5000\r\n"
        "a=max-message-size:0\r\n";

    CHECK(tailrtc_sdp_parse_offer(zero_mms_offer, &offer) == 0);
    CHECK(offer.has_application == 1 && offer.max_message_size == TAILRTC_SCTP_MAX_MSG_SIZE);

    /* RFC 8843 §7.3.1: preserve offer's a=group:BUNDLE tag order even when a bundle-only
     * audio m-section precedes video in m-line order */
    const char *bundle_order_offer =
        "v=0\r\n"
        "o=- 783 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE v a\r\n"
        "m=audio 0 UDP/TLS/RTP/SAVPF 111\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=mid:a\r\n"
        "a=bundle-only\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:orduf\r\n"
        "a=ice-pwd:ordpassword1234567890123\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=setup:actpass\r\n"
        "a=mid:v\r\n"
        "a=recvonly\r\n"
        "a=rtcp-mux\r\n"
        "a=rtpmap:104 H264/90000\r\n"
        "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n";

    CHECK(tailrtc_sdp_parse_offer(bundle_order_offer, &offer) == 0);
    CHECK(offer.has_video == 1 && strcmp(offer.video_mid, "v") == 0 && offer.video_mline_idx == 1);
    CHECK(offer.has_audio == 1 && strcmp(offer.audio_mid, "a") == 0 && offer.audio_mline_idx == 0);
    ap.offer = &offer;
    ap.accept_audio = 1;
    ap.accept_application = 0;
    ap.local_port = 40123;
    CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "a=group:BUNDLE v a\r\n") != NULL);
    CHECK(strstr(answer, "m=audio 40123 UDP/TLS/RTP/SAVPF 111\r\n") != NULL);
    CHECK(strstr(answer, "m=video 40123 UDP/TLS/RTP/SAVPF 104\r\n") != NULL);
    CHECK(strstr(answer, "a=fmtp:111 minptime=10;useinbandfec=1;stereo=1;sprop-stereo=1\r\n") != NULL);

    /* Opus stereo answer formatting & direction helper coverage */
    {
        const char *chrome_default_offer =
            "v=0\r\n"
            "o=- 784 2 IN IP4 127.0.0.1\r\n"
            "s=-\r\n"
            "t=0 0\r\n"
            "a=group:BUNDLE 0 1\r\n"
            "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
            "c=IN IP4 0.0.0.0\r\n"
            "a=ice-ufrag:stuf\r\n"
            "a=ice-pwd:stpassword12345678901234\r\n"
            "a=fingerprint:sha-256 AA:BB:CC\r\n"
            "a=setup:actpass\r\n"
            "a=mid:0\r\n"
            "a=recvonly\r\n"
            "a=rtcp-mux\r\n"
            "a=rtpmap:104 H264/90000\r\n"
            "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n"
            "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
            "c=IN IP4 0.0.0.0\r\n"
            "a=mid:1\r\n"
            "a=recvonly\r\n"
            "a=rtcp-mux\r\n"
            "a=rtpmap:111 opus/48000/2\r\n"
            "a=fmtp:111 minptime=10;useinbandfec=1\r\n";

        CHECK(tailrtc_sdp_parse_offer(chrome_default_offer, &offer) == 0);
        CHECK(tailrtc_sdp_audio_send_enabled(&offer) == 1);
        ap.offer = &offer;
        ap.accept_audio = 1;
        CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
        CHECK(strstr(answer, "a=fmtp:111 minptime=10;useinbandfec=1;stereo=1;sprop-stereo=1\r\n") != NULL);

        /* Explicit stereo=0 preserved while sprop-stereo=0 is rewritten to sprop-stereo=1 */
        snprintf(offer.audio_fmtp, sizeof(offer.audio_fmtp),
                 " minptime=10 ; stereo=0 ; sprop-stereo=0 ; useinbandfec=1 ; ");
        CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
        CHECK(strstr(answer, "a=fmtp:111 minptime=10;stereo=0;sprop-stereo=1;useinbandfec=1\r\n") != NULL);

        /* Trailing spaces around stereo=1 parsed cleanly */
        const char *spaced_stereo_offer =
            "v=0\r\n"
            "o=- 785 2 IN IP4 127.0.0.1\r\n"
            "s=-\r\n"
            "t=0 0\r\n"
            "a=group:BUNDLE 0 1\r\n"
            "m=video 9 UDP/TLS/RTP/SAVPF 104\r\n"
            "c=IN IP4 0.0.0.0\r\n"
            "a=ice-ufrag:spuf\r\n"
            "a=ice-pwd:sppassword12345678901234\r\n"
            "a=fingerprint:sha-256 AA:BB:CC\r\n"
            "a=setup:actpass\r\n"
            "a=mid:0\r\n"
            "a=recvonly\r\n"
            "a=rtcp-mux\r\n"
            "a=rtpmap:104 H264/90000\r\n"
            "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n"
            "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
            "c=IN IP4 0.0.0.0\r\n"
            "a=mid:1\r\n"
            "a=sendrecv\r\n"
            "a=rtcp-mux\r\n"
            "a=rtpmap:111 opus/48000/2\r\n"
            "a=fmtp:111 minptime=10; stereo=1 \t; useinbandfec=1\r\n";
        CHECK(tailrtc_sdp_parse_offer(spaced_stereo_offer, &offer) == 0);
        CHECK(offer.audio_stereo == 1);
        CHECK(tailrtc_sdp_audio_send_enabled(&offer) == 1);

        /* Direction helper enforces recvonly/sendrecv only */
        offer.msections[offer.audio_mline_idx].direction = TAILRTC_DIR_INACTIVE;
        CHECK(tailrtc_sdp_audio_send_enabled(&offer) == 0);
        offer.msections[offer.audio_mline_idx].direction = TAILRTC_DIR_SENDONLY;
        CHECK(tailrtc_sdp_audio_send_enabled(&offer) == 0);
        offer.msections[offer.audio_mline_idx].direction = TAILRTC_DIR_RECVONLY;
        CHECK(tailrtc_sdp_audio_send_enabled(&offer) == 1);
    }

    /* HEVC Main10 (profile-id=2) negotiation and SDR fallback */
    {
        const char *hevc_dual_offer =
            "v=0\r\n"
            "o=- 786 2 IN IP4 127.0.0.1\r\n"
            "s=-\r\n"
            "t=0 0\r\n"
            "a=group:BUNDLE 0\r\n"
            "m=video 9 UDP/TLS/RTP/SAVPF 114 115 116 117 104\r\n"
            "c=IN IP4 0.0.0.0\r\n"
            "a=ice-ufrag:hdru\r\n"
            "a=ice-pwd:hdrpassword1234567890123\r\n"
            "a=fingerprint:sha-256 AA:BB:CC\r\n"
            "a=setup:actpass\r\n"
            "a=mid:0\r\n"
            "a=recvonly\r\n"
            "a=rtcp-mux\r\n"
            "a=rtpmap:114 H265/90000\r\n"
            "a=fmtp:114 level-id=120;profile-id=1;tier-flag=0;tx-mode=SRST\r\n"
            "a=rtpmap:115 rtx/90000\r\n"
            "a=fmtp:115 apt=114\r\n"
            "a=rtpmap:116 H265/90000\r\n"
            "a=fmtp:116 level-id=120;profile-id=2;tier-flag=0;tx-mode=SRST\r\n"
            "a=rtpmap:117 rtx/90000\r\n"
            "a=fmtp:117 apt=116\r\n"
            "a=rtpmap:104 H264/90000\r\n"
            "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n";

        CHECK(tailrtc_sdp_parse_offer_ex(hevc_dual_offer, "H265", &offer) == 0);
        CHECK(offer.video_codec == TAILRTC_CODEC_H265 && offer.video_pt == 114 && offer.rtx_pt == 115);
        CHECK(offer.h265_profile_id == 1);

        CHECK(tailrtc_sdp_parse_offer_ex(hevc_dual_offer, "H265-MAIN10", &offer) == 0);
        CHECK(offer.video_codec == TAILRTC_CODEC_H265 && offer.video_pt == 116 && offer.rtx_pt == 117);
        CHECK(offer.h265_profile_id == 2);
        ap.offer = &offer;
        ap.rtx_ssrc = 0x33334444u;
        ap.accept_audio = 0;
        ap.accept_application = 0;
        CHECK(tailrtc_sdp_generate_answer(&ap, answer, sizeof(answer)) == 0);
        CHECK(strstr(answer, "a=rtpmap:116 H265/90000\r\n") != NULL);
        CHECK(strstr(answer, "a=fmtp:116 level-id=120;profile-id=2;tier-flag=0;tx-mode=SRST\r\n") != NULL);
        CHECK(strstr(answer, "a=fmtp:117 apt=116\r\n") != NULL);

        const char *hevc_sdr_only =
            "v=0\r\n"
            "o=- 787 2 IN IP4 127.0.0.1\r\n"
            "s=-\r\n"
            "t=0 0\r\n"
            "a=group:BUNDLE 0\r\n"
            "m=video 9 UDP/TLS/RTP/SAVPF 114 104\r\n"
            "c=IN IP4 0.0.0.0\r\n"
            "a=ice-ufrag:sdru\r\n"
            "a=ice-pwd:sdrpassword1234567890123\r\n"
            "a=fingerprint:sha-256 AA:BB:CC\r\n"
            "a=setup:actpass\r\n"
            "a=mid:0\r\n"
            "a=recvonly\r\n"
            "a=rtcp-mux\r\n"
            "a=rtpmap:114 H265/90000\r\n"
            "a=fmtp:114 level-id=120;profile-id=1;tier-flag=0;tx-mode=SRST\r\n"
            "a=rtpmap:104 H264/90000\r\n"
            "a=fmtp:104 packetization-mode=1;profile-level-id=640032\r\n";

        CHECK(tailrtc_sdp_parse_offer_ex(hevc_sdr_only, "H265-MAIN10", &offer) == 0);
        CHECK(offer.video_codec == TAILRTC_CODEC_H265 && offer.video_pt == 114 && offer.h265_profile_id == 1);
    }

    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\na=mid:0\ra=ice-ufrag:evil\r\n"
        "a=ice-ufrag:u\r\na=ice-pwd:p\r\na=fingerprint:sha-256 AA\r\na=rtpmap:102 H264/90000\r\na=fmtp:102 packetization-mode=1\r\n", &offer) < 0);
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\na=ice-ufrag:u\x01x\r\na=ice-pwd:p\r\n"
        "a=fingerprint:sha-256 AA\r\na=rtpmap:102 H264/90000\r\na=fmtp:102 packetization-mode=1\r\n", &offer) < 0);
    CHECK(tailrtc_sdp_parse_offer(
        "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\na=ice-ufrag:u\r\na=ice-pwd:p\r\n"
        "a=fingerprint:sha-256 AA\r\na=rtpmap:102 H264/90000\r\na=fmtp:102 packetization-mode=99999999999999\r\n", &offer) < 0);
    CHECK(tailrtc_sdp_parse_offer_ex(
        "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 114 115\r\na=ice-ufrag:u\r\na=ice-pwd:p\r\n"
        "a=fingerprint:sha-256 AA\r\na=rtpmap:114 H265/90000\r\na=fmtp:114 profile-id=99999999999999\r\n"
        "a=rtpmap:115 rtx/90000\r\na=fmtp:115 apt=128\r\n", "H265", &offer) == 0);
    CHECK(offer.h265_profile_id == 0 && offer.rtx_pt == 0);

    printf("test_sdp: PASS\n");
    return 0;
}
