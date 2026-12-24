#ifndef TAILRTC_CNG_SHA1_ALT_H
#define TAILRTC_CNG_SHA1_ALT_H

typedef struct mbedtls_sha1_context {
    void *hash; /* BCRYPT_HASH_HANDLE */
    unsigned char reusable_ready;
} mbedtls_sha1_context;

#endif /* TAILRTC_CNG_SHA1_ALT_H */
