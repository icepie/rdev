#ifndef TAILRTC_CNG_AES_ALT_H
#define TAILRTC_CNG_AES_ALT_H

typedef struct mbedtls_aes_context {
    void *key; /* BCRYPT_KEY_HANDLE */
} mbedtls_aes_context;

#endif /* TAILRTC_CNG_AES_ALT_H */
