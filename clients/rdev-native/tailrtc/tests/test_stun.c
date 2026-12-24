#include "tailrtc_internal.h"
#include "test_common.h"

#include <string.h>

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static void append_mi_sha1(uint8_t *buf, size_t *pos_io, const char *pwd)
{
    size_t pos = *pos_io;
    wr16(buf + 2, (uint16_t)(pos - 20u + 24u));
    uint8_t mi[20];
    CHECK(tailrtc_hmac_sha1((const uint8_t *)pwd, strlen(pwd), buf, pos, mi) == 0);
    wr16(buf + pos, 0x0008u);
    wr16(buf + pos + 2u, 20u);
    memcpy(buf + pos + 4u, mi, 20u);
    *pos_io = pos + 24u;
}

static void append_mi_sha256(uint8_t *buf, size_t *pos_io, const char *pwd)
{
    size_t pos = *pos_io;
    wr16(buf + 2, (uint16_t)(pos - 20u + 36u));
    uint8_t mi256[32];
    CHECK(tailrtc_hmac_sha256((const uint8_t *)pwd, strlen(pwd), buf, pos, mi256) == 0);
    wr16(buf + pos, 0x001Cu);
    wr16(buf + pos + 2u, 32u);
    memcpy(buf + pos + 4u, mi256, 32u);
    *pos_io = pos + 36u;
}

static void append_fingerprint(uint8_t *buf, size_t *pos_io)
{
    size_t pos = *pos_io;
    wr16(buf + 2, (uint16_t)(pos - 20u + 8u));
    uint32_t fp = tailrtc_crc32(buf, pos) ^ 0x5354554Eu;
    wr16(buf + pos, 0x8028u);
    wr16(buf + pos + 2u, 4u);
    wr32(buf + pos + 4u, fp);
    *pos_io = pos + 8u;
}

static size_t build_binding_response(const uint8_t tx_id[12],
                                     const char *pwd,
                                     int include_mi,
                                     int include_mi256,
                                     int include_fp,
                                     uint8_t *out)
{
    memset(out, 0, 160);
    wr16(out + 0, 0x0101u); /* Binding Success Response */
    wr32(out + 4, 0x2112A442u);
    memcpy(out + 8, tx_id, 12);

    size_t pos = 20;
    if (include_mi) {
        append_mi_sha1(out, &pos, pwd);
    }
    if (include_mi256) {
        append_mi_sha256(out, &pos, pwd);
    }
    if (include_fp) {
        append_fingerprint(out, &pos);
    } else {
        wr16(out + 2, (uint16_t)(pos - 20u));
    }
    return pos;
}

static size_t build_binding_error_response(const uint8_t tx_id[12],
                                           const char *pwd,
                                           int err_code,
                                           int include_mi,
                                           int include_fp,
                                           uint8_t *out)
{
    memset(out, 0, 160);
    wr16(out + 0, 0x0111u); /* Binding Error Response */
    wr32(out + 4, 0x2112A442u);
    memcpy(out + 8, tx_id, 12);

    size_t pos = 20;
    if (err_code > 0) {
        wr16(out + pos, 0x0009u); /* ERROR-CODE */
        wr16(out + pos + 2u, 4u);
        out[pos + 4u] = 0;
        out[pos + 5u] = 0;
        out[pos + 6u] = (uint8_t)(err_code / 100);
        out[pos + 7u] = (uint8_t)(err_code % 100);
        pos += 8u;
    }
    if (include_mi) {
        append_mi_sha1(out, &pos, pwd);
    }
    if (include_fp) {
        append_fingerprint(out, &pos);
    } else {
        wr16(out + 2, (uint16_t)(pos - 20u));
    }
    return pos;
}

static size_t build_sha256_only_request(const char *local_ufrag,
                                        const char *peer_ufrag,
                                        const char *local_pwd,
                                        const uint8_t tx_id[12],
                                        uint8_t *out)
{
    memset(out, 0, 256);
    wr16(out + 0, 0x0001u); /* Binding Request */
    wr32(out + 4, 0x2112A442u);
    memcpy(out + 8, tx_id, 12);

    size_t pos = 20;
    char uname[128];
    size_t ulen = strlen(local_ufrag);
    size_t plen = strlen(peer_ufrag);
    memcpy(uname, local_ufrag, ulen);
    uname[ulen] = ':';
    memcpy(uname + ulen + 1u, peer_ufrag, plen);
    size_t uname_len = ulen + 1u + plen;
    size_t uname_padded = (uname_len + 3u) & ~3u;

    wr16(out + pos, 0x0006u); /* USERNAME */
    wr16(out + pos + 2u, (uint16_t)uname_len);
    memcpy(out + pos + 4u, uname, uname_len);
    pos += 4u + uname_padded;

    append_mi_sha256(out, &pos, local_pwd);
    append_fingerprint(out, &pos);
    return pos;
}

int main(void)
{
    /* 1. Verify RFC 7983 + RFC 5761 demux */
    uint8_t stun_probe[4] = {0x00, 0x01, 0x00, 0x00};
    uint8_t dtls_probe[4] = {0x16, 0xFE, 0xFD, 0x00};
    uint8_t rtp_probe[4]  = {0x80, 0x60, 0x00, 0x01};
    uint8_t rtp_pt72[4]   = {0x80, 0x48, 0x00, 0x01}; /* M=0, PT=72 -> MUST be RTP, NOT RTCP */
    uint8_t rtcp_sr[4]    = {0x80, 0xC8, 0x00, 0x06}; /* PT=200 -> RTCP */
    uint8_t rtcp_192[4]   = {0x80, 0xC0, 0x00, 0x01}; /* PT=192 -> RTCP */
    uint8_t rtcp_223[4]   = {0x80, 0xDF, 0x00, 0x01}; /* PT=223 -> RTCP */
    uint8_t rtp_m_104[4]  = {0x80, 0xE8, 0x00, 0x01}; /* M=1, PT=104 (232) -> RTP */
    CHECK(tailrtc_demux_packet(stun_probe, sizeof(stun_probe)) == TAILRTC_PKT_STUN);
    CHECK(tailrtc_demux_packet(dtls_probe, sizeof(dtls_probe)) == TAILRTC_PKT_DTLS);
    CHECK(tailrtc_demux_packet(rtp_probe, sizeof(rtp_probe)) == TAILRTC_PKT_RTP);
    CHECK(tailrtc_demux_packet(rtp_pt72, sizeof(rtp_pt72)) == TAILRTC_PKT_RTP);
    CHECK(tailrtc_demux_packet(rtcp_sr, sizeof(rtcp_sr)) == TAILRTC_PKT_RTCP);
    CHECK(tailrtc_demux_packet(rtcp_192, sizeof(rtcp_192)) == TAILRTC_PKT_RTCP);
    CHECK(tailrtc_demux_packet(rtcp_223, sizeof(rtcp_223)) == TAILRTC_PKT_RTCP);
    CHECK(tailrtc_demux_packet(rtp_m_104, sizeof(rtp_m_104)) == TAILRTC_PKT_RTP);

    /* 2. Valid STUN Binding Request from peer -> local */
    const char *local_ufrag = "locufrag";
    const char *local_pwd   = "localpassword123456789012";
    const char *peer_ufrag  = "peerufrg";
    const char *remote_pwd  = "remotepassword1234567890";
    const uint8_t tx_id[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

    struct sockaddr_in from;
    memset(&from, 0, sizeof(from));
    from.sin_family = AF_INET;
    from.sin_port = htons(51234);
    CHECK(inet_pton(AF_INET, "127.0.0.1", &from.sin_addr) == 1);

    struct sockaddr_in wrong_from = from;
    wrong_from.sin_port = htons(59999);

    tailrtc_stun_tx_t expected_tx[1];
    memset(expected_tx, 0, sizeof(expected_tx));
    const uint8_t expected_tx_id[12] = {11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22};
    memcpy(expected_tx[0].id, expected_tx_id, 12);
    memcpy(&expected_tx[0].dest, &from, sizeof(from));

    uint8_t req[256];
    int req_len = tailrtc_stun_build_binding_request(
        local_ufrag, peer_ufrag, local_pwd, 0x0102030405060708ULL, tx_id, req, sizeof(req));
    CHECK(req_len > 20);
    CHECK(tailrtc_demux_packet(req, (size_t)req_len) == TAILRTC_PKT_STUN);

    uint8_t resp[128];
    int is_req = 0, use_cand = 0, is_resp = 0, matched_tx_idx = -1, err_code = 0;
    int resp_len = tailrtc_stun_handle_packet(
        req, (size_t)req_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
        expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, &matched_tx_idx, &err_code);
    CHECK(resp_len == 64);
    CHECK(is_req == 1 && is_resp == 0 && matched_tx_idx == -1 && err_code == 0);
    CHECK(resp[0] == 0x01 && resp[1] == 0x01);
    CHECK(memcmp(resp + 8, tx_id, 12) == 0);

    /* Verify XOR-MAPPED-ADDRESS decodes back to 127.0.0.1:51234 */
    uint16_t xport = (uint16_t)(((uint16_t)resp[26] << 8) | resp[27]);
    CHECK((uint16_t)(xport ^ 0x2112u) == 51234);
    uint32_t xaddr = ((uint32_t)resp[28] << 24) | ((uint32_t)resp[29] << 16) |
                     ((uint32_t)resp[30] << 8)  | (uint32_t)resp[31];
    CHECK((xaddr ^ 0x2112A442u) == 0x7F000001u);

    /* Verify FINGERPRINT CRC-32 XOR 0x5354554e */
    uint32_t expected_fp = tailrtc_crc32(resp, 56) ^ 0x5354554Eu;
    uint32_t actual_fp = ((uint32_t)resp[60] << 24) | ((uint32_t)resp[61] << 16) |
                         ((uint32_t)resp[62] << 8)  | (uint32_t)resp[63];
    CHECK(actual_fp == expected_fp);

    /* 3. Adversarial: truncated < 20 B & bad msg_len */
    CHECK(tailrtc_stun_handle_packet(req, 19, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_req == 0);

    uint8_t bad_len[24];
    memcpy(bad_len, req, 24);
    wr16(bad_len + 2, 100); /* claims 100 bytes but only 4 available */
    CHECK(tailrtc_stun_handle_packet(bad_len, sizeof(bad_len), (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    wr16(bad_len + 2, 2); /* not multiple of 4 */
    CHECK(tailrtc_stun_handle_packet(bad_len, sizeof(bad_len), (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);

    /* 4. Adversarial: bare Binding Request missing USERNAME and MESSAGE-INTEGRITY */
    uint8_t bare_req[20];
    memset(bare_req, 0, sizeof(bare_req));
    wr16(bare_req + 0, 0x0001u);
    wr16(bare_req + 2, 0);
    wr32(bare_req + 4, 0x2112A442u);
    CHECK(tailrtc_stun_handle_packet(bare_req, sizeof(bare_req), (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_req == 0);

    /* 5. Adversarial: Binding Request with USERNAME but no MESSAGE-INTEGRITY */
    uint8_t no_mi[44];
    memset(no_mi, 0, sizeof(no_mi));
    wr16(no_mi + 0, 0x0001u);
    wr16(no_mi + 2, 24);
    wr32(no_mi + 4, 0x2112A442u);
    wr16(no_mi + 20, 0x0006u); /* USERNAME */
    wr16(no_mi + 22, 17);
    memcpy(no_mi + 24, "locufrag:peerufrg", 17);
    CHECK(tailrtc_stun_handle_packet(no_mi, sizeof(no_mi), (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_req == 0);

    /* 6. Adversarial: MESSAGE-INTEGRITY with attr_len != 20 rejected */
    uint8_t bad_mi_len[64];
    memset(bad_mi_len, 0, sizeof(bad_mi_len));
    wr16(bad_mi_len + 0, 0x0001u);
    wr16(bad_mi_len + 2, 44);
    wr32(bad_mi_len + 4, 0x2112A442u);
    wr16(bad_mi_len + 20, 0x0006u);
    wr16(bad_mi_len + 22, 17);
    memcpy(bad_mi_len + 24, "locufrag:peerufrg", 17);
    wr16(bad_mi_len + 44, 0x0008u); /* MESSAGE-INTEGRITY */
    wr16(bad_mi_len + 46, 16);      /* invalid length != 20 */
    CHECK(tailrtc_stun_handle_packet(bad_mi_len, sizeof(bad_mi_len), (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_req == 0);

    /* 7. Adversarial: wrong remote_ufrag in USERNAME rejected */
    uint8_t wrong_user_req[256];
    int wrong_user_len = tailrtc_stun_build_binding_request(
        local_ufrag, "wrongufr", local_pwd, 0x0102030405060708ULL, tx_id, wrong_user_req, sizeof(wrong_user_req));
    CHECK(wrong_user_len > 20);
    CHECK(tailrtc_stun_handle_packet(wrong_user_req, (size_t)wrong_user_len, (const struct sockaddr *)&from, local_ufrag, local_pwd,
                                     peer_ufrag, remote_pwd, expected_tx, 1, resp, sizeof(resp),
                                     &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_req == 0);

    /* 8. RFC 8489 §14.5: USE-CANDIDATE injected AFTER MESSAGE-INTEGRITY must be ignored (use_cand == 0) */
    uint8_t post_mi_uc[256];
    /* Strip trailing 8-byte FINGERPRINT from valid req, append USE-CANDIDATE (4 bytes), update msg_len */
    size_t without_fp = (size_t)req_len - 8u;
    memcpy(post_mi_uc, req, without_fp);
    wr16(post_mi_uc + without_fp, 0x0025u); /* USE-CANDIDATE */
    wr16(post_mi_uc + without_fp + 2u, 0);
    wr16(post_mi_uc + 2, (uint16_t)(without_fp - 20u + 4u));
    CHECK(tailrtc_stun_handle_packet(post_mi_uc, without_fp + 4u, (const struct sockaddr *)&from, local_ufrag, local_pwd,
                                     peer_ufrag, remote_pwd, expected_tx, 1, resp, sizeof(resp),
                                     &is_req, &use_cand, &is_resp, NULL, NULL) == 64);
    CHECK(is_req == 1 && use_cand == 0);

    /* 9. Adversarial: tampered FINGERPRINT rejected */
    uint8_t bad_fp[256];
    memcpy(bad_fp, req, (size_t)req_len);
    bad_fp[req_len - 1] ^= 0x01u;
    CHECK(tailrtc_stun_handle_packet(bad_fp, (size_t)req_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_req == 0);

    /* 10. Adversarial: tampered MESSAGE-INTEGRITY rejected */
    uint8_t bad_mi[256];
    memcpy(bad_mi, req, (size_t)req_len);
    bad_mi[req_len - 12] ^= 0xFFu;
    CHECK(tailrtc_stun_handle_packet(bad_mi, (size_t)req_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_req == 0);

    /* 11. Authenticated Binding Response accepted; forged / wrong-source Binding Responses rejected */
    uint8_t bresp[160];
    size_t blen = build_binding_response(expected_tx[0].id, remote_pwd, 1, 0, 1, bresp);
    CHECK(tailrtc_stun_handle_packet(bresp, blen, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     &matched_tx_idx, &err_code) == 0);
    CHECK(is_resp == 1 && is_req == 0 && matched_tx_idx == 0 && err_code == 0);

    /* Wrong source address for otherwise valid TX ID must be rejected */
    CHECK(tailrtc_stun_handle_packet(bresp, blen, (const struct sockaddr *)&wrong_from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     &matched_tx_idx, &err_code) < 0);
    CHECK(is_resp == 0 && matched_tx_idx == -1);

    /* Forged response: wrong TX ID */
    uint8_t wrong_tx[12] = {99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
    blen = build_binding_response(wrong_tx, remote_pwd, 1, 0, 1, bresp);
    CHECK(tailrtc_stun_handle_packet(bresp, blen, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_resp == 0);

    /* Forged response: missing MI */
    blen = build_binding_response(expected_tx[0].id, remote_pwd, 0, 0, 1, bresp);
    CHECK(tailrtc_stun_handle_packet(bresp, blen, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_resp == 0);

    /* Forged response: wrong password */
    blen = build_binding_response(expected_tx[0].id, "wrongpassword12345678901", 1, 0, 1, bresp);
    CHECK(tailrtc_stun_handle_packet(bresp, blen, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, NULL) < 0);
    CHECK(is_resp == 0);

    /* 12. RFC 8489 §14.6: MESSAGE-INTEGRITY-SHA256 (0x001C) verification (valid & tampered) */
    /* 12a. Dual MI + MI-SHA256 Binding Request */
    uint8_t req_sha256[256];
    memcpy(req_sha256, req, without_fp);
    size_t pos = without_fp;
    append_mi_sha256(req_sha256, &pos, local_pwd);
    append_fingerprint(req_sha256, &pos);
    CHECK(tailrtc_stun_handle_packet(req_sha256, pos, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     NULL, &err_code) == 76);
    CHECK(is_req == 1 && use_cand == 0 && err_code == 0);

    /* Tampered MESSAGE-INTEGRITY-SHA256 (even with valid SHA-1 MI + valid FP) MUST be rejected */
    uint8_t req_bad_sha256[256];
    memcpy(req_bad_sha256, req_sha256, pos);
    req_bad_sha256[without_fp + 4u] ^= 0x80u; /* corrupt first byte of MI-SHA256 digest */
    /* Recompute FINGERPRINT so only MI-SHA256 is invalid */
    size_t fp_pos = pos - 8u;
    append_fingerprint(req_bad_sha256, &fp_pos);
    CHECK(tailrtc_stun_handle_packet(req_bad_sha256, pos, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     NULL, NULL) < 0);
    CHECK(is_req == 0);

    /* Tampered FINGERPRINT after valid MESSAGE-INTEGRITY-SHA256 must still be rejected */
    req_sha256[pos - 1] ^= 0x01u;
    CHECK(tailrtc_stun_handle_packet(req_sha256, pos, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     NULL, NULL) < 0);

    /* 12b. SHA-256-only Binding Request -> accepted & echoes SHA-256 integrity (76 bytes) */
    uint8_t req_sha256_only[256];
    size_t s256_len = build_sha256_only_request(local_ufrag, peer_ufrag, local_pwd, tx_id, req_sha256_only);
    int s256_resp_len = tailrtc_stun_handle_packet(
        req_sha256_only, s256_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
        expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp, NULL, &err_code);
    CHECK(s256_resp_len == 76);
    CHECK(is_req == 1 && use_cand == 0);
    /* Verify the echoed SHA-256 Binding Response validates cleanly as a peer response */
    tailrtc_stun_tx_t peer_tx[1];
    memset(peer_tx, 0, sizeof(peer_tx));
    memcpy(peer_tx[0].id, tx_id, 12);
    memcpy(&peer_tx[0].dest, &from, sizeof(from));
    CHECK(tailrtc_stun_handle_packet(resp, (size_t)s256_resp_len, (const struct sockaddr *)&from, peer_ufrag, remote_pwd,
                                     local_ufrag, local_pwd, peer_tx, 1, NULL, 0,
                                     &is_req, &use_cand, &is_resp, &matched_tx_idx, &err_code) == 0);
    CHECK(is_resp == 1 && matched_tx_idx == 0 && err_code == 0);

    /* Tampered SHA-256-only request MUST be rejected */
    req_sha256_only[s256_len - 12u] ^= 0x01u;
    fp_pos = s256_len - 8u;
    append_fingerprint(req_sha256_only, &fp_pos);
    CHECK(tailrtc_stun_handle_packet(req_sha256_only, s256_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     NULL, NULL) < 0);

    /* 12c. Binding Response with valid vs tampered MESSAGE-INTEGRITY-SHA256 */
    uint8_t bresp_sha256[160];
    size_t b256_len = build_binding_response(expected_tx[0].id, remote_pwd, 1, 1, 1, bresp_sha256);
    CHECK(tailrtc_stun_handle_packet(bresp_sha256, b256_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     &matched_tx_idx, &err_code) == 0);
    CHECK(is_resp == 1 && matched_tx_idx == 0);

    /* Tampered MI-SHA256 on Binding Response MUST be rejected */
    bresp_sha256[b256_len - 12u] ^= 0x40u;
    fp_pos = b256_len - 8u;
    append_fingerprint(bresp_sha256, &fp_pos);
    CHECK(tailrtc_stun_handle_packet(bresp_sha256, b256_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     &matched_tx_idx, &err_code) < 0);
    CHECK(is_resp == 0);

    /* 13. RFC 7675 §5.2: Authenticated STUN 403 Binding Error Response */
    uint8_t err403[160];
    size_t err403_len = build_binding_error_response(expected_tx[0].id, remote_pwd, 403, 1, 1, err403);
    CHECK(tailrtc_stun_handle_packet(err403, err403_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     &matched_tx_idx, &err_code) == 0);
    CHECK(is_req == 0 && is_resp == 0 && matched_tx_idx == 0 && err_code == 403);

    /* 403 from wrong source address MUST be rejected */
    CHECK(tailrtc_stun_handle_packet(err403, err403_len, (const struct sockaddr *)&wrong_from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     &matched_tx_idx, &err_code) < 0);
    CHECK(err_code == 0);

    /* Unauthenticated 403 (missing MI) MUST be rejected */
    size_t err403_nomi_len = build_binding_error_response(expected_tx[0].id, remote_pwd, 403, 0, 1, err403);
    CHECK(tailrtc_stun_handle_packet(err403, err403_nomi_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     &matched_tx_idx, &err_code) < 0);
    CHECK(err_code == 0);

    /* 403 with wrong password MUST be rejected */
    size_t err403_badpwd_len = build_binding_error_response(expected_tx[0].id, "wrongpassword12345678901", 403, 1, 1, err403);
    CHECK(tailrtc_stun_handle_packet(err403, err403_badpwd_len, (const struct sockaddr *)&from, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
                                     expected_tx, 1, resp, sizeof(resp), &is_req, &use_cand, &is_resp,
                                     &matched_tx_idx, &err_code) < 0);
    CHECK(err_code == 0);

    /* 14. RFC 8839 §5.4: 256-char ICE credentials in STUN build & verify */
    char long_lu[257], long_ru[257], long_lp[257], long_rp[257];
    memset(long_lu, 'L', 256); long_lu[256] = '\0';
    memset(long_ru, 'R', 256); long_ru[256] = '\0';
    memset(long_lp, 'P', 256); long_lp[256] = '\0';
    memset(long_rp, 'Q', 256); long_rp[256] = '\0';
    uint8_t long_req[640];
    int long_req_len = tailrtc_stun_build_binding_request(
        long_lu, long_ru, long_lp, 0x1122334455667788ULL, tx_id, long_req, sizeof(long_req));
    CHECK(long_req_len > 512);
    CHECK(tailrtc_stun_handle_packet(long_req, (size_t)long_req_len, (const struct sockaddr *)&from,
                                     long_lu, long_lp, long_ru, long_rp,
                                     expected_tx, 1, resp, sizeof(resp),
                                     &is_req, &use_cand, &is_resp, NULL, NULL) == 64);
    CHECK(is_req == 1);

    /* 15. RFC 5389 §15.2: Native IPv6 XOR-MAPPED-ADDRESS (family 0x02, 16-byte XOR with cookie||tx_id) */
    struct sockaddr_in6 from6;
    memset(&from6, 0, sizeof(from6));
    from6.sin6_family = AF_INET6;
    from6.sin6_port = htons(54321);
    CHECK(inet_pton(AF_INET6, "fd7a:115c:a1e0::1234:5678", &from6.sin6_addr) == 1);

    uint8_t resp6[128];
    int resp6_len = tailrtc_stun_handle_packet(
        req, (size_t)req_len, (const struct sockaddr *)&from6, local_ufrag, local_pwd, peer_ufrag, remote_pwd,
        expected_tx, 1, resp6, sizeof(resp6), &is_req, &use_cand, &is_resp, &matched_tx_idx, &err_code);
    /* 20 B hdr + 24 B IPv6 XMA + 24 B SHA-1 MI + 8 B FP = 76 B */
    CHECK(resp6_len == 76);
    CHECK(is_req == 1 && is_resp == 0 && err_code == 0);
    CHECK(resp6[20] == 0x00u && resp6[21] == 0x20u); /* XOR-MAPPED-ADDRESS */
    CHECK(resp6[22] == 0x00u && resp6[23] == 20u);   /* value len = 20 */
    CHECK(resp6[24] == 0x00u && resp6[25] == 0x02u); /* family = IPv6 */
    uint16_t xport6 = (uint16_t)(((uint16_t)resp6[26] << 8) | resp6[27]);
    CHECK((uint16_t)(xport6 ^ 0x2112u) == 54321u);
    uint8_t xor_mask[16] = {0x21u, 0x12u, 0xA4u, 0x42u};
    memcpy(xor_mask + 4u, tx_id, 12u);
    uint8_t decoded_ip6[16];
    for (size_t i = 0; i < 16u; i++) {
        decoded_ip6[i] = (uint8_t)(resp6[28u + i] ^ xor_mask[i]);
    }
    CHECK(memcmp(decoded_ip6, from6.sin6_addr.s6_addr, 16u) == 0);
    uint32_t expected_fp6 = tailrtc_crc32(resp6, 68u) ^ 0x5354554Eu;
    uint32_t actual_fp6 = ((uint32_t)resp6[72] << 24) | ((uint32_t)resp6[73] << 16) |
                          ((uint32_t)resp6[74] << 8)  | (uint32_t)resp6[75];
    CHECK(actual_fp6 == expected_fp6);

    /* Verify IPv6 SHA-256 Binding Response (20 + 24 + 36 + 8 = 88 B) and peer response validation */
    int resp6_sha256_len = tailrtc_stun_build_binding_response(
        tx_id, (const struct sockaddr *)&from6, local_pwd, 1, resp6, sizeof(resp6));
    CHECK(resp6_sha256_len == 88);
    tailrtc_stun_tx_t peer_tx6[1];
    memset(peer_tx6, 0, sizeof(peer_tx6));
    memcpy(peer_tx6[0].id, tx_id, 12);
    memcpy(&peer_tx6[0].dest, &from6, sizeof(from6));
    CHECK(tailrtc_stun_handle_packet(resp6, (size_t)resp6_sha256_len, (const struct sockaddr *)&from6,
                                     peer_ufrag, remote_pwd, local_ufrag, local_pwd,
                                     peer_tx6, 1, NULL, 0,
                                     &is_req, &use_cand, &is_resp, &matched_tx_idx, &err_code) == 0);
    CHECK(is_resp == 1 && matched_tx_idx == 0 && err_code == 0);

    /* 16. IPv4-mapped IPv6 (::ffff:100.64.1.2) MUST normalize to family 0x01 (IPv4) in XOR-MAPPED-ADDRESS */
    struct sockaddr_in6 from_v4mapped;
    memset(&from_v4mapped, 0, sizeof(from_v4mapped));
    from_v4mapped.sin6_family = AF_INET6;
    from_v4mapped.sin6_port = htons(41234);
    CHECK(inet_pton(AF_INET6, "::ffff:100.64.1.2", &from_v4mapped.sin6_addr) == 1);

    uint8_t resp_mapped[128];
    int resp_mapped_len = tailrtc_stun_build_binding_response(
        tx_id, (const struct sockaddr *)&from_v4mapped, local_pwd, 0, resp_mapped, sizeof(resp_mapped));
    CHECK(resp_mapped_len == 64);
    CHECK(resp_mapped[20] == 0x00u && resp_mapped[21] == 0x20u);
    CHECK(resp_mapped[22] == 0x00u && resp_mapped[23] == 8u);
    CHECK(resp_mapped[24] == 0x00u && resp_mapped[25] == 0x01u); /* IPv4 */
    uint16_t xm_port = (uint16_t)(((uint16_t)resp_mapped[26] << 8) | resp_mapped[27]);
    CHECK((uint16_t)(xm_port ^ 0x2112u) == 41234u);
    uint32_t xm_ip = ((uint32_t)resp_mapped[28] << 24) | ((uint32_t)resp_mapped[29] << 16) |
                     ((uint32_t)resp_mapped[30] << 8)  | (uint32_t)resp_mapped[31];
    CHECK((xm_ip ^ 0x2112A442u) == 0x64400102u); /* 100.64.1.2 */

    /* tailrtc_sockaddr_eq treats AF_INET and ::ffff:-mapped AF_INET6 as equal */
    struct sockaddr_in from_v4_plain;
    memset(&from_v4_plain, 0, sizeof(from_v4_plain));
    from_v4_plain.sin_family = AF_INET;
    from_v4_plain.sin_port = htons(41234);
    CHECK(inet_pton(AF_INET, "100.64.1.2", &from_v4_plain.sin_addr) == 1);
    CHECK(tailrtc_sockaddr_eq((const struct sockaddr *)&from_v4_plain,
                              (const struct sockaddr *)&from_v4mapped) == 1);
    CHECK(tailrtc_sockaddr_eq((const struct sockaddr *)&from_v4_plain,
                              (const struct sockaddr *)&from6) == 0);

    printf("test_stun: PASS\n");
    return 0;
}
