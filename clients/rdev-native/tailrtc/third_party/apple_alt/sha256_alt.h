#ifndef TAILRTC_APPLE_SHA256_ALT_H
#define TAILRTC_APPLE_SHA256_ALT_H

#include <CommonCrypto/CommonDigest.h>

typedef struct mbedtls_sha256_context {
    CC_SHA256_CTX cc;
} mbedtls_sha256_context;

#endif /* TAILRTC_APPLE_SHA256_ALT_H */
