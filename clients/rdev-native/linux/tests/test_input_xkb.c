#include "tr_input.h"
#include "input/tr_input_hypr.h"
#include "tr_input_keymap.h"
#include "input/tr_input_xkb.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            abort();                                                         \
        }                                                                    \
    } while (0)

enum {
    TEST_KEY_LEFTSHIFT  = 42,
    TEST_KEY_RIGHTSHIFT = 54,
    TEST_KEY_RIGHTALT   = 100,
};

static void set_bit(uint64_t bits[4], uint32_t kc, bool down) {
    uint64_t mask = 1ULL << (kc & 63u);
    if (down) {
        bits[kc >> 6] |= mask;
    } else {
        bits[kc >> 6] &= ~mask;
    }
}

static void test_real_libxkbcommon_if_present(void) {
    tr_xkb_t xkb;
    tr_xkb_init(&xkb);
    if (!xkb.api.loaded || !xkb.ctx) {
        tr_xkb_destroy(&xkb);
        return;
    }

    /* Compile embedded US keymap */
    CHECK(tr_xkb_load_keymap(&xkb, k_us_evdev_keymap, sizeof(k_us_evdev_keymap), NULL) == 1);
    CHECK(xkb.state != NULL);
    CHECK(xkb.num_layouts == 1u);

    /* Verify standard keyboard LEDs are present in the compiled keymap */
    {
        typedef uint32_t (*pfn_num_leds_t)(struct xkb_keymap *);
        typedef uint32_t (*pfn_led_idx_t)(struct xkb_keymap *, const char *);
        const uint32_t k_xkb_led_invalid = 0xffffffffu;
        pfn_num_leds_t num_leds = NULL;
        pfn_led_idx_t led_idx = NULL;
        void *sym_num = dlsym(xkb.api.dl_handle, "xkb_keymap_num_leds");
        void *sym_idx = dlsym(xkb.api.dl_handle, "xkb_keymap_led_get_index");
        CHECK(sym_num != NULL && sym_idx != NULL);
        memcpy(&num_leds, &sym_num, sizeof(num_leds));
        memcpy(&led_idx, &sym_idx, sizeof(led_idx));
        CHECK(num_leds(xkb.keymap) >= 3u);
        CHECK(led_idx(xkb.keymap, "Caps Lock") != k_xkb_led_invalid);
        CHECK(led_idx(xkb.keymap, "Num Lock") != k_xkb_led_invalid);
        CHECK(led_idx(xkb.keymap, "Scroll Lock") != k_xkb_led_invalid);
    }

    /* Verify AltRight -> Mod1 on US keymap */
    uint64_t pressed[4] = {0};
    uint32_t dep = 0, lat = 0, lock = 0, grp = 0;
    set_bit(pressed, TEST_KEY_RIGHTALT, true);
    tr_xkb_update_key(&xkb, TEST_KEY_RIGHTALT, true);
    tr_xkb_serialize(&xkb, pressed, 0u, false, &dep, &lat, &lock, &grp);
    CHECK((dep & xkb.mod1_mask) != 0u);
    set_bit(pressed, TEST_KEY_RIGHTALT, false);
    tr_xkb_update_key(&xkb, TEST_KEY_RIGHTALT, false);

    /* Dual Shift across reload with real libxkbcommon */
    set_bit(pressed, TEST_KEY_LEFTSHIFT, true);
    tr_xkb_update_key(&xkb, TEST_KEY_LEFTSHIFT, true);
    set_bit(pressed, TEST_KEY_RIGHTSHIFT, true);
    tr_xkb_update_key(&xkb, TEST_KEY_RIGHTSHIFT, true);

    /* Reload modified copy (extra trailing space) */
    size_t len = strlen(k_us_evdev_keymap);
    char *copy = (char *)malloc(len + 2u);
    CHECK(copy != NULL);
    memcpy(copy, k_us_evdev_keymap, len);
    copy[len] = ' ';
    copy[len + 1u] = '\0';
    CHECK(tr_xkb_load_keymap(&xkb, copy, len + 2u, pressed) == 1);
    free(copy);

    set_bit(pressed, TEST_KEY_LEFTSHIFT, false);
    tr_xkb_update_key(&xkb, TEST_KEY_LEFTSHIFT, false);
    tr_xkb_serialize(&xkb, pressed, 0u, false, &dep, &lat, &lock, &grp);
    CHECK((dep & xkb.shift_mask) != 0u);

    set_bit(pressed, TEST_KEY_RIGHTSHIFT, false);
    tr_xkb_update_key(&xkb, TEST_KEY_RIGHTSHIFT, false);
    tr_xkb_serialize(&xkb, pressed, 0u, false, &dep, &lat, &lock, &grp);
    CHECK((dep & xkb.shift_mask) == 0u);

    /* Malformed keymap fails and preserves valid state */
    CHECK(tr_xkb_load_keymap(&xkb, NULL, 10, NULL) == -1);
    CHECK(tr_xkb_load_keymap(&xkb, "x", 0, NULL) == -1);
    CHECK(tr_xkb_load_keymap(&xkb, "x", TR_XKB_MAX_KEYMAP_BYTES + 1u, NULL) == -1);
    const char embedded_nul[] = { 'a', 'b', '\0', 'c' };
    CHECK(tr_xkb_load_keymap(&xkb, embedded_nul, sizeof(embedded_nul), NULL) == -1);
    const char bad[] = "not an xkb keymap {";
    CHECK(tr_xkb_load_keymap(&xkb, bad, sizeof(bad), NULL) == -1);
    CHECK(xkb.state != NULL);

    /* Reverse lookup on real US XKB keymap */
    if (xkb.api.has_reverse_lookup) {
        tr_xkb_char_key_t key;
        CHECK(tr_xkb_lookup_char(&xkb, 'a', &key));
        CHECK(key.evdev_keycode == 30u && key.mods_mask == 0u && key.group == 0u);
        CHECK(tr_xkb_lookup_char(&xkb, 'A', &key));
        CHECK(key.evdev_keycode == 30u && key.mods_mask == xkb.shift_mask);
        CHECK(tr_xkb_lookup_char(&xkb, '@', &key));
        CHECK(key.evdev_keycode == 3u && key.mods_mask == xkb.shift_mask);
        CHECK(tr_xkb_lookup_char(&xkb, ' ', &key));
        CHECK(key.evdev_keycode == 57u && key.mods_mask == 0u);
        CHECK(tr_xkb_lookup_char(&xkb, '~', &key));
        CHECK(key.evdev_keycode == 41u && key.mods_mask == xkb.shift_mask);

        /* Digits resolve to main row, not keypad */
        for (uint32_t d = '1'; d <= '9'; ++d) {
            CHECK(tr_xkb_lookup_char(&xkb, d, &key));
            CHECK(key.evdev_keycode == (2u + (d - '1')) && key.mods_mask == 0u);
        }
        CHECK(tr_xkb_lookup_char(&xkb, '0', &key));
        CHECK(key.evdev_keycode == 11u && key.mods_mask == 0u);

        /* Every printable ASCII character resolves cleanly */
        for (uint32_t cp = 0x20u; cp <= 0x7Eu; ++cp) {
            CHECK(tr_xkb_lookup_char(&xkb, cp, &key));
            CHECK(key.evdev_keycode > 0u && key.evdev_keycode < 256u);
        }

        /* Unmapped CJK character returns false */
        CHECK(!tr_xkb_lookup_char(&xkb, 0x4E2Du, &key));
    }

    tr_xkb_destroy(&xkb);
}

static void test_utf8_and_char_lookup_fallback(void) {
    /* Valid multi-byte UTF-8 */
    const char *s = "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
    uint32_t cp = 0u;
    CHECK(tr_xkb_utf8_next(&s, &cp) && cp == 'A');
    CHECK(tr_xkb_utf8_next(&s, &cp) && cp == 0x00E9u);
    CHECK(tr_xkb_utf8_next(&s, &cp) && cp == 0x20ACu);
    CHECK(tr_xkb_utf8_next(&s, &cp) && cp == 0x1F600u);
    CHECK(!tr_xkb_utf8_next(&s, &cp));

    /* Invalid / overlong / surrogate / truncated UTF-8 advances without OOB */
    const char overlong[] = "\xC0\xAF" "x";
    s = overlong;
    CHECK(!tr_xkb_utf8_next(&s, &cp));
    CHECK(!tr_xkb_utf8_next(&s, &cp));
    CHECK(tr_xkb_utf8_next(&s, &cp) && cp == 'x');

    const char surrogate[] = "\xED\xA0\x80";
    s = surrogate;
    CHECK(!tr_xkb_utf8_next(&s, &cp));

    const char out_of_range[] = "\xF4\x90\x80\x80";
    s = out_of_range;
    CHECK(!tr_xkb_utf8_next(&s, &cp));

    const char truncated[] = "\xE2\x82";
    s = truncated;
    CHECK(!tr_xkb_utf8_next(&s, &cp));
    CHECK(!tr_xkb_utf8_next(&s, &cp));
    CHECK(!tr_xkb_utf8_next(&s, &cp));

    /* US ANSI fallback without libxkbcommon */
    tr_xkb_t unloaded;
    memset(&unloaded, 0, sizeof(unloaded));
    tr_xkb_char_key_t key;

    CHECK(tr_xkb_lookup_char(&unloaded, '\n', &key) && key.evdev_keycode == 28u && key.mods_mask == 0u);
    CHECK(tr_xkb_lookup_char(&unloaded, '\r', &key) && key.evdev_keycode == 28u && key.mods_mask == 0u);
    CHECK(tr_xkb_lookup_char(&unloaded, '\t', &key) && key.evdev_keycode == 15u && key.mods_mask == 0u);
    CHECK(!tr_xkb_lookup_char(&unloaded, 0x07u, &key));
    CHECK(!tr_xkb_lookup_char(&unloaded, 0x1Bu, &key));
    CHECK(!tr_xkb_lookup_char(&unloaded, 0x7Fu, &key));
    CHECK(!tr_xkb_lookup_char(&unloaded, 0x00E9u, &key));

    for (uint32_t cp_i = 0x20u; cp_i <= 0x7Eu; ++cp_i) {
        CHECK(tr_xkb_lookup_char(&unloaded, cp_i, &key));
        CHECK(key.evdev_keycode > 0u);
    }
    CHECK(tr_xkb_lookup_char(&unloaded, 'z', &key) && key.evdev_keycode == 44u && key.mods_mask == 0u);
    CHECK(tr_xkb_lookup_char(&unloaded, 'Z', &key) && key.evdev_keycode == 44u && key.mods_mask == 1u);
    CHECK(tr_xkb_lookup_char(&unloaded, '!', &key) && key.evdev_keycode == 2u && key.mods_mask == 1u);
}

static void test_hypr_parsing_and_security(void) {
    /* Signature validation */
    CHECK(tr_input_hypr_validate_sig("abc123_1700000000_99"));
    CHECK(!tr_input_hypr_validate_sig(""));
    CHECK(!tr_input_hypr_validate_sig(NULL));
    CHECK(!tr_input_hypr_validate_sig("."));
    CHECK(!tr_input_hypr_validate_sig(".."));
    CHECK(!tr_input_hypr_validate_sig("../foo"));
    CHECK(!tr_input_hypr_validate_sig("a/b"));
    CHECK(!tr_input_hypr_validate_sig("a\\b"));
    CHECK(!tr_input_hypr_validate_sig("a..b"));
    CHECK(!tr_input_hypr_validate_sig("bad sig"));

    /* Devices JSON: prefer main physical keyboard over virtual keyboard */
    const char *json =
        "{\"keyboards\":["
        "{\"name\":\"hl-virtual-keyboard\",\"main\":false,\"active_layout_index\":0},"
        "{\"name\":\"at-translated-set-2-keyboard\",\"main\":true,\"active_layout_index\":1}"
        "]}";
    uint32_t grp = 99u;
    char kbd[64] = {0};
    CHECK(tr_input_hypr_parse_devices_json(json, strlen(json), &grp, kbd, sizeof(kbd)));
    CHECK(grp == 1u);
    CHECK(strcmp(kbd, "at-translated-set-2-keyboard") == 0);

    /* Devices JSON: virtual keyboard marked main:true must NEVER override physical main:false */
    const char *json_virt_main =
        "{\"keyboards\":["
        "{\"name\":\"hl-virtual-keyboard\",\"main\":true,\"active_layout_index\":0},"
        "{\"name\":\"at-translated-set-2-keyboard\",\"main\":false,\"active_layout_index\":2}"
        "]}";
    grp = 99u;
    kbd[0] = '\0';
    CHECK(tr_input_hypr_parse_devices_json(
        json_virt_main, strlen(json_virt_main), &grp, kbd, sizeof(kbd)));
    CHECK(grp == 2u);
    CHECK(strcmp(kbd, "at-translated-set-2-keyboard") == 0);

    /* Devices JSON: only virtual keyboards present returns false */
    const char *json_only_virt =
        "{\"keyboards\":[{\"name\":\"hl-virtual-keyboard\",\"main\":true,\"active_layout_index\":0}]}";
    CHECK(!tr_input_hypr_parse_devices_json(
        json_only_virt, strlen(json_only_virt), &grp, kbd, sizeof(kbd)));

    /* Event line matching */
    CHECK(tr_input_hypr_parse_event_line(
        "activelayout>>at-translated-set-2-keyboard,French", kbd));
    CHECK(!tr_input_hypr_parse_event_line(
        "activelayout>>hl-virtual-keyboard,English (US)", kbd));
    CHECK(!tr_input_hypr_parse_event_line("workspace>>2", kbd));
    CHECK(!tr_input_hypr_parse_event_line("activelayout>>no-comma", kbd));
    CHECK(tr_input_hypr_parse_event_line("activelayout>>usb-kbd,French", ""));
    CHECK(!tr_input_hypr_parse_event_line("activelayout>>hl-virtual-keyboard,US", ""));
}

int main(void) {
    test_real_libxkbcommon_if_present();
    test_utf8_and_char_lookup_fallback();
    test_hypr_parsing_and_security();
    puts("test_input_xkb: OK");
    return 0;
}
