#ifndef TAILRTC_APPLE_AES_ALT_H
#define TAILRTC_APPLE_AES_ALT_H

#include <CommonCrypto/CommonCryptor.h>

typedef struct mbedtls_aes_context {
    CCCryptorRef enc;
} mbedtls_aes_context;

#endif /* TAILRTC_APPLE_AES_ALT_H */
