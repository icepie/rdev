#ifndef TAILRTC_CNG_ECP_ALT_H
#define TAILRTC_CNG_ECP_ALT_H

typedef struct mbedtls_ecp_group {
    mbedtls_ecp_group_id id;
    mbedtls_mpi P;
    mbedtls_mpi A;
    mbedtls_mpi B;
    mbedtls_ecp_point G;
    mbedtls_mpi N;
    size_t pbits;
    size_t nbits;
} mbedtls_ecp_group;

#endif /* TAILRTC_CNG_ECP_ALT_H */
