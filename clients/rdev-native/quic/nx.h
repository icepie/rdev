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
                     const char *identity, const char *proof, void *ctx, nx_io_receiver receive);
// 0 means the operation belongs to the control socket, 1 means sent, -1 means failed.
int nx_io_write(uint64_t id, const void *data, size_t size, int binary);
void nx_io_stop(uint64_t id);
#ifdef _WIN32
char *nx_desktop_capabilities(void);
uintptr_t nx_desktop_open(void *ctx, int (*write)(void *, const void *, size_t, int));
void nx_desktop_handle(uintptr_t id, const void *data, size_t size);
void nx_desktop_close(uintptr_t id);
#endif
#ifdef __cplusplus
}
#endif
