#ifndef TAILRTC_PLATFORM_H
#define TAILRTC_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#if defined(_MSC_VER)
#include <BaseTsd.h>
typedef SSIZE_T ssize_t;
#endif
#ifndef strncasecmp
#define strncasecmp _strnicmp
#endif
#ifndef strcasecmp
#define strcasecmp _stricmp
#endif
typedef SOCKET tailrtc_sock_t;
#define TAILRTC_INVALID_SOCK INVALID_SOCKET
#define tailrtc_sock_is_valid(s) ((s) != INVALID_SOCKET)
#define tailrtc_sock_close(s) closesocket(s)

typedef CRITICAL_SECTION tailrtc_mutex_t;
static inline void tailrtc_mutex_init(tailrtc_mutex_t *m) { InitializeCriticalSection(m); }
static inline void tailrtc_mutex_destroy(tailrtc_mutex_t *m) { DeleteCriticalSection(m); }
static inline void tailrtc_mutex_lock(tailrtc_mutex_t *m) { EnterCriticalSection(m); }
static inline void tailrtc_mutex_unlock(tailrtc_mutex_t *m) { LeaveCriticalSection(m); }

typedef INIT_ONCE tailrtc_once_t;
#define TAILRTC_ONCE_INIT INIT_ONCE_STATIC_INIT
static inline BOOL CALLBACK tailrtc_once_trampoline(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)ctx;
    void (*fn)(void) = (void (*)(void))(uintptr_t)param;
    fn();
    return TRUE;
}
static inline void tailrtc_once(tailrtc_once_t *once, void (*fn)(void))
{
    (void)InitOnceExecuteOnce(once, tailrtc_once_trampoline, (PVOID)(uintptr_t)fn, NULL);
}

static inline ssize_t tailrtc_sendto(tailrtc_sock_t s, const void *buf, size_t len, int flags,
                                     const struct sockaddr *addr, socklen_t alen)
{
    return (ssize_t)sendto(s, (const char *)buf, (int)len, flags, addr, (int)alen);
}
static inline ssize_t tailrtc_recvfrom(tailrtc_sock_t s, void *buf, size_t len, int flags,
                                       struct sockaddr *addr, socklen_t *alen)
{
    int ialen = alen ? (int)*alen : 0;
    int n = recvfrom(s, (char *)buf, (int)len, flags, addr, alen ? &ialen : NULL);
    if (alen) *alen = (socklen_t)ialen;
    return (ssize_t)n;
}
static inline int tailrtc_setsockopt(tailrtc_sock_t s, int level, int opt, const void *val, socklen_t len)
{
    return setsockopt(s, level, opt, (const char *)val, (int)len);
}
int tailrtc_cng_random(void *ctx, unsigned char *buf, size_t len);
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int tailrtc_sock_t;
#define TAILRTC_INVALID_SOCK (-1)
#define tailrtc_sock_is_valid(s) ((s) >= 0)
#define tailrtc_sock_close(s) close(s)

typedef pthread_mutex_t tailrtc_mutex_t;
static inline void tailrtc_mutex_init(tailrtc_mutex_t *m) { pthread_mutex_init(m, NULL); }
static inline void tailrtc_mutex_destroy(tailrtc_mutex_t *m) { pthread_mutex_destroy(m); }
static inline void tailrtc_mutex_lock(tailrtc_mutex_t *m) { pthread_mutex_lock(m); }
static inline void tailrtc_mutex_unlock(tailrtc_mutex_t *m) { pthread_mutex_unlock(m); }

typedef pthread_once_t tailrtc_once_t;
#define TAILRTC_ONCE_INIT PTHREAD_ONCE_INIT
#if defined(__APPLE__)
int tailrtc_apple_random(void *ctx, unsigned char *buf, size_t len);
#else
int tailrtc_linux_random(void *ctx, unsigned char *buf, size_t len);
#endif
static inline void tailrtc_once(tailrtc_once_t *once, void (*fn)(void)) { pthread_once(once, fn); }

static inline ssize_t tailrtc_sendto(tailrtc_sock_t s, const void *buf, size_t len, int flags,
                                     const struct sockaddr *addr, socklen_t alen)
{
    return sendto(s, buf, len, flags, addr, alen);
}
static inline ssize_t tailrtc_recvfrom(tailrtc_sock_t s, void *buf, size_t len, int flags,
                                       struct sockaddr *addr, socklen_t *alen)
{
    return recvfrom(s, buf, len, flags, addr, alen);
}
static inline int tailrtc_setsockopt(tailrtc_sock_t s, int level, int opt, const void *val, socklen_t len)
{
    return setsockopt(s, level, opt, val, len);
}
#endif

#endif /* TAILRTC_PLATFORM_H */
