#include "tr_update.h"
#include "tr_json.h"
#include "tr_proc.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int parts[4];
    int count;
    char prerelease[64];
} tr_semver_t;

static bool validate_dot_identifiers(const char *s, size_t len) {
    if (!s || len == 0) return false;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && s[i] != '.') {
            unsigned char c = (unsigned char)s[i];
            if (!(isalnum(c) || c == '-')) return false;
            i++;
        }
        if (i == start) return false;
        if (i < len) {
            i++;
            if (i == len) return false;
        }
    }
    return true;
}

static bool parse_semver_strict(const char *raw, tr_semver_t *out,
                                char *norm_out, size_t norm_cap) {
    if (!raw || !out) return false;
    memset(out, 0, sizeof(*out));
    if (norm_out && norm_cap > 0) norm_out[0] = '\0';

    while (*raw && (*raw == ' ' || *raw == '\t' || *raw == '\r' || *raw == '\n')) {
        raw++;
    }
    if (*raw == 'v' || *raw == 'V') {
        raw++;
    }
    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t' ||
                       raw[len - 1] == '\r' || raw[len - 1] == '\n')) {
        len--;
    }
    if (len == 0 || len >= 64) return false;

    size_t core_end = len;
    const char *plus = (const char *)memchr(raw, '+', len);
    if (plus) {
        size_t plus_pos = (size_t)(plus - raw);
        if (!validate_dot_identifiers(raw + plus_pos + 1, len - plus_pos - 1)) return false;
        core_end = plus_pos;
    }

    const char *dash = (const char *)memchr(raw, '-', core_end);
    if (dash) {
        size_t dash_pos = (size_t)(dash - raw);
        size_t pre_len = core_end - dash_pos - 1;
        if (pre_len == 0 || pre_len >= sizeof(out->prerelease) ||
            !validate_dot_identifiers(raw + dash_pos + 1, pre_len)) {
            return false;
        }
        memcpy(out->prerelease, raw + dash_pos + 1, pre_len);
        out->prerelease[pre_len] = '\0';
        core_end = dash_pos;
    }

    if (core_end == 0) return false;

    int part_idx = 0;
    size_t i = 0;
    while (i < core_end) {
        if (part_idx >= 4) return false;
        size_t start = i;
        int val = 0;
        while (i < core_end && raw[i] != '.') {
            if (raw[i] < '0' || raw[i] > '9') return false;
            if (val > 999999) return false;
            val = val * 10 + (raw[i] - '0');
            i++;
        }
        if (i == start) return false;
        out->parts[part_idx++] = val;
        if (i < core_end) {
            i++;
            if (i == core_end) return false;
        }
    }

    if (part_idx < 2) return false;
    out->count = part_idx;

    if (norm_out && norm_cap > 0) {
        size_t copy_len = len < norm_cap - 1 ? len : norm_cap - 1;
        memcpy(norm_out, raw, copy_len);
        norm_out[copy_len] = '\0';
    }
    return true;
}

static bool is_all_digits(const char *s, size_t len) {
    if (len == 0) return false;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

static int compare_numeric_ident(const char *a, size_t alen, const char *b, size_t blen) {
    while (alen > 1 && *a == '0') { a++; alen--; }
    while (blen > 1 && *b == '0') { b++; blen--; }
    if (alen != blen) return alen > blen ? 1 : -1;
    int cmp = memcmp(a, b, alen);
    return cmp > 0 ? 1 : (cmp < 0 ? -1 : 0);
}

static int compare_prerelease(const char *a, const char *b) {
    const char *pa = a;
    const char *pb = b;
    while (*pa && *pb) {
        const char *da = strchr(pa, '.');
        const char *db = strchr(pb, '.');
        size_t alen = da ? (size_t)(da - pa) : strlen(pa);
        size_t blen = db ? (size_t)(db - pb) : strlen(pb);

        bool anum = is_all_digits(pa, alen);
        bool bnum = is_all_digits(pb, blen);
        int cmp = 0;
        if (anum && bnum) {
            cmp = compare_numeric_ident(pa, alen, pb, blen);
        } else if (anum != bnum) {
            cmp = anum ? -1 : 1;
        } else {
            size_t min_len = alen < blen ? alen : blen;
            cmp = memcmp(pa, pb, min_len);
            if (cmp == 0 && alen != blen) {
                cmp = alen > blen ? 1 : -1;
            }
        }
        if (cmp != 0) return cmp > 0 ? 1 : -1;

        pa = da ? (da + 1) : (pa + alen);
        pb = db ? (db + 1) : (pb + blen);
    }
    if (*pa) return 1;
    if (*pb) return -1;
    return 0;
}

bool tr_update_semver_is_newer(const char *remote, const char *local) {
    tr_semver_t r, l;
    if (!parse_semver_strict(remote, &r, NULL, 0)) return false;
    if (!parse_semver_strict(local, &l, NULL, 0)) return false;

    for (int i = 0; i < 4; ++i) {
        if (r.parts[i] != l.parts[i]) {
            return r.parts[i] > l.parts[i];
        }
    }
    bool r_pre = r.prerelease[0] != '\0';
    bool l_pre = l.prerelease[0] != '\0';
    if (!r_pre && !l_pre) return false;
    if (!r_pre && l_pre) return true;
    if (r_pre && !l_pre) return false;
    return compare_prerelease(r.prerelease, l.prerelease) > 0;
}

bool tr_update_is_safe_url(const char *url) {
    if (!url) return false;
    size_t prefix = 0;
    if (strncmp(url, "https://", 8) == 0) {
        prefix = 8;
    } else if (strncmp(url, "http://", 7) == 0) {
        prefix = 7;
    } else {
        return false;
    }
    size_t len = strlen(url);
    if (len <= prefix || len >= 312) return false;
    for (size_t i = prefix; i < len; ++i) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7F) return false;
        switch (c) {
        case '\'': case '"': case '`': case '$': case ';': case '|':
        case '&':  case '<': case '>': case '(': case ')': case '\\':
        case '{':  case '}': case '*': case '[': case ']':
            return false;
        default:
            break;
        }
    }
    return true;
}

static bool normalize_sha256_hex(const char *raw, char out[65]) {
    if (!raw || !out) return false;
    size_t len = strlen(raw);
    if (len != 64) return false;
    for (size_t i = 0; i < 64; ++i) {
        unsigned char c = (unsigned char)raw[i];
        if (!isxdigit(c)) return false;
        out[i] = (char)tolower(c);
    }
    out[64] = '\0';
    return true;
}

static bool is_trusted_pkg_url(const char *url) {
    if (!tr_update_is_safe_url(url)) return false;
    return strncmp(url, "https://github.com/LewisOrton/tailremote/releases/download/", 59) == 0 ||
           strncmp(url, "https://dl.tailremote.com/releases/", 35) == 0;
}

const char *tr_update_platform_key(void) {
    if (access("/var/lib/dpkg/status", R_OK) == 0 &&
        access("/var/lib/pacman/local", F_OK) != 0) {
#if defined(__aarch64__) || defined(__arm64__)
        return "linux-deb-arm64";
#else
        return "linux-deb-amd64";
#endif
    }
    return "linux-arch-x86_64";
}

bool tr_update_parse_manifest_for_platform(const char *json, size_t json_len,
                                           const char *current_version,
                                           const char *platform_key,
                                           tr_update_info_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (current_version && current_version[0]) {
        snprintf(out->current, sizeof(out->current), "%s", current_version);
    }
    if (!json || json_len == 0) return false;

    const char *plat_key = (platform_key && platform_key[0]) ? platform_key : tr_update_platform_key();

    tr_jv_t *root = tr_json_parse(json, json_len);
    if (!root || !tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }

    const tr_jv_t *platforms = tr_jv_get(root, "platforms");
    const tr_jv_t *linux_plat = tr_jv_is_obj(platforms)
                                    ? tr_jv_get(platforms, plat_key)
                                    : NULL;

    const char *raw_ver = NULL;
    if (tr_jv_is_obj(linux_plat)) {
        const char *pv = tr_jv_str(tr_jv_get(linux_plat, "version"), NULL);
        if (pv && pv[0]) raw_ver = pv;
    }
    if (!raw_ver) {
        const char *tv = tr_jv_str(tr_jv_get(root, "version"), NULL);
        if (tv && tv[0]) raw_ver = tv;
    }

    tr_semver_t parsed_ver;
    char norm_ver[64];
    if (!raw_ver || !parse_semver_strict(raw_ver, &parsed_ver, norm_ver, sizeof(norm_ver))) {
        tr_json_free(root);
        return false;
    }

    snprintf(out->latest, sizeof(out->latest), "%s", norm_ver);
    out->available = current_version && tr_update_semver_is_newer(norm_ver, current_version);

    const char *notes = tr_jv_str(tr_jv_get(root, "notes"), NULL);
    if (notes && notes[0]) {
        snprintf(out->notes, sizeof(out->notes), "%s", notes);
    }

    const char *rel_url = tr_jv_str(tr_jv_get(root, "releaseUrl"), NULL);
    if (rel_url && tr_update_is_safe_url(rel_url)) {
        snprintf(out->release_url, sizeof(out->release_url), "%s", rel_url);
    } else {
        snprintf(out->release_url, sizeof(out->release_url),
                 "https://github.com/LewisOrton/tailremote/releases/tag/v%s", norm_ver);
    }

    if (tr_jv_is_obj(linux_plat)) {
        const char *pkg = NULL;
        const tr_jv_t *urls = tr_jv_get(linux_plat, "urls");
        if (tr_jv_is_arr(urls) && tr_jv_len(urls) > 0) {
            pkg = tr_jv_str(tr_jv_at(urls, 0), NULL);
        }
        if (!pkg || !pkg[0]) {
            pkg = tr_jv_str(tr_jv_get(linux_plat, "url"), NULL);
        }
        if (pkg && tr_update_is_safe_url(pkg)) {
            snprintf(out->pkg_url, sizeof(out->pkg_url), "%s", pkg);
        }
        const char *sha = tr_jv_str(tr_jv_get(linux_plat, "sha256"), NULL);
        if (sha) {
            (void)normalize_sha256_hex(sha, out->sha256);
        }
    }

    tr_json_free(root);
    return true;
}

bool tr_update_parse_manifest(const char *json, size_t json_len,
                              const char *current_version,
                              tr_update_info_t *out) {
    return tr_update_parse_manifest_for_platform(json, json_len, current_version,
                                                 tr_update_platform_key(), out);
}

bool tr_update_format_command_for_platform(const char *latest_version, const char *pkg_url,
                                           const char *sha256, const char *platform_key,
                                           char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';

    tr_semver_t parsed;
    char norm_ver[64];
    if (!latest_version || !parse_semver_strict(latest_version, &parsed, norm_ver, sizeof(norm_ver))) {
        return false;
    }

    const char *plat = (platform_key && platform_key[0]) ? platform_key : tr_update_platform_key();
    bool is_deb = strcmp(plat, "linux-deb-amd64") == 0 || strcmp(plat, "linux-deb-arm64") == 0;

    char url_buf[320];
    if (pkg_url && is_trusted_pkg_url(pkg_url)) {
        snprintf(url_buf, sizeof(url_buf), "%s", pkg_url);
    } else if (is_deb) {
        const char *deb_arch = strcmp(plat, "linux-deb-arm64") == 0 ? "arm64" : "amd64";
        snprintf(url_buf, sizeof(url_buf),
                 "https://github.com/LewisOrton/tailremote/releases/download/v%s/tailremote_%s_%s.deb",
                 norm_ver, norm_ver, deb_arch);
    } else {
        snprintf(url_buf, sizeof(url_buf),
                 "https://github.com/LewisOrton/tailremote/releases/download/v%s/tailremote-%s-1-x86_64.pkg.tar.zst",
                 norm_ver, norm_ver);
    }

    char sha_norm[65];
    char sha_clause[144] = { 0 };
    if (sha256 && normalize_sha256_hex(sha256, sha_norm)) {
        snprintf(sha_clause, sizeof(sha_clause),
                 "printf '%%s  %%s\\n' '%s' \"$f\" | sha256sum -c - && ",
                 sha_norm);
    }

    int n = 0;
    if (is_deb) {
        const char *deb_arch = strcmp(plat, "linux-deb-arm64") == 0 ? "arm64" : "amd64";
        n = snprintf(out, cap,
                     "d=$(mktemp -d) && (trap 'rm -rf \"$d\"' EXIT; "
                     "f=\"$d/tailremote-%s-%s.deb\"; curl -fsSL -o \"$f\" '%s' && "
                     "%ssudo apt-get install -y \"$f\" && "
                     "systemctl --user daemon-reload && "
                     "(! systemctl --user is-enabled --quiet tailremote-host.service || "
                     "systemctl --user reenable tailremote-host.service) && "
                     "systemctl --user restart tailremote-host.service)",
                     norm_ver, deb_arch, url_buf, sha_clause);
    } else {
        n = snprintf(out, cap,
                     "d=$(mktemp -d) && (trap 'rm -rf \"$d\"' EXIT; "
                     "f=\"$d/tailremote-%s-1-x86_64.pkg.tar.zst\"; curl -fsSL -o \"$f\" '%s' && "
                     "%ssudo pacman -U \"$f\" && "
                     "systemctl --user daemon-reload && "
                     "(! systemctl --user is-enabled --quiet tailremote-host.service || "
                     "systemctl --user reenable tailremote-host.service) && "
                     "systemctl --user restart tailremote-host.service)",
                     norm_ver, url_buf, sha_clause);
    }
    return n > 0 && (size_t)n < cap;
}

bool tr_update_format_command(const char *latest_version, const char *pkg_url,
                              const char *sha256, char *out, size_t cap) {
    return tr_update_format_command_for_platform(latest_version, pkg_url, sha256,
                                                 tr_update_platform_key(), out, cap);
}

bool tr_update_build_terminal_argv(const char *term, const char *cmd, const char *script,
                                   const char *argv_out[8]) {
    if (!term || !term[0] || !cmd || !cmd[0] || !script || !script[0] || !argv_out) {
        return false;
    }
    int argc = 0;
    if (strcmp(term, "omarchy-launch-floating-terminal-with-presentation") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = cmd;
        argv_out[argc] = NULL;
        return true;
    }
    if (strcmp(term, "xdg-terminal-exec") == 0 || strcmp(term, "foot") == 0) {
        argv_out[argc++] = term;
    } else if (strcmp(term, "ghostty") == 0 || strcmp(term, "alacritty") == 0 ||
               strcmp(term, "konsole") == 0 || strcmp(term, "xterm") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "-e";
    } else if (strcmp(term, "kitty") == 0 || strcmp(term, "gnome-terminal") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "--";
    } else if (strcmp(term, "wezterm") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "start";
        argv_out[argc++] = "--";
    } else if (strcmp(term, "xfce4-terminal") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "-x";
    } else {
        return false;
    }
    argv_out[argc++] = "bash";
    argv_out[argc++] = "-c";
    argv_out[argc++] = script;
    argv_out[argc] = NULL;
    return true;
}

bool tr_update_launch_terminal(const char *latest_version, const char *pkg_url,
                               const char *sha256) {
    char cmd[1024];
    if (!tr_update_format_command(latest_version, pkg_url, sha256, cmd, sizeof(cmd))) {
        return false;
    }
    char script[1152];
    int sn = snprintf(script, sizeof(script),
                      "%s || { echo ''; read -rp 'Press Enter to close...'; }",
                      cmd);
    if (sn <= 0 || (size_t)sn >= sizeof(script)) return false;

    static const char *const k_terms[] = {
        "omarchy-launch-floating-terminal-with-presentation",
        "xdg-terminal-exec",
        "ghostty",
        "alacritty",
        "kitty",
        "foot",
        "wezterm",
        "gnome-terminal",
        "konsole",
        "xfce4-terminal",
        "xterm",
        NULL
    };
    for (size_t i = 0; k_terms[i]; ++i) {
        if (!tr_proc_find_in_path(k_terms[i])) continue;
        const char *argv[8];
        if (!tr_update_build_terminal_argv(k_terms[i], cmd, script, argv)) continue;
        if (tr_proc_spawn_detached_check(argv, NULL, 250) == 0) {
            return true;
        }
    }
    return false;
}

bool tr_update_fetch(const char *current_version, const atomic_bool *stop_flag,
                     tr_update_info_t *out) {
    if (!out || !current_version || !current_version[0]) return false;
    if (stop_flag && atomic_load(stop_flag)) return false;

    const char *url = getenv("TAILREMOTE_UPDATE_URL");
    if (!url || !url[0]) {
        url = TR_UPDATE_DEFAULT_URL;
    }
    if (!tr_update_is_safe_url(url)) return false;

    char ua[96];
    snprintf(ua, sizeof(ua), "TailRemote-Updater/%s", current_version);

    const char *argv[] = {
        "curl",
        "-fsSL",
        "--max-time", "8",
        "--connect-timeout", "5",
        "-H", "Accept: application/json",
        "-H", "Cache-Control: no-cache",
        "-A", ua,
        "--", url,
        NULL
    };

    char *body = NULL;
    size_t body_len = 0;
    int exit_code = -1;
    if (tr_proc_capture_cancellable(argv, 10000, 256 * 1024, false, stop_flag,
                                    &body, &body_len, &exit_code) != 0) {
        free(body);
        return false;
    }
    if (exit_code != 0 || !body || body_len == 0) {
        free(body);
        return false;
    }

    bool ok = tr_update_parse_manifest(body, body_len, current_version, out);
    free(body);
    return ok;
}
