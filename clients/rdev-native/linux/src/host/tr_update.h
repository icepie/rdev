#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_UPDATE_DEFAULT_URL "https://updates.tailremote.com/latest.json"

typedef struct {
    bool available;
    char current[64];
    char latest[64];
    char notes[512];
    char release_url[320];
    char pkg_url[320];
    char sha256[65];
} tr_update_info_t;

/* Strict semver comparison: returns true iff remote and local are valid semver and remote > local. */
bool tr_update_semver_is_newer(const char *remote, const char *local);

/* Return true if url is a safe http(s) URL without whitespace or shell metacharacters. */
bool tr_update_is_safe_url(const char *url);

/* Return the manifest platform key for the current Linux distribution and architecture. */
const char *tr_update_platform_key(void);

/*
 * Parse a latest.json manifest and compare against current_version.
 * Returns true if JSON is a valid manifest with a valid semver version (setting out->available
 * accordingly), or false on malformed JSON or missing/invalid version.
 */
bool tr_update_parse_manifest(const char *json, size_t json_len,
                              const char *current_version,
                              tr_update_info_t *out);

bool tr_update_parse_manifest_for_platform(const char *json, size_t json_len,
                                           const char *current_version,
                                           const char *platform_key,
                                           tr_update_info_t *out);

/* Format the package upgrade command for an available update. */
bool tr_update_format_command(const char *latest_version, const char *pkg_url,
                              const char *sha256, char *out, size_t cap);

bool tr_update_format_command_for_platform(const char *latest_version, const char *pkg_url,
                                           const char *sha256, const char *platform_key,
                                           char *out, size_t cap);

/* Build argv[] for a known terminal launcher; returns false if term is unrecognized. */
bool tr_update_build_terminal_argv(const char *term, const char *cmd, const char *script,
                                   const char *argv_out[8]);

/* Launch a native terminal running the upgrade command. Returns false if no terminal is available. */
bool tr_update_launch_terminal(const char *latest_version, const char *pkg_url,
                               const char *sha256);

/* Fetch and parse the update manifest (respecting TAILREMOTE_UPDATE_URL and optional stop_flag). */
bool tr_update_fetch(const char *current_version, const atomic_bool *stop_flag,
                     tr_update_info_t *out);

#ifdef __cplusplus
}
#endif
