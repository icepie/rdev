#include "host/tr_host_internal.h"
#include "transfer_pacer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static struct {
    int binary_calls;
    uint8_t binary_buf[64];
    size_t binary_len;

    int text_dc_calls;
    char text_dc_buf[128];
    size_t text_dc_len;

    int mouse_move_calls;
    double mouse_x;
    double mouse_y;

    int mouse_button_calls;
    uint32_t mouse_button;
    bool mouse_down;

    int mouse_wheel_calls;
    double wheel_dx;
    double wheel_dy;

    int key_calls;
    char key_code[256];
    bool key_down;
    uint8_t key_mods;

    int text_calls;
    char text_buf[1024];
    size_t text_len;

    int magnify_calls;
    tr_magnify_phase_t magnify_phase;
    bool magnify_has_pos;
    double magnify_x;
    double magnify_y;
    double magnify_amount;

    int settle_calls;
} g_rec;

static void reset_rec(void) {
    memset(&g_rec, 0, sizeof(g_rec));
}

int tailrtc_send_datachannel_binary(tailrtc_t *rtc, const uint8_t *data, size_t len) {
    (void)rtc;
    g_rec.binary_calls++;
    g_rec.binary_len = len < sizeof(g_rec.binary_buf) ? len : sizeof(g_rec.binary_buf);
    if (data && g_rec.binary_len > 0) memcpy(g_rec.binary_buf, data, g_rec.binary_len);
    return 0;
}

int tailrtc_send_datachannel(tailrtc_t *rtc, const char *utf8, size_t len) {
    (void)rtc;
    g_rec.text_dc_calls++;
    g_rec.text_dc_len = len < sizeof(g_rec.text_dc_buf) - 1u ? len : sizeof(g_rec.text_dc_buf) - 1u;
    if (utf8 && g_rec.text_dc_len > 0) memcpy(g_rec.text_dc_buf, utf8, g_rec.text_dc_len);
    g_rec.text_dc_buf[g_rec.text_dc_len] = '\0';
    return 0;
}

tailrtc_t *tailrtc_create(const tailrtc_config_t *config) { (void)config; return NULL; }
void tailrtc_destroy(tailrtc_t *rtc) { (void)rtc; }
int tailrtc_send_video_frame_ex(tailrtc_t *rtc, const tailrtc_video_frame_t *frame) { (void)rtc; (void)frame; return 0; }
int tailrtc_send_audio_packet(tailrtc_t *rtc, const uint8_t *opus_data, size_t len, uint32_t rtp_ts_48khz) { (void)rtc; (void)opus_data; (void)len; (void)rtp_ts_48khz; return 0; }

void tr_input_mouse_move(tr_input_t *in, double norm_x, double norm_y) {
    (void)in;
    g_rec.mouse_move_calls++;
    g_rec.mouse_x = norm_x;
    g_rec.mouse_y = norm_y;
}

void tr_input_mouse_button(tr_input_t *in, uint32_t button_index, bool down) {
    (void)in;
    g_rec.mouse_button_calls++;
    g_rec.mouse_button = button_index;
    g_rec.mouse_down = down;
}

void tr_input_mouse_wheel(tr_input_t *in, double dx, double dy) {
    (void)in;
    g_rec.mouse_wheel_calls++;
    g_rec.wheel_dx = dx;
    g_rec.wheel_dy = dy;
}

void tr_input_magnify(tr_input_t *in, tr_magnify_phase_t phase,
                      bool has_pos, double norm_x, double norm_y, double amount) {
    (void)in;
    g_rec.magnify_calls++;
    g_rec.magnify_phase = phase;
    g_rec.magnify_has_pos = has_pos;
    g_rec.magnify_x = norm_x;
    g_rec.magnify_y = norm_y;
    g_rec.magnify_amount = amount;
}

void tr_input_key(tr_input_t *in, const char *dom_code, bool down, uint8_t mods) {
    (void)in;
    g_rec.key_calls++;
    snprintf(g_rec.key_code, sizeof(g_rec.key_code), "%s", dom_code ? dom_code : "");
    g_rec.key_down = down;
    g_rec.key_mods = mods;
}

void tr_input_text(tr_input_t *in, const char *utf8_text) {
    (void)in;
    g_rec.text_calls++;
    size_t n = utf8_text ? strlen(utf8_text) : 0u;
    g_rec.text_len = n;
    if (n >= sizeof(g_rec.text_buf)) n = sizeof(g_rec.text_buf) - 1u;
    if (utf8_text && n > 0) memcpy(g_rec.text_buf, utf8_text, n);
    g_rec.text_buf[n] = '\0';
}

void tr_input_release_all(tr_input_t *in) { (void)in; }
void tr_input_set_portal_session(tr_input_t *in, struct tr_portal_session *portal) { (void)in; (void)portal; }
void tr_input_destroy(tr_input_t *in) { (void)in; }

tr_capture_t *tr_capture_create(const char *display_id, int fps, tr_frame_cb cb, void *userdata) { (void)display_id; (void)fps; (void)cb; (void)userdata; return NULL; }
void tr_capture_set_show_cursor(tr_capture_t *cap, bool show_cursor) { (void)cap; (void)show_cursor; }
void tr_capture_stop(tr_capture_t *cap) { (void)cap; }
void tr_capture_destroy(tr_capture_t *cap) { (void)cap; }
void tr_capture_disable_dmabuf(tr_capture_t *cap) { (void)cap; }
int tr_capture_get_drm_render_idx(const tr_capture_t *cap) { (void)cap; return 0; }
void tr_capture_request_settle(tr_capture_t *cap) { (void)cap; g_rec.settle_calls++; }

tr_encoder_t *tr_encoder_create(const tr_encoder_cfg_t *cfg, tr_packet_cb cb, void *userdata) { (void)cfg; (void)cb; (void)userdata; return NULL; }
void tr_encoder_destroy(tr_encoder_t *enc) { (void)enc; }
int tr_encoder_encode(tr_encoder_t *enc, const tr_frame_t *frame, bool force_idr) { (void)enc; (void)frame; (void)force_idr; return 0; }
int tr_encoder_set_bitrate(tr_encoder_t *enc, uint32_t bitrate_bps) { (void)enc; (void)bitrate_bps; return 0; }
const char *tr_encoder_backend_name(const tr_encoder_t *enc) { (void)enc; return "sw_h264"; }
tr_codec_t tr_encoder_codec(const tr_encoder_t *enc) { (void)enc; return TR_CODEC_H264; }

tr_audio_t *tr_audio_create(tr_audio_pkt_cb cb, void *userdata) { (void)cb; (void)userdata; return NULL; }
int tr_audio_start(tr_audio_t *audio) { (void)audio; return 0; }
void tr_audio_stop(tr_audio_t *audio) { (void)audio; }
void tr_audio_destroy(tr_audio_t *audio) { (void)audio; }

uint64_t tr_host_now_ms(void) { return 0; }
void tr_host_refresh_idle_inhibit_locked(tr_host_t *host) { (void)host; }
void tr_host_sync_sleep_inhibit(tr_host_t *host) { (void)host; }

void tailhttp_pacer_session_started(void) {}
void tailhttp_pacer_session_ended(void) {}
void tailhttp_pacer_note_congestion(void) {}

static void write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void write_le_f32(uint8_t *p, float v) {
    uint32_t u = 0;
    memcpy(&u, &v, sizeof(u));
    p[0] = (uint8_t)(u & 0xffu);
    p[1] = (uint8_t)((u >> 8) & 0xffu);
    p[2] = (uint8_t)((u >> 16) & 0xffu);
    p[3] = (uint8_t)((u >> 24) & 0xffu);
}

int main(void) {
    tr_session_t s;
    memset(&s, 0, sizeof(s));
    pthread_mutex_init(&s.media_mu, NULL);
    int dummy_rtc = 1;
    int dummy_input = 1;
    int dummy_cap = 1;
    s.rtc = (tailrtc_t *)&dummy_rtc;
    s.input = (tr_input_t *)&dummy_input;
    s.cap = (tr_capture_t *)&dummy_cap;

    reset_rec();
    tr_host_media_on_datachannel_open(&s, "input");
    CHECK(g_rec.binary_calls == 1);
    CHECK(g_rec.binary_len == 2);
    CHECK(g_rec.binary_buf[0] == 0x10u);
    CHECK(g_rec.binary_buf[1] == 0x00u);
    CHECK(g_rec.text_dc_calls == 0);

    reset_rec();
    atomic_store(&s.codec_mismatch, true);
    tr_host_media_on_datachannel_open(&s, "input");
    CHECK(g_rec.binary_calls == 1);
    CHECK(g_rec.binary_buf[0] == 0x10u && g_rec.binary_buf[1] == 0x00u);
    CHECK(g_rec.text_dc_calls == 1);
    CHECK(strcmp(g_rec.text_dc_buf, "display-configuration-changed") == 0);

    reset_rec();
    const char *utf8 = "hello \xE4\xB8\x96\xE7\x95\x8C";
    uint16_t ulen = (uint16_t)strlen(utf8);
    uint8_t text_frame[64];
    text_frame[0] = 0x07u;
    write_le16(text_frame + 1, ulen);
    memcpy(text_frame + 3, utf8, ulen);
    tr_host_media_on_datachannel_message(&s, text_frame, 3u + ulen);
    CHECK(g_rec.text_calls == 1);
    CHECK(strcmp(g_rec.text_buf, utf8) == 0);

    reset_rec();
    uint8_t big_frame[3 + 600];
    big_frame[0] = 0x07u;
    write_le16(big_frame + 1, 600u);
    memset(big_frame + 3, 'A', 600u);
    tr_host_media_on_datachannel_message(&s, big_frame, sizeof(big_frame));
    CHECK(g_rec.text_calls == 1);
    CHECK(g_rec.text_len == 600u);
    CHECK(g_rec.text_buf[0] == 'A' && g_rec.text_buf[599] == 'A' && g_rec.text_buf[600] == '\0');

    reset_rec();
    uint8_t nul_text[6] = { 0x07u, 3u, 0u, 'A', 0x00u, 'B' };
    tr_host_media_on_datachannel_message(&s, nul_text, sizeof(nul_text));
    CHECK(g_rec.text_calls == 1);
    CHECK(strcmp(g_rec.text_buf, "AB") == 0);

    reset_rec();
    uint8_t trunc_text[5] = { 0x07u, 10u, 0u, 'a', 'b' };
    tr_host_media_on_datachannel_message(&s, trunc_text, sizeof(trunc_text));
    CHECK(g_rec.text_calls == 0);

    reset_rec();
    uint8_t mag[11];
    mag[0] = 0x08u;
    mag[1] = 1u;
    mag[2] = 0x01u;
    write_le16(mag + 3, 32768u);
    write_le16(mag + 5, 65535u);
    write_le_f32(mag + 7, 0.25f);
    tr_host_media_on_datachannel_message(&s, mag, sizeof(mag));
    CHECK(g_rec.magnify_calls == 1);
    CHECK(g_rec.magnify_phase == TR_MAGNIFY_CHANGE);
    CHECK(g_rec.magnify_has_pos == true);
    CHECK(fabs(g_rec.magnify_x - (32768.0 / 65535.0)) < 1e-6);
    CHECK(fabs(g_rec.magnify_y - 1.0) < 1e-6);
    CHECK(fabs(g_rec.magnify_amount - 0.25) < 1e-6);

    reset_rec();
    mag[1] = 2u;
    mag[2] = 0x00u;
    write_le_f32(mag + 7, NAN);
    tr_host_media_on_datachannel_message(&s, mag, sizeof(mag));
    CHECK(g_rec.magnify_calls == 1);
    CHECK(g_rec.magnify_phase == TR_MAGNIFY_END);
    CHECK(g_rec.magnify_has_pos == false);
    CHECK(g_rec.magnify_amount == 0.0);

    reset_rec();
    mag[1] = 3u;
    tr_host_media_on_datachannel_message(&s, mag, sizeof(mag));
    CHECK(g_rec.magnify_calls == 0);

    reset_rec();
    const char *legacy_json[] = {
        "{\"type\":\"pointer\",\"action\":\"down\",\"x\":0.5,\"y\":0.5,\"button\":0}",
        "{\"type\":\"key\",\"action\":\"down\",\"code\":\"KeyA\",\"modifiers\":0}",
        "{\"type\":\"text\",\"text\":\"legacy\"}",
        "{\"type\":\"magnify\",\"phase\":\"begin\",\"amount\":0.1}",
    };
    for (size_t i = 0; i < sizeof(legacy_json) / sizeof(legacy_json[0]); ++i) {
        tr_host_media_on_datachannel_message(
            &s, (const uint8_t *)legacy_json[i], strlen(legacy_json[i]));
    }
    CHECK(g_rec.mouse_move_calls == 0);
    CHECK(g_rec.mouse_button_calls == 0);
    CHECK(g_rec.key_calls == 0);
    CHECK(g_rec.text_calls == 0);
    CHECK(g_rec.magnify_calls == 0);

    reset_rec();
    atomic_store(&s.force_idr, false);
    tr_host_media_on_datachannel_message(&s, (const uint8_t *)"request-keyframe", 16);
    CHECK(atomic_load(&s.force_idr) == true);
    CHECK(g_rec.settle_calls == 1);

    pthread_mutex_destroy(&s.media_mu);
    puts("test_host_media_wire: all checks passed");
    return 0;
}
