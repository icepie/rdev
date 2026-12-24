#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
// Returns an allocated device ID. Both credential buffers must hold 65 bytes.
char *nx_identity(const char *server, const char *requested, const char *legacy,
                  char *identity, char *proof);
uint64_t nx_quic_open(const char *server, const char *fingerprint, const char *device,
                      const char *identity, const char *proof);
int nx_quic_write(uint64_t id, const void *data, size_t size);
int nx_quic_read(uint64_t id, void **data);
void nx_quic_close(uint64_t id);
typedef void (*nx_io_receiver)(void *, const void *, size_t, int);
uint64_t nx_io_start(const char *server, const char *fingerprint, const char *device,
                     const char *identity, const char *proof, int telemetry, void *ctx, nx_io_receiver receive);
// 0 means the operation belongs to the control socket, 1 means sent, -1 means failed.
int nx_io_write(uint64_t id, const void *data, size_t size, int binary);
void nx_io_stop(uint64_t id);
uint64_t nx_telemetry_start(void);
void nx_telemetry_stop(uint64_t id);
char *nx_telemetry_profile(uint64_t id);
char *nx_telemetry_collect(uint64_t id, int interval_ms, int detail);
char *nx_telemetry_inspect(uint64_t id, const char *action, int32_t pid, const char *request_id);
void nx_telemetry_free(char *value);
#ifdef _WIN32
char *nx_desktop_capabilities(void);
uintptr_t nx_desktop_open(void *ctx, int (*write)(void *, const void *, size_t, int));
void nx_desktop_handle(uintptr_t id, const void *data, size_t size);
void nx_desktop_close(uintptr_t id);
#endif
#ifdef __cplusplus
}
#endif
