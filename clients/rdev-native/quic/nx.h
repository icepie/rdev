#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
uint64_t nx_quic_open(const char *server, const char *fingerprint, const char *device,
                      const char *identity, const char *proof);
int nx_quic_write(uint64_t id, const void *data, size_t size);
int nx_quic_read(uint64_t id, void **data);
void nx_quic_close(uint64_t id);
#ifdef __cplusplus
}
#endif
