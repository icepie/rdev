#include "tailrtc_internal.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int str_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int str_starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static void copy_str(char *dst, size_t dst_cap, const char *src, size_t src_len)
{
    if (dst_cap == 0) {
        return;
    }
    size_t n = src_len < (dst_cap - 1) ? src_len : (dst_cap - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

typedef struct sdp_pt_entry_s {
    int is_h264;
    int is_h265;
    int is_rtx;
    uint8_t pt;
    int rtx_apt; /* -1 if unset */
    int packetization_mode;
    int h265_profile_id;
    int h265_level_id;
    int h265_max_recv_level_id;
    char profile_level_id[16];
    char raw_fmtp[128];
    int fb_nack;
    int fb_nack_pli;
    int fb_ccm_fir;
    int fb_transport_cc;
} sdp_pt_entry_t;

static int score_h264_entry(const sdp_pt_entry_t *e)
{
    int score = 0;
    if (e->packetization_mode == 1) {
        score += 1000;
    }
    /* Prefer High / Constrained High (6400xx / 640cxx) > Main (4d00xx) > Constrained Baseline (42e0xx) > Baseline */
    if (strncasecmp(e->profile_level_id, "6400", 4) == 0 ||
        strncasecmp(e->profile_level_id, "640c", 4) == 0) {
        score += 500;
    } else if (strncasecmp(e->profile_level_id, "4d00", 4) == 0 ||
               strncasecmp(e->profile_level_id, "4d40", 4) == 0) {
        score += 300;
    } else if (strncasecmp(e->profile_level_id, "42e0", 4) == 0) {
        score += 200;
    } else if (e->profile_level_id[0] != '\0') {
        score += 100;
    }
    /* Prefer higher level (last two hex digits) */
    if (strlen(e->profile_level_id) == 6) {
        unsigned int level = (unsigned int)strtoul(e->profile_level_id + 4, NULL, 16);
        score += (int)(level & 0xFFu);
    }
    return score;
}

static int score_h265_entry(const sdp_pt_entry_t *e, int prefer_main10)
{
    int score = 100;
    if (prefer_main10) {
        if (e->h265_profile_id == 2) {
            score += 500;
        } else if (e->h265_profile_id == 1) {
            score += 200;
        } else if (e->h265_profile_id == 0) {
            score += 100;
        }
    } else {
        if (e->h265_profile_id == 1) {
            score += 500;
        } else if (e->h265_profile_id == 0) {
            score += 200;
        }
    }
    int level = e->h265_max_recv_level_id > 0 ? e->h265_max_recv_level_id : e->h265_level_id;
    if (level > 0) {
        score += level;
    }
    return score;
}

static int parse_positive_u8(const char *s, size_t len)
{
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        len--;
    }
    if (len == 0) {
        return 0;
    }
    unsigned int val = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return 0;
        }
        val = val * 10u + (unsigned int)(s[i] - '0');
        if (val > 255u) {
            return 0;
        }
    }
    return (int)val;
}

static int parse_bounded_int(const char *s, size_t len, long min_val, long max_val, int *out_val)
{
    while (len > 0 && (*s == ' ' || *s == '\t')) {
        s++;
        len--;
    }
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t')) {
        len--;
    }
    if (len == 0 || len >= 32u || s[0] < '0' || s[0] > '9') {
        return 0;
    }
    char tmp[32];
    memcpy(tmp, s, len);
    tmp[len] = '\0';
    errno = 0;
    char *endptr = NULL;
    long val = strtol(tmp, &endptr, 10);
    if (errno != 0 || endptr != tmp + len || val < min_val || val > max_val) {
        return 0;
    }
    *out_val = (int)val;
    return 1;
}

static int sdp_line_has_control_char(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c < 0x20u && c != '\t') || c == 0x7Fu) {
            return 1;
        }
    }
    return 0;
}

static void parse_fmtp_params(const char *params, sdp_pt_entry_t *entry)
{
    copy_str(entry->raw_fmtp, sizeof(entry->raw_fmtp), params, strlen(params));

    const char *p = params;
    while (*p) {
        while (*p == ' ' || *p == ';') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *semi = strchr(p, ';');
        size_t tok_len = semi ? (size_t)(semi - p) : strlen(p);
        if (tok_len > 19 && strncasecmp(p, "packetization-mode=", 19) == 0) {
            int pm = 0;
            if (parse_bounded_int(p + 19, tok_len - 19, 0, 2, &pm)) {
                entry->packetization_mode = pm;
            }
        } else if (tok_len > 17 && strncasecmp(p, "profile-level-id=", 17) == 0) {
            size_t val_len = tok_len - 17;
            while (val_len > 0 && isspace((unsigned char)p[17 + val_len - 1])) {
                val_len--;
            }
            copy_str(entry->profile_level_id, sizeof(entry->profile_level_id), p + 17, val_len);
            for (size_t i = 0; entry->profile_level_id[i]; i++) {
                entry->profile_level_id[i] = (char)tolower((unsigned char)entry->profile_level_id[i]);
            }
        } else if (tok_len > 4 && strncasecmp(p, "apt=", 4) == 0) {
            int apt = -1;
            if (parse_bounded_int(p + 4, tok_len - 4, 0, 127, &apt)) {
                entry->rtx_apt = apt;
            }
        } else if (tok_len > 11 && strncasecmp(p, "profile-id=", 11) == 0) {
            int pid = 0;
            if (parse_bounded_int(p + 11, tok_len - 11, 0, 31, &pid)) {
                entry->h265_profile_id = pid;
            }
        } else if (tok_len > 9 && strncasecmp(p, "level-id=", 9) == 0) {
            int lvl = parse_positive_u8(p + 9, tok_len - 9);
            if (lvl > 0) {
                entry->h265_level_id = lvl;
            }
        } else if (tok_len > 18 && strncasecmp(p, "max-recv-level-id=", 18) == 0) {
            int lvl = parse_positive_u8(p + 18, tok_len - 18);
            if (lvl > 0) {
                entry->h265_max_recv_level_id = lvl;
            }
        }
        if (!semi) {
            break;
        }
        p = semi + 1;
    }
}

static void parse_rtcp_fb(const char *fb, sdp_pt_entry_t *entry)
{
    while (*fb == ' ' || *fb == '\t') {
        fb++;
    }
    if (str_eq_ci(fb, "nack")) {
        entry->fb_nack = 1;
    } else if (str_eq_ci(fb, "nack pli")) {
        entry->fb_nack_pli = 1;
    } else if (str_eq_ci(fb, "ccm fir")) {
        entry->fb_ccm_fir = 1;
    } else if (str_eq_ci(fb, "transport-cc")) {
        entry->fb_transport_cc = 1;
    }
}

static void parse_candidate_line(const char *val, tailrtc_sdp_offer_t *out)
{
    if (out->candidate_count >= TAILRTC_MAX_CANDIDATES) {
        return;
    }
    char foundation[64], transport[16], ip[64], typ_kw[16], cand_type[32];
    unsigned int component = 0, priority = 0, port = 0;
    if (sscanf(val, "%63s %u %15s %u %63s %u %15s %31s",
               foundation, &component, transport, &priority, ip, &port, typ_kw, cand_type) < 8) {
        return;
    }
    if (component != 1 || !str_eq_ci(transport, "udp") || port == 0 || port > 65535) {
        return;
    }
    struct in_addr addr4;
    struct in6_addr addr6;
    if (inet_pton(AF_INET, ip, &addr4) != 1 && inet_pton(AF_INET6, ip, &addr6) != 1) {
        return;
    }
    for (size_t i = 0; i < out->candidate_count; i++) {
        if (out->candidates[i].port == (uint16_t)port && strcmp(out->candidates[i].ip, ip) == 0) {
            return;
        }
    }
    tailrtc_sdp_candidate_t *c = &out->candidates[out->candidate_count++];
    copy_str(c->ip, sizeof(c->ip), ip, strlen(ip));
    c->port = (uint16_t)port;
}

static int mid_in_bundle(const char *mid, const char bundle_mids[][32], size_t count)
{
    if (!mid || mid[0] == '\0') {
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        if (strcmp(mid, bundle_mids[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static void parse_bundle_group(const char *val, char bundle_mids[][32], size_t *count)
{
    const char *p = val;
    while (*p && *count < TAILRTC_MAX_MSECTIONS) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;
        while (*p && *p != ' ' && *p != '\t') {
            p++;
        }
        size_t tlen = (size_t)(p - start);
        if (tlen > 0) {
            copy_str(bundle_mids[*count], 32u, start, tlen);
            (*count)++;
        }
    }
}

static int parse_direction_attr(const char *line, tailrtc_sdp_dir_t *out_dir)
{
    if (strcmp(line, "a=sendrecv") == 0) {
        *out_dir = TAILRTC_DIR_SENDRECV;
        return 1;
    }
    if (strcmp(line, "a=recvonly") == 0) {
        *out_dir = TAILRTC_DIR_RECVONLY;
        return 1;
    }
    if (strcmp(line, "a=sendonly") == 0) {
        *out_dir = TAILRTC_DIR_SENDONLY;
        return 1;
    }
    if (strcmp(line, "a=inactive") == 0) {
        *out_dir = TAILRTC_DIR_INACTIVE;
        return 1;
    }
    return 0;
}

int tailrtc_sdp_parse_offer_ex(const char *sdp, const char *preferred_codec, tailrtc_sdp_offer_t *out)
{
    if (!sdp || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->remote_setup = TAILRTC_SETUP_ACTPASS;
    out->video_mline_idx = -1;
    out->audio_mline_idx = -1;
    out->app_mline_idx = -1;

    /* Pass 1: collect BUNDLE group mids, session default direction, and m-section metadata
     * (including mid, port, a=bundle-only, and per-m-section direction). */
    tailrtc_sdp_dir_t session_dir = TAILRTC_DIR_SENDRECV;
    int cur_msection_idx = -1;

    const char *p = sdp;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (eol && len > 0 && p[len - 1] == '\r') {
            len--;
        }
        if (sdp_line_has_control_char(p, len)) {
            return -2;
        }
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) {
            len--;
        }

        char line[1024];
        copy_str(line, sizeof(line), p, len);

        if (str_starts_with(line, "m=")) {
            unsigned int port = 0;
            char kind[16] = {0}, proto[32] = {0}, first_fmt[32] = {0};
            if (out->msection_count < TAILRTC_MAX_MSECTIONS &&
                sscanf(line + 2, "%15s %u %31s %31s", kind, &port, proto, first_fmt) >= 4) {
                cur_msection_idx = (int)out->msection_count++;
                tailrtc_sdp_msection_t *ms = &out->msections[cur_msection_idx];
                copy_str(ms->kind, sizeof(ms->kind), kind, strlen(kind));
                copy_str(ms->proto, sizeof(ms->proto), proto, strlen(proto));
                copy_str(ms->first_fmt, sizeof(ms->first_fmt), first_fmt, strlen(first_fmt));
                ms->port = (uint16_t)(port > 65535u ? 65535u : port);
                ms->bundle_only = 0;
                ms->direction = session_dir;
            } else {
                cur_msection_idx = -1;
            }
        } else if (cur_msection_idx < 0) {
            if (str_starts_with(line, "a=group:BUNDLE ")) {
                parse_bundle_group(line + 15, out->bundle_mids, &out->bundle_mid_count);
            } else {
                tailrtc_sdp_dir_t d;
                if (parse_direction_attr(line, &d)) {
                    session_dir = d;
                }
            }
        } else {
            tailrtc_sdp_msection_t *ms = &out->msections[cur_msection_idx];
            if (str_starts_with(line, "a=mid:")) {
                const char *val = line + 6;
                copy_str(ms->mid, sizeof(ms->mid), val, strlen(val));
            } else if (strcmp(line, "a=bundle-only") == 0) {
                ms->bundle_only = 1;
            } else {
                tailrtc_sdp_dir_t d;
                if (parse_direction_attr(line, &d)) {
                    ms->direction = d;
                }
            }
        }

        if (!eol) {
            break;
        }
        p = eol + 1;
    }

    /* Select exact active m-section indices (RFC 8843 §7.2: port == 0 with a=bundle-only
     * in a BUNDLE group is active; port == 0 without a=bundle-only is rejected). */
    for (size_t i = 0; i < out->msection_count; i++) {
        const tailrtc_sdp_msection_t *ms = &out->msections[i];
        int is_active = (ms->port > 0u) ||
                        (ms->bundle_only && mid_in_bundle(ms->mid, out->bundle_mids, out->bundle_mid_count));
        if (!is_active) {
            continue;
        }
        if (strcmp(ms->kind, "video") == 0 && out->video_mline_idx < 0) {
            out->video_mline_idx = (int)i;
            out->has_video = 1;
            copy_str(out->video_mid, sizeof(out->video_mid), ms->mid, strlen(ms->mid));
        } else if (strcmp(ms->kind, "audio") == 0 && out->audio_mline_idx < 0) {
            out->audio_mline_idx = (int)i;
            copy_str(out->audio_mid, sizeof(out->audio_mid), ms->mid, strlen(ms->mid));
        } else if (strcmp(ms->kind, "application") == 0 && out->app_mline_idx < 0 &&
                   str_eq_ci(ms->proto, "UDP/DTLS/SCTP") &&
                   str_eq_ci(ms->first_fmt, "webrtc-datachannel")) {
            out->app_mline_idx = (int)i;
            out->has_application = 1;
            out->sctp_port = 5000u;
            out->max_message_size = 65536u; /* RFC 8841 §6.1 default when omitted */
            copy_str(out->app_mid, sizeof(out->app_mid), ms->mid, strlen(ms->mid));
        }
    }

    sdp_pt_entry_t pt_table[128];
    memset(pt_table, 0, sizeof(pt_table));
    for (int i = 0; i < 128; i++) {
        pt_table[i].rtx_apt = -1;
    }
    sdp_pt_entry_t wildcard_fb;
    memset(&wildcard_fb, 0, sizeof(wildcard_fb));

    int audio_opus_pt = -1;
    char audio_fmtp_table[128][128];
    memset(audio_fmtp_table, 0, sizeof(audio_fmtp_table));

    /* Pass 2: parse session/transport attributes and selected m-section attributes */
    size_t m_cursor = 0;
    cur_msection_idx = -1;
    int in_video = 0;
    int in_audio = 0;
    int in_app = 0;

    p = sdp;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (eol && len > 0 && p[len - 1] == '\r') {
            len--;
        }
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) {
            len--;
        }

        char line[1024];
        copy_str(line, sizeof(line), p, len);

        if (str_starts_with(line, "m=")) {
            unsigned int port = 0;
            char kind[16] = {0}, proto[32] = {0}, first_fmt[32] = {0};
            if (m_cursor < out->msection_count &&
                sscanf(line + 2, "%15s %u %31s %31s", kind, &port, proto, first_fmt) >= 4) {
                cur_msection_idx = (int)m_cursor++;
                in_video = (cur_msection_idx == out->video_mline_idx);
                in_audio = (cur_msection_idx == out->audio_mline_idx);
                in_app = (cur_msection_idx == out->app_mline_idx);
            } else {
                cur_msection_idx = -1;
                in_video = 0;
                in_audio = 0;
                in_app = 0;
            }
        } else if (str_starts_with(line, "a=ice-ufrag:")) {
            if (out->remote_ufrag[0] == '\0' || in_video) {
                size_t val_len = len - 12u;
                if (val_len == 0 || val_len > 256u) {
                    return -2;
                }
                copy_str(out->remote_ufrag, sizeof(out->remote_ufrag), p + 12, val_len);
            }
        } else if (str_starts_with(line, "a=ice-pwd:")) {
            if (out->remote_pwd[0] == '\0' || in_video) {
                size_t val_len = len - 10u;
                if (val_len == 0 || val_len > 256u) {
                    return -2;
                }
                copy_str(out->remote_pwd, sizeof(out->remote_pwd), p + 10, val_len);
            }
        } else if (str_starts_with(line, "a=fingerprint:sha-256 ") ||
                   str_starts_with(line, "a=fingerprint:SHA-256 ")) {
            if (out->remote_fingerprint[0] == '\0' || in_video) {
                copy_str(out->remote_fingerprint, sizeof(out->remote_fingerprint),
                         line + 22, strlen(line + 22));
                for (size_t i = 0; out->remote_fingerprint[i]; i++) {
                    out->remote_fingerprint[i] = (char)toupper((unsigned char)out->remote_fingerprint[i]);
                }
            }
        } else if (str_starts_with(line, "a=setup:")) {
            if (cur_msection_idx < 0 || in_video) {
                const char *val = line + 8;
                if (str_eq_ci(val, "active")) {
                    out->remote_setup = TAILRTC_SETUP_ACTIVE;
                } else if (str_eq_ci(val, "passive")) {
                    out->remote_setup = TAILRTC_SETUP_PASSIVE;
                } else {
                    out->remote_setup = TAILRTC_SETUP_ACTPASS;
                }
            }
        } else if (str_starts_with(line, "a=candidate:")) {
            parse_candidate_line(line + 12, out);
        } else if (in_audio) {
            if (str_starts_with(line, "a=rtpmap:")) {
                unsigned int pt = 0;
                char codec_clock[64] = {0};
                if (sscanf(line + 9, "%u %63s", &pt, codec_clock) == 2 && pt <= 127u) {
                    if (str_eq_ci(codec_clock, "opus/48000/2") && audio_opus_pt < 0) {
                        audio_opus_pt = (int)pt;
                    }
                }
            } else if (str_starts_with(line, "a=fmtp:")) {
                unsigned int pt = 0;
                const char *sp = strchr(line + 7, ' ');
                if (sp && sscanf(line + 7, "%u", &pt) == 1 && pt <= 127u) {
                    copy_str(audio_fmtp_table[pt], sizeof(audio_fmtp_table[pt]), sp + 1, strlen(sp + 1));
                }
            }
        } else if (in_app) {
            if (str_starts_with(line, "a=sctp-port:")) {
                unsigned int sport = 0;
                if (sscanf(line + 12, "%u", &sport) == 1 && sport > 0 && sport <= 65535u) {
                    out->sctp_port = (uint16_t)sport;
                }
            } else if (str_starts_with(line, "a=max-message-size:")) {
                char *endptr = NULL;
                unsigned long mms = strtoul(line + 19, &endptr, 10);
                if (endptr && endptr != line + 19 && *endptr == '\0') {
                    if (mms == 0UL || mms > TAILRTC_SCTP_MAX_MSG_SIZE) {
                        out->max_message_size = TAILRTC_SCTP_MAX_MSG_SIZE;
                    } else {
                        out->max_message_size = (uint32_t)mms;
                    }
                }
            }
        } else if (in_video) {
            if (strcmp(line, "a=rtcp-mux") == 0) {
                out->rtcp_mux = 1;
            } else if (str_starts_with(line, "a=extmap:")) {
                char id_tok[32] = {0}, uri[128] = {0};
                if (sscanf(line + 9, "%31s %127s", id_tok, uri) == 2) {
                    char *endptr = NULL;
                    unsigned long parsed_id = strtoul(id_tok, &endptr, 10);
                    if (endptr && endptr != id_tok && (*endptr == '\0' || *endptr == '/') &&
                        parsed_id >= 1 && parsed_id <= 14) {
                        if (strcmp(uri, "http://www.webrtc.org/experiments/rtp-hdrext/playout-delay") == 0) {
                            out->playout_delay_ext_id = (uint8_t)parsed_id;
                        } else if (strcmp(uri, "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01") == 0) {
                            out->twcc_ext_id = (uint8_t)parsed_id;
                        }
                    }
                }
            } else if (str_starts_with(line, "a=rtpmap:")) {
                unsigned int pt = 0;
                char codec_clock[64] = {0};
                if (sscanf(line + 9, "%u %63s", &pt, codec_clock) == 2 && pt <= 127u) {
                    if (str_eq_ci(codec_clock, "H264/90000")) {
                        pt_table[pt].is_h264 = 1;
                        pt_table[pt].pt = (uint8_t)pt;
                    } else if (str_eq_ci(codec_clock, "H265/90000") ||
                               str_eq_ci(codec_clock, "HEVC/90000")) {
                        pt_table[pt].is_h265 = 1;
                        pt_table[pt].pt = (uint8_t)pt;
                    } else if (str_eq_ci(codec_clock, "rtx/90000")) {
                        pt_table[pt].is_rtx = 1;
                        pt_table[pt].pt = (uint8_t)pt;
                    }
                }
            } else if (str_starts_with(line, "a=fmtp:")) {
                unsigned int pt = 0;
                const char *sp = strchr(line + 7, ' ');
                if (sp && sscanf(line + 7, "%u", &pt) == 1 && pt <= 127u) {
                    pt_table[pt].pt = (uint8_t)pt;
                    parse_fmtp_params(sp + 1, &pt_table[pt]);
                }
            } else if (str_starts_with(line, "a=rtcp-fb:")) {
                const char *val = line + 10;
                const char *sp = strchr(val, ' ');
                if (sp) {
                    if (val[0] == '*' && val + 1 == sp) {
                        parse_rtcp_fb(sp + 1, &wildcard_fb);
                    } else {
                        unsigned int pt = 0;
                        if (sscanf(val, "%u", &pt) == 1 && pt <= 127u) {
                            pt_table[pt].pt = (uint8_t)pt;
                            parse_rtcp_fb(sp + 1, &pt_table[pt]);
                        }
                    }
                }
            }
        }

        if (!eol) {
            break;
        }
        p = eol + 1;
    }

    if (!out->has_video || out->remote_ufrag[0] == '\0' || out->remote_pwd[0] == '\0' ||
        out->remote_fingerprint[0] == '\0') {
        return -2;
    }

    int prefer_main10 = 0;
    int want_h265 = 0;
    if (preferred_codec) {
        if (str_eq_ci(preferred_codec, "H265-MAIN10") || str_eq_ci(preferred_codec, "HEVC-MAIN10")) {
            prefer_main10 = 1;
            want_h265 = 1;
        } else if (str_eq_ci(preferred_codec, "H265") || str_eq_ci(preferred_codec, "HEVC")) {
            want_h265 = 1;
        }
    }

    /* Find best H.264 (packetization-mode=1) and best H.265 candidates */
    int best_h264_pt = -1;
    int best_h264_score = -1;
    int best_h265_pt = -1;
    int best_h265_score = -1;

    for (int pt = 0; pt < 128; pt++) {
        if (pt_table[pt].is_h264 && pt_table[pt].packetization_mode == 1) {
            int s = score_h264_entry(&pt_table[pt]);
            if (best_h264_pt < 0 || s > best_h264_score) {
                best_h264_score = s;
                best_h264_pt = pt;
            }
        }
        if (pt_table[pt].is_h265) {
            int s = score_h265_entry(&pt_table[pt], prefer_main10);
            if (best_h265_pt < 0 || s > best_h265_score) {
                best_h265_score = s;
                best_h265_pt = pt;
            }
        }
    }

    int chosen_pt = -1;
    if (want_h265 && best_h265_pt >= 0) {
        chosen_pt = best_h265_pt;
        out->video_codec = TAILRTC_CODEC_H265;
    } else if (best_h264_pt >= 0) {
        chosen_pt = best_h264_pt;
        out->video_codec = TAILRTC_CODEC_H264;
    } else if (best_h265_pt >= 0) {
        chosen_pt = best_h265_pt;
        out->video_codec = TAILRTC_CODEC_H265;
    } else {
        return -2;
    }

    const sdp_pt_entry_t *sel = &pt_table[chosen_pt];
    out->video_pt = sel->pt;
    out->fb_nack = sel->fb_nack || wildcard_fb.fb_nack;
    out->fb_nack_pli = sel->fb_nack_pli || wildcard_fb.fb_nack_pli;
    out->fb_ccm_fir = sel->fb_ccm_fir || wildcard_fb.fb_ccm_fir;
    out->fb_transport_cc = sel->fb_transport_cc || wildcard_fb.fb_transport_cc;
    copy_str(out->video_fmtp, sizeof(out->video_fmtp), sel->raw_fmtp, strlen(sel->raw_fmtp));

    if (out->video_codec == TAILRTC_CODEC_H264) {
        out->h264_pt = sel->pt;
        out->h264_packetization_mode = sel->packetization_mode;
        if (sel->profile_level_id[0] != '\0') {
            copy_str(out->h264_profile_level_id, sizeof(out->h264_profile_level_id),
                     sel->profile_level_id, strlen(sel->profile_level_id));
        } else {
            copy_str(out->h264_profile_level_id, sizeof(out->h264_profile_level_id), "42e01f", 6);
        }
    } else if (out->video_codec == TAILRTC_CODEC_H265) {
        out->h265_profile_id = sel->h265_profile_id;
    }

    /* Find matching RTX payload type (apt == chosen_pt) */
    for (int pt = 0; pt < 128; pt++) {
        if (pt_table[pt].is_rtx && pt_table[pt].rtx_apt == chosen_pt) {
            out->rtx_pt = (uint8_t)pt;
            break;
        }
    }

    if (out->video_mid[0] == '\0') {
        copy_str(out->video_mid, sizeof(out->video_mid), "0", 1);
    }

    if (out->audio_mline_idx >= 0) {
        if (out->audio_mid[0] == '\0') {
            copy_str(out->audio_mid, sizeof(out->audio_mid), "1", 1);
        }
        if (audio_opus_pt >= 0) {
            out->audio_pt = (uint8_t)audio_opus_pt;
            if (audio_fmtp_table[audio_opus_pt][0] != '\0') {
                copy_str(out->audio_fmtp, sizeof(out->audio_fmtp),
                         audio_fmtp_table[audio_opus_pt], strlen(audio_fmtp_table[audio_opus_pt]));
                /* Check if stereo=1 or sprop-stereo=1 was offered */
                const char *fp = out->audio_fmtp;
                while (*fp) {
                    while (*fp == ' ' || *fp == '\t' || *fp == ';') fp++;
                    const char *semi = strchr(fp, ';');
                    size_t tlen = semi ? (size_t)(semi - fp) : strlen(fp);
                    while (tlen > 0 && (fp[tlen - 1] == ' ' || fp[tlen - 1] == '\t')) {
                        tlen--;
                    }
                    if ((tlen == 8u && strncasecmp(fp, "stereo=1", 8) == 0) ||
                        (tlen == 14u && strncasecmp(fp, "sprop-stereo=1", 14) == 0)) {
                        out->audio_stereo = 1;
                    }
                    if (!semi) break;
                    fp = semi + 1;
                }
            }
            /* TailRTC is a sendonly media host: only enable audio sending when the peer
             * is willing to receive (recvonly or sendrecv). */
            tailrtc_sdp_dir_t adir = out->msections[out->audio_mline_idx].direction;
            if (adir == TAILRTC_DIR_RECVONLY || adir == TAILRTC_DIR_SENDRECV) {
                out->has_audio = 1;
            }
        }
    }

    if (out->has_application && out->app_mid[0] == '\0') {
        copy_str(out->app_mid, sizeof(out->app_mid), "2", 1);
    }

    return 0;
}

int tailrtc_sdp_parse_offer(const char *sdp, tailrtc_sdp_offer_t *out)
{
    return tailrtc_sdp_parse_offer_ex(sdp, NULL, out);
}
