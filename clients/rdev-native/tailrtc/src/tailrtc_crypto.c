#include "tailrtc_internal.h"

#include <limits.h>
#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#if !defined(__APPLE__)
#include <sys/random.h>
#endif
#endif

#if defined(TAILRTC_CRYPTO_OPENSSL)
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#else
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
int tailrtc_linux_random(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    if (len == 0u) {
        return 0;
    }
    if (!buf) {
        return -1;
    }
    size_t off = 0u;
    while (off < len) {
        ssize_t n = getrandom(buf + off, len - off, 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && errno == ENOSYS) {
            int flags = O_RDONLY;
#ifdef O_CLOEXEC
            flags |= O_CLOEXEC;
#endif
            int fd = open("/dev/urandom", flags);
            if (fd < 0) {
                return -1;
            }
            while (off < len) {
                ssize_t r = read(fd, buf + off, len - off);
                if (r > 0) {
                    off += (size_t)r;
                } else if (r < 0 && errno == EINTR) {
                    continue;
                } else {
                    close(fd);
                    return -1;
                }
            }
            close(fd);
            return 0;
        }
        return -1;
    }
    return 0;
}
#endif

int tailrtc_random_bytes(uint8_t *out, size_t len)
{
#if defined(TAILRTC_CRYPTO_OPENSSL)
    if (len == 0u) {
        return 0;
    }
    if (!out || len > (size_t)INT_MAX) {
        return -1;
    }
    return RAND_bytes(out, (int)len) == 1 ? 0 : -1;
#elif defined(_WIN32)
    return tailrtc_cng_random(NULL, out, len) == 0 ? 0 : -1;
#elif defined(__APPLE__)
    return tailrtc_apple_random(NULL, out, len) == 0 ? 0 : -1;
#else
    return tailrtc_linux_random(NULL, out, len) == 0 ? 0 : -1;
#endif
}

void tailrtc_zeroize(void *buf, size_t len)
{
    if (!buf || len == 0u) {
        return;
    }
#if defined(TAILRTC_CRYPTO_OPENSSL)
    OPENSSL_cleanse(buf, len);
#else
    mbedtls_platform_zeroize(buf, len);
#endif
}

int tailrtc_hmac_sha1(const uint8_t *key, size_t key_len,
                      const uint8_t *data, size_t data_len,
                      uint8_t out[20])
{
    if (!key || !data || !out) {
        return -1;
    }
#if defined(TAILRTC_CRYPTO_OPENSSL)
    if (key_len > (size_t)INT_MAX) {
        return -1;
    }
    unsigned int out_len = 0u;
    return (HMAC(EVP_sha1(), key, (int)key_len, data, data_len, out, &out_len) != NULL &&
            out_len == 20u) ? 0 : -1;
#else
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (!md) {
        return -1;
    }
    return mbedtls_md_hmac(md, key, key_len, data, data_len, out) == 0 ? 0 : -1;
#endif
}

int tailrtc_hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t out[32])
{
    if (!key || !data || !out) {
        return -1;
    }
#if defined(TAILRTC_CRYPTO_OPENSSL)
    if (key_len > (size_t)INT_MAX) {
        return -1;
    }
    unsigned int out_len = 0u;
    return (HMAC(EVP_sha256(), key, (int)key_len, data, data_len, out, &out_len) != NULL &&
            out_len == 32u) ? 0 : -1;
#else
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) {
        return -1;
    }
    return mbedtls_md_hmac(md, key, key_len, data, data_len, out) == 0 ? 0 : -1;
#endif
}
