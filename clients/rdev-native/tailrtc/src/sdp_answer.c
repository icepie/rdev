#include "tailrtc_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static void copy_str(char *dst, size_t dst_cap, const char *src, size_t src_len)
{
    if (dst_cap == 0) {
        return;
    }
    size_t n = src_len < (dst_cap - 1) ? src_len : (dst_cap - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void sanitize_h265_fmtp(const char *src, char *dst, size_t dst_cap)
{
    if (dst_cap == 0) {
        return;
    }
    dst[0] = '\0';
    size_t pos = 0;
    const char *p = src;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *semi = strchr(p, ';');
        size_t tok_len = semi ? (size_t)(semi - p) : strlen(p);
        while (tok_len > 0 && (p[tok_len - 1] == ' ' || p[tok_len - 1] == '\t')) {
            tok_len--;
        }
        if (tok_len > 0) {
            const char *emit = p;
            size_t emit_len = tok_len;
            if (tok_len >= 19 && strncasecmp(p, "sprop-max-don-diff=", 19) == 0) {
                emit = "sprop-max-don-diff=0";
                emit_len = 20;
            }
            if (pos > 0 && pos + 1 < dst_cap) {
                dst[pos++] = ';';
            }
            size_t avail = (dst_cap - 1 > pos) ? (dst_cap - 1 - pos) : 0;
            size_t copy_n = emit_len < avail ? emit_len : avail;
            memcpy(dst + pos, emit, copy_n);
            pos += copy_n;
            dst[pos] = '\0';
        }
        if (!semi) {
            break;
        }
        p = semi + 1;
    }
}

static void format_opus_fmtp(const char *src, char *dst, size_t dst_cap)
{
    static const char kDefault[] = "minptime=10;useinbandfec=1;stereo=1;sprop-stereo=1";
    if (dst_cap == 0) {
        return;
    }
    dst[0] = '\0';
    if (!src || src[0] == '\0') {
        copy_str(dst, dst_cap, kDefault, sizeof(kDefault) - 1);
        return;
    }

    size_t pos = 0;
    int has_stereo = 0;
    int has_sprop_stereo = 0;
    const char *p = src;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *semi = strchr(p, ';');
        size_t tok_len = semi ? (size_t)(semi - p) : strlen(p);
        while (tok_len > 0 && (p[tok_len - 1] == ' ' || p[tok_len - 1] == '\t')) {
            tok_len--;
        }
        if (tok_len > 0) {
            const char *emit = p;
            size_t emit_len = tok_len;
            int skip = 0;
            if (tok_len >= 13 && strncasecmp(p, "sprop-stereo=", 13) == 0) {
                if (has_sprop_stereo) {
                    skip = 1;
                } else {
                    has_sprop_stereo = 1;
                    emit = "sprop-stereo=1";
                    emit_len = 14;
                }
            } else if (tok_len >= 7 && strncasecmp(p, "stereo=", 7) == 0) {
                if (has_stereo) {
                    skip = 1;
                } else {
                    has_stereo = 1;
                }
            }
            if (!skip) {
                if (pos > 0 && pos + 1 < dst_cap) {
                    dst[pos++] = ';';
                }
                size_t avail = (dst_cap - 1 > pos) ? (dst_cap - 1 - pos) : 0;
                size_t copy_n = emit_len < avail ? emit_len : avail;
                memcpy(dst + pos, emit, copy_n);
                pos += copy_n;
                dst[pos] = '\0';
            }
        }
        if (!semi) {
            break;
        }
        p = semi + 1;
    }

    if (pos == 0) {
        copy_str(dst, dst_cap, kDefault, sizeof(kDefault) - 1);
        return;
    }
    if (!has_stereo) {
        const char *add = ";stereo=1";
        size_t add_len = 9;
        size_t avail = (dst_cap - 1 > pos) ? (dst_cap - 1 - pos) : 0;
        size_t copy_n = add_len < avail ? add_len : avail;
        memcpy(dst + pos, add, copy_n);
        pos += copy_n;
        dst[pos] = '\0';
    }
    if (!has_sprop_stereo) {
        const char *add = ";sprop-stereo=1";
        size_t add_len = 15;
        size_t avail = (dst_cap - 1 > pos) ? (dst_cap - 1 - pos) : 0;
        size_t copy_n = add_len < avail ? add_len : avail;
        memcpy(dst + pos, add, copy_n);
        pos += copy_n;
        dst[pos] = '\0';
    }
}

int tailrtc_sdp_audio_send_enabled(const tailrtc_sdp_offer_t *offer)
{
    if (!offer || !offer->has_audio || offer->audio_pt == 0 ||
        offer->audio_mline_idx < 0 ||
        (size_t)offer->audio_mline_idx >= offer->msection_count) {
        return 0;
    }
    tailrtc_sdp_dir_t adir = offer->msections[offer->audio_mline_idx].direction;
    return (adir == TAILRTC_DIR_RECVONLY || adir == TAILRTC_DIR_SENDRECV) ? 1 : 0;
}

static int append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *pos) {
        return -1;
    }
    *pos += (size_t)n;
    return 0;
}

static int append_msection_transport(char *buf,
                                     size_t cap,
                                     size_t *pos,
                                     const tailrtc_sdp_answer_params_t *params,
                                     const char *addr_type,
                                     const char *primary_ip,
                                     uint16_t answer_port,
                                     const char *setup_str,
                                     const char *mid,
                                     int include_rtcp)
{
    if (append_fmt(buf, cap, pos, "c=IN %s %s\r\n", addr_type, primary_ip) != 0) {
        return -1;
    }
    if (include_rtcp &&
        append_fmt(buf, cap, pos,
                   "a=rtcp:%u IN %s %s\r\n",
                   (unsigned)answer_port,
                   addr_type,
                   primary_ip) != 0) {
        return -1;
    }
    return append_fmt(buf, cap, pos,
                      "a=ice-ufrag:%s\r\n"
                      "a=ice-pwd:%s\r\n"
                      "a=ice-options:trickle\r\n"
                      "a=fingerprint:sha-256 %s\r\n"
                      "a=setup:%s\r\n"
                      "a=mid:%s\r\n",
                      params->local_ufrag,
                      params->local_pwd,
                      params->local_fingerprint,
                      setup_str,
                      mid);
}

static int append_candidates_once(char *buf,
                                  size_t cap,
                                  size_t *pos,
                                  const tailrtc_sdp_answer_params_t *params,
                                  uint16_t answer_port,
                                  int *emitted_candidates)
{
    if (!*emitted_candidates) {
        *emitted_candidates = 1;
        for (size_t c = 0; c < params->host_ip_count; c++) {
            if (!params->host_ips[c] || params->host_ips[c][0] == '\0') {
                continue;
            }
            uint32_t prio = 2122260223u - (uint32_t)(c * 256u);
            if (append_fmt(buf, cap, pos,
                           "a=candidate:%zu 1 udp %u %s %u typ host generation 0\r\n",
                           c + 1,
                           (unsigned)prio,
                           params->host_ips[c],
                           (unsigned)answer_port) != 0) {
                return -1;
            }
        }
    }
    return append_fmt(buf, cap, pos, "a=end-of-candidates\r\n");
}

int tailrtc_sdp_generate_answer(const tailrtc_sdp_answer_params_t *params,
                                char *out_buf,
                                size_t out_cap)
{
    if (!params || !params->offer || !out_buf || out_cap < 256 ||
        params->host_ip_count == 0 || !params->host_ips[0]) {
        return -1;
    }

    const tailrtc_sdp_offer_t *offer = params->offer;
    const char *primary_ip = params->host_ips[0];
    struct in6_addr primary_v6;
    const char *primary_addr_type = (inet_pton(AF_INET6, primary_ip, &primary_v6) == 1) ? "IP6" : "IP4";
    const char *setup_str = params->local_is_dtls_server ? "passive" : "active";
    uint16_t answer_port = params->local_port ? params->local_port : 9u;
    int use_rtx = (offer->rtx_pt > 0 && params->rtx_ssrc != 0);
    int audio_is_inactive_offer = 0;
    if (offer->audio_mline_idx >= 0 && (size_t)offer->audio_mline_idx < offer->msection_count) {
        tailrtc_sdp_dir_t adir = offer->msections[offer->audio_mline_idx].direction;
        if (adir == TAILRTC_DIR_INACTIVE || adir == TAILRTC_DIR_SENDONLY) {
            audio_is_inactive_offer = 1;
        }
    }
    int accept_audio = (params->accept_audio && params->audio_ssrc != 0 &&
                        tailrtc_sdp_audio_send_enabled(offer));
    int accept_app = (params->accept_application && offer->has_application &&
                      offer->app_mline_idx >= 0);
    uint8_t vpt = offer->video_pt ? offer->video_pt : offer->h264_pt;
    const char *codec_name = (offer->video_codec == TAILRTC_CODEC_H265) ? "H265/90000" : "H264/90000";
    uint32_t sdp_ver = params->sdp_version >= 2u ? params->sdp_version : 2u;
    size_t pos = 0;

    /* Build BUNDLE group mid list preserving offer's a=group:BUNDLE tag order (RFC 8843 §7.3.1),
     * filtered to accepted MIDs, then appending any accepted MID not already listed. */
    const char *accepted_mids[TAILRTC_MAX_MSECTIONS];
    int accepted_emitted[TAILRTC_MAX_MSECTIONS];
    size_t accepted_count = 0;
    for (size_t i = 0; i < offer->msection_count; i++) {
        const tailrtc_sdp_msection_t *ms = &offer->msections[i];
        const char *mid = NULL;
        if ((int)i == offer->video_mline_idx) {
            mid = offer->video_mid;
        } else if ((int)i == offer->audio_mline_idx && (accept_audio || audio_is_inactive_offer)) {
            mid = offer->audio_mid[0] ? offer->audio_mid : ms->mid;
        } else if ((int)i == offer->app_mline_idx && accept_app) {
            mid = offer->app_mid;
        }
        if (mid && mid[0] != '\0' && accepted_count < TAILRTC_MAX_MSECTIONS) {
            accepted_mids[accepted_count] = mid;
            accepted_emitted[accepted_count] = 0;
            accepted_count++;
        }
    }

    char bundle_mids[256];
    size_t bpos = 0;
    bundle_mids[0] = '\0';
    for (size_t b = 0; b < offer->bundle_mid_count; b++) {
        for (size_t j = 0; j < accepted_count; j++) {
            if (!accepted_emitted[j] && strcmp(offer->bundle_mids[b], accepted_mids[j]) == 0) {
                accepted_emitted[j] = 1;
                if (append_fmt(bundle_mids, sizeof(bundle_mids), &bpos,
                               bpos > 0 ? " %s" : "%s", accepted_mids[j]) != 0) {
                    return -1;
                }
                break;
            }
        }
    }
    for (size_t j = 0; j < accepted_count; j++) {
        if (!accepted_emitted[j]) {
            accepted_emitted[j] = 1;
            if (append_fmt(bundle_mids, sizeof(bundle_mids), &bpos,
                           bpos > 0 ? " %s" : "%s", accepted_mids[j]) != 0) {
                return -1;
            }
        }
    }

    if (append_fmt(out_buf, out_cap, &pos,
                   "v=0\r\n"
                   "o=- 4219847261 %u IN IP4 127.0.0.1\r\n"
                   "s=-\r\n"
                   "t=0 0\r\n"
                   "a=group:BUNDLE %s\r\n"
                   "a=extmap-allow-mixed\r\n"
                   "a=msid-semantic: WMS desktop-video desktop-audio\r\n",
                   (unsigned)sdp_ver,
                   bundle_mids[0] ? bundle_mids : offer->video_mid) != 0) {
        return -1;
    }

    int emitted_candidates = 0;
    for (size_t i = 0; i < offer->msection_count; i++) {
        const tailrtc_sdp_msection_t *ms = &offer->msections[i];
        if ((int)i == offer->video_mline_idx) {
            const char *vdir = (ms->direction == TAILRTC_DIR_INACTIVE ||
                                ms->direction == TAILRTC_DIR_SENDONLY)
                                   ? "inactive"
                                   : "sendonly";
            if (use_rtx) {
                if (append_fmt(out_buf, out_cap, &pos,
                               "m=video %u UDP/TLS/RTP/SAVPF %u %u\r\n",
                               (unsigned)answer_port,
                               (unsigned)vpt,
                               (unsigned)offer->rtx_pt) != 0) {
                    return -1;
                }
            } else {
                if (append_fmt(out_buf, out_cap, &pos,
                               "m=video %u UDP/TLS/RTP/SAVPF %u\r\n",
                               (unsigned)answer_port,
                               (unsigned)vpt) != 0) {
                    return -1;
                }
            }

            if (append_msection_transport(out_buf, out_cap, &pos, params,
                                          primary_addr_type, primary_ip, answer_port,
                                          setup_str, offer->video_mid, 1) != 0 ||
                append_fmt(out_buf, out_cap, &pos,
                           "a=%s\r\n"
                           "a=msid:desktop-video screen\r\n"
                           "a=rtcp-mux\r\n"
                           "a=rtcp-rsize\r\n"
                           "a=rtpmap:%u %s\r\n",
                           vdir,
                           (unsigned)vpt,
                           codec_name) != 0) {
                return -1;
            }
            if (offer->fb_ccm_fir) {
                if (append_fmt(out_buf, out_cap, &pos, "a=rtcp-fb:%u ccm fir\r\n", (unsigned)vpt) != 0) {
                    return -1;
                }
            }
            if (offer->fb_nack_pli) {
                if (append_fmt(out_buf, out_cap, &pos, "a=rtcp-fb:%u nack pli\r\n", (unsigned)vpt) != 0) {
                    return -1;
                }
            }

            if (offer->fb_nack && use_rtx) {
                if (append_fmt(out_buf, out_cap, &pos, "a=rtcp-fb:%u nack\r\n", (unsigned)vpt) != 0) {
                    return -1;
                }
            }
            if (offer->fb_transport_cc) {
                if (append_fmt(out_buf, out_cap, &pos, "a=rtcp-fb:%u transport-cc\r\n", (unsigned)vpt) != 0) {
                    return -1;
                }
            }

            if (offer->video_codec == TAILRTC_CODEC_H264) {
                if (append_fmt(out_buf, out_cap, &pos,
                               "a=fmtp:%u level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=%s\r\n",
                               (unsigned)vpt,
                               offer->h264_profile_level_id) != 0) {
                    return -1;
                }
            } else if (offer->video_fmtp[0] != '\0') {
                char sanitized_fmtp[sizeof(offer->video_fmtp) + 16];
                sanitize_h265_fmtp(offer->video_fmtp, sanitized_fmtp, sizeof(sanitized_fmtp));
                if (sanitized_fmtp[0] != '\0' &&
                    append_fmt(out_buf, out_cap, &pos,
                               "a=fmtp:%u %s\r\n",
                               (unsigned)vpt,
                               sanitized_fmtp) != 0) {
                    return -1;
                }
            }

            if (use_rtx) {
                if (append_fmt(out_buf, out_cap, &pos,
                               "a=rtpmap:%u rtx/90000\r\n"
                               "a=fmtp:%u apt=%u\r\n"
                               "a=ssrc-group:FID %u %u\r\n"
                               "a=ssrc:%u cname:tailrtc\r\n"
                               "a=ssrc:%u msid:desktop-video screen\r\n"
                               "a=ssrc:%u cname:tailrtc\r\n"
                               "a=ssrc:%u msid:desktop-video screen\r\n",
                               (unsigned)offer->rtx_pt,
                               (unsigned)offer->rtx_pt,
                               (unsigned)vpt,
                               (unsigned)params->video_ssrc,
                               (unsigned)params->rtx_ssrc,
                               (unsigned)params->video_ssrc,
                               (unsigned)params->video_ssrc,
                               (unsigned)params->rtx_ssrc,
                               (unsigned)params->rtx_ssrc) != 0) {
                    return -1;
                }
            } else {
                if (append_fmt(out_buf, out_cap, &pos,
                               "a=ssrc:%u cname:tailrtc\r\n"
                               "a=ssrc:%u msid:desktop-video screen\r\n",
                               (unsigned)params->video_ssrc,
                               (unsigned)params->video_ssrc) != 0) {
                    return -1;
                }
            }

            if (offer->playout_delay_ext_id >= 1u && offer->playout_delay_ext_id <= 14u) {
                if (append_fmt(out_buf, out_cap, &pos,
                               "a=extmap:%u http://www.webrtc.org/experiments/rtp-hdrext/playout-delay\r\n",
                               (unsigned)offer->playout_delay_ext_id) != 0) {
                    return -1;
                }
            }
            if (offer->twcc_ext_id >= 1u && offer->twcc_ext_id <= 14u) {
                if (append_fmt(out_buf, out_cap, &pos,
                               "a=extmap:%u http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01\r\n",
                               (unsigned)offer->twcc_ext_id) != 0) {
                    return -1;
                }
            }
            if (append_candidates_once(out_buf, out_cap, &pos, params,
                                       answer_port, &emitted_candidates) != 0) {
                return -1;
            }
        } else if ((int)i == offer->audio_mline_idx && accept_audio) {
            char afmtp[sizeof(offer->audio_fmtp) + 48];
            format_opus_fmtp(offer->audio_fmtp, afmtp, sizeof(afmtp));
            if (append_fmt(out_buf, out_cap, &pos,
                           "m=audio %u UDP/TLS/RTP/SAVPF %u\r\n",
                           (unsigned)answer_port,
                           (unsigned)offer->audio_pt) != 0 ||
                append_msection_transport(out_buf, out_cap, &pos, params,
                                          primary_addr_type, primary_ip, answer_port,
                                          setup_str, offer->audio_mid, 1) != 0 ||
                append_fmt(out_buf, out_cap, &pos,
                           "a=sendonly\r\n"
                           "a=msid:desktop-audio system-audio\r\n"
                           "a=rtcp-mux\r\n"
                           "a=rtpmap:%u opus/48000/2\r\n"
                           "a=fmtp:%u %s\r\n"
                           "a=ssrc:%u cname:tailrtc\r\n"
                           "a=ssrc:%u msid:desktop-audio system-audio\r\n",
                           (unsigned)offer->audio_pt,
                           (unsigned)offer->audio_pt,
                           afmtp,
                           (unsigned)params->audio_ssrc,
                           (unsigned)params->audio_ssrc) != 0 ||
                append_candidates_once(out_buf, out_cap, &pos, params,
                                       answer_port, &emitted_candidates) != 0) {
                return -1;
            }
        } else if ((int)i == offer->audio_mline_idx && audio_is_inactive_offer) {
            const char *amid = offer->audio_mid[0] ? offer->audio_mid : ms->mid;
            char fmt_str[32];
            if (offer->audio_pt > 0) {
                snprintf(fmt_str, sizeof(fmt_str), "%u", (unsigned)offer->audio_pt);
            } else {
                copy_str(fmt_str, sizeof(fmt_str), ms->first_fmt, strlen(ms->first_fmt));
            }
            if (append_fmt(out_buf, out_cap, &pos,
                           "m=audio %u %s %s\r\n",
                           (unsigned)answer_port,
                           ms->proto,
                           fmt_str) != 0 ||
                append_msection_transport(out_buf, out_cap, &pos, params,
                                          primary_addr_type, primary_ip, answer_port,
                                          setup_str, amid, 1) != 0 ||
                append_fmt(out_buf, out_cap, &pos,
                           "a=inactive\r\n"
                           "a=rtcp-mux\r\n") != 0) {
                return -1;
            }
            if (offer->audio_pt > 0) {
                if (append_fmt(out_buf, out_cap, &pos,
                               "a=rtpmap:%u opus/48000/2\r\n",
                               (unsigned)offer->audio_pt) != 0) {
                    return -1;
                }
            }
            if (append_candidates_once(out_buf, out_cap, &pos, params,
                                       answer_port, &emitted_candidates) != 0) {
                return -1;
            }
        } else if ((int)i == offer->app_mline_idx && accept_app) {
            uint16_t sport = offer->sctp_port ? offer->sctp_port : 5000u;
            if (append_fmt(out_buf, out_cap, &pos,
                           "m=application %u UDP/DTLS/SCTP webrtc-datachannel\r\n",
                           (unsigned)answer_port) != 0 ||
                append_msection_transport(out_buf, out_cap, &pos, params,
                                          primary_addr_type, primary_ip, answer_port,
                                          setup_str, offer->app_mid, 0) != 0 ||
                append_fmt(out_buf, out_cap, &pos,
                           "a=sctp-port:%u\r\n"
                           "a=max-message-size:262144\r\n",
                           (unsigned)sport) != 0 ||
                append_candidates_once(out_buf, out_cap, &pos, params,
                                       answer_port, &emitted_candidates) != 0) {
                return -1;
            }
        } else {
            char fallback_mid[24];
            snprintf(fallback_mid, sizeof(fallback_mid), "%zu", i);
            const char *mid = ms->mid[0] ? ms->mid : fallback_mid;
            if (append_fmt(out_buf, out_cap, &pos,
                           "m=%s 0 %s %s\r\n"
                           "c=IN IP4 0.0.0.0\r\n"
                           "a=mid:%s\r\n"
                           "a=inactive\r\n",
                           ms->kind,
                           ms->proto,
                           ms->first_fmt,
                           mid) != 0) {
                return -1;
            }
        }
    }

    return 0;
}
