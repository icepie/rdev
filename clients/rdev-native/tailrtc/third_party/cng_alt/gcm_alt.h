#ifndef TAILRTC_CNG_GCM_ALT_H
#define TAILRTC_CNG_GCM_ALT_H

typedef struct mbedtls_gcm_context {
    void *key; /* BCRYPT_KEY_HANDLE */
} mbedtls_gcm_context;

#endif /* TAILRTC_CNG_GCM_ALT_H */
