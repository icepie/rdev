#ifndef TAILRTC_CNG_SHA256_ALT_H
#define TAILRTC_CNG_SHA256_ALT_H

typedef struct mbedtls_sha256_context {
    void *hash; /* BCRYPT_HASH_HANDLE */
    unsigned char reusable_ready;
} mbedtls_sha256_context;

#endif /* TAILRTC_CNG_SHA256_ALT_H */
