#ifndef TAILRTC_APPLE_ECP_ALT_H
#define TAILRTC_APPLE_ECP_ALT_H

typedef struct mbedtls_ecp_group {
    mbedtls_ecp_group_id id;
    mbedtls_mpi P;
    mbedtls_mpi A;
    mbedtls_mpi B;
    mbedtls_ecp_point G;
    mbedtls_mpi N;
    size_t pbits;
    size_t nbits;
    unsigned char has_cached_key;
    unsigned char cached_d[32];
    unsigned char cached_pub[65]; /* 0x04 || X || Y */
} mbedtls_ecp_group;

#endif /* TAILRTC_APPLE_ECP_ALT_H */
