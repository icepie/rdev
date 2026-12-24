#if (defined(__APPLE__) || defined(_WIN32))

#define MBEDTLS_ALLOW_PRIVATE_ACCESS

#include <string.h>

#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/platform_util.h>

#if defined(MBEDTLS_ECP_ALT)

static const mbedtls_ecp_curve_info k_p256_curves[] = {
    { MBEDTLS_ECP_DP_SECP256R1, 23, 256, "secp256r1" },
    { MBEDTLS_ECP_DP_NONE,       0,   0, NULL }
};

static const mbedtls_ecp_group_id k_p256_grp_ids[] = {
    MBEDTLS_ECP_DP_SECP256R1,
    MBEDTLS_ECP_DP_NONE
};

const mbedtls_ecp_curve_info *mbedtls_ecp_curve_list(void)
{
    return k_p256_curves;
}

const mbedtls_ecp_group_id *mbedtls_ecp_grp_id_list(void)
{
    return k_p256_grp_ids;
}

const mbedtls_ecp_curve_info *mbedtls_ecp_curve_info_from_grp_id(mbedtls_ecp_group_id grp_id)
{
    return (grp_id == MBEDTLS_ECP_DP_SECP256R1) ? &k_p256_curves[0] : NULL;
}

const mbedtls_ecp_curve_info *mbedtls_ecp_curve_info_from_tls_id(uint16_t tls_id)
{
    return (tls_id == 23u) ? &k_p256_curves[0] : NULL;
}

const mbedtls_ecp_curve_info *mbedtls_ecp_curve_info_from_name(const char *name)
{
    return (name && strcmp(name, "secp256r1") == 0) ? &k_p256_curves[0] : NULL;
}

mbedtls_ecp_curve_type mbedtls_ecp_get_type(const mbedtls_ecp_group *grp)
{
    return (grp && grp->id == MBEDTLS_ECP_DP_SECP256R1)
               ? MBEDTLS_ECP_TYPE_SHORT_WEIERSTRASS
               : MBEDTLS_ECP_TYPE_NONE;
}

void mbedtls_ecp_point_init(mbedtls_ecp_point *pt)
{
    if (!pt) return;
    mbedtls_mpi_init(&pt->X);
    mbedtls_mpi_init(&pt->Y);
    mbedtls_mpi_init(&pt->Z);
}

void mbedtls_ecp_point_free(mbedtls_ecp_point *pt)
{
    if (!pt) return;
    mbedtls_mpi_free(&pt->X);
    mbedtls_mpi_free(&pt->Y);
    mbedtls_mpi_free(&pt->Z);
}

void mbedtls_ecp_group_init(mbedtls_ecp_group *grp)
{
    if (grp) memset(grp, 0, sizeof(*grp));
}

void mbedtls_ecp_group_free(mbedtls_ecp_group *grp)
{
    if (!grp) return;
    mbedtls_mpi_free(&grp->P);
    mbedtls_mpi_free(&grp->A);
    mbedtls_mpi_free(&grp->B);
    mbedtls_ecp_point_free(&grp->G);
    mbedtls_mpi_free(&grp->N);
    mbedtls_platform_zeroize(grp, sizeof(*grp));
}

void mbedtls_ecp_keypair_init(mbedtls_ecp_keypair *key)
{
    if (!key) return;
    mbedtls_ecp_group_init(&key->grp);
    mbedtls_mpi_init(&key->d);
    mbedtls_ecp_point_init(&key->Q);
}

void mbedtls_ecp_keypair_free(mbedtls_ecp_keypair *key)
{
    if (!key) return;
    mbedtls_ecp_group_free(&key->grp);
    mbedtls_mpi_free(&key->d);
    mbedtls_ecp_point_free(&key->Q);
}

int mbedtls_ecp_group_load(mbedtls_ecp_group *grp, mbedtls_ecp_group_id id)
{
    if (!grp) return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    mbedtls_ecp_group_free(grp);
    if (id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_FEATURE_UNAVAILABLE;
    }
    grp->id = MBEDTLS_ECP_DP_SECP256R1;
    grp->pbits = 256u;
    grp->nbits = 256u;
    return 0;
}

int mbedtls_ecp_group_copy(mbedtls_ecp_group *dst, const mbedtls_ecp_group *src)
{
    if (!dst || !src) return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    if (dst == src) return 0;
    if (src->id == MBEDTLS_ECP_DP_NONE) {
        mbedtls_ecp_group_free(dst);
        return 0;
    }
    int ret = mbedtls_ecp_group_load(dst, src->id);
    if (ret != 0) return ret;
#if defined(__APPLE__)
    if (src->has_cached_key) {
        memcpy(dst->cached_d, src->cached_d, sizeof(dst->cached_d));
        memcpy(dst->cached_pub, src->cached_pub, sizeof(dst->cached_pub));
        dst->has_cached_key = 1u;
    }
#endif
    return 0;
}

int mbedtls_ecp_copy(mbedtls_ecp_point *P, const mbedtls_ecp_point *Q)
{
    int ret;
    if (!P || !Q) return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    if ((ret = mbedtls_mpi_copy(&P->X, &Q->X)) != 0 ||
        (ret = mbedtls_mpi_copy(&P->Y, &Q->Y)) != 0 ||
        (ret = mbedtls_mpi_copy(&P->Z, &Q->Z)) != 0) {
        return ret;
    }
    return 0;
}

int mbedtls_ecp_set_zero(mbedtls_ecp_point *pt)
{
    int ret;
    if (!pt) return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    if ((ret = mbedtls_mpi_lset(&pt->X, 1)) != 0 ||
        (ret = mbedtls_mpi_lset(&pt->Y, 1)) != 0 ||
        (ret = mbedtls_mpi_lset(&pt->Z, 0)) != 0) {
        return ret;
    }
    return 0;
}

int mbedtls_ecp_is_zero(mbedtls_ecp_point *pt)
{
    return (!pt || mbedtls_mpi_cmp_int(&pt->Z, 0) == 0) ? 1 : 0;
}

int mbedtls_ecp_point_cmp(const mbedtls_ecp_point *P, const mbedtls_ecp_point *Q)
{
    if (!P || !Q) return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    if (mbedtls_mpi_cmp_mpi(&P->X, &Q->X) == 0 &&
        mbedtls_mpi_cmp_mpi(&P->Y, &Q->Y) == 0 &&
        mbedtls_mpi_cmp_mpi(&P->Z, &Q->Z) == 0) {
        return 0;
    }
    return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
}

int mbedtls_ecp_point_read_binary(const mbedtls_ecp_group *grp,
                                  mbedtls_ecp_point *pt,
                                  const unsigned char *buf,
                                  size_t ilen)
{
    int ret;
    if (!grp || !pt || !buf || grp->id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    if (ilen == 1u && buf[0] == 0x00u) {
        return mbedtls_ecp_set_zero(pt);
    }
    if (ilen != 65u || buf[0] != 0x04u) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    if ((ret = mbedtls_mpi_read_binary(&pt->X, buf + 1u, 32u)) != 0 ||
        (ret = mbedtls_mpi_read_binary(&pt->Y, buf + 33u, 32u)) != 0 ||
        (ret = mbedtls_mpi_lset(&pt->Z, 1)) != 0) {
        return ret;
    }
    return 0;
}

int mbedtls_ecp_point_write_binary(const mbedtls_ecp_group *grp,
                                   const mbedtls_ecp_point *pt,
                                   int format,
                                   size_t *olen,
                                   unsigned char *buf,
                                   size_t buflen)
{
    int ret;
    if (!grp || !pt || !olen || !buf || grp->id != MBEDTLS_ECP_DP_SECP256R1 ||
        format != MBEDTLS_ECP_PF_UNCOMPRESSED) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    if (mbedtls_mpi_cmp_int(&pt->Z, 0) == 0) {
        *olen = 1u;
        if (buflen < 1u) return MBEDTLS_ERR_ECP_BUFFER_TOO_SMALL;
        buf[0] = 0x00u;
        return 0;
    }
    *olen = 65u;
    if (buflen < 65u) return MBEDTLS_ERR_ECP_BUFFER_TOO_SMALL;
    buf[0] = 0x04u;
    if ((ret = mbedtls_mpi_write_binary(&pt->X, buf + 1u, 32u)) != 0 ||
        (ret = mbedtls_mpi_write_binary(&pt->Y, buf + 33u, 32u)) != 0) {
        return ret;
    }
    return 0;
}

int mbedtls_ecp_tls_read_point(const mbedtls_ecp_group *grp,
                               mbedtls_ecp_point *pt,
                               const unsigned char **buf,
                               size_t buf_len)
{
    if (!grp || !pt || !buf || !*buf || buf_len < 2u) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    size_t plen = (*buf)[0];
    if (plen == 0u || 1u + plen > buf_len) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    const unsigned char *p = *buf + 1u;
    *buf += 1u + plen;
    return mbedtls_ecp_point_read_binary(grp, pt, p, plen);
}

int mbedtls_ecp_tls_write_point(const mbedtls_ecp_group *grp,
                                const mbedtls_ecp_point *pt,
                                int format,
                                size_t *olen,
                                unsigned char *buf,
                                size_t blen)
{
    if (!olen || !buf || blen < 1u) {
        return MBEDTLS_ERR_ECP_BUFFER_TOO_SMALL;
    }
    size_t plen = 0u;
    int ret = mbedtls_ecp_point_write_binary(grp, pt, format, &plen, buf + 1u, blen - 1u);
    if (ret != 0) return ret;
    buf[0] = (unsigned char)plen;
    *olen = plen + 1u;
    return 0;
}

int mbedtls_ecp_tls_read_group_id(mbedtls_ecp_group_id *grp,
                                  const unsigned char **buf,
                                  size_t len)
{
    if (!grp || !buf || !*buf || len < 3u) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    if ((*buf)[0] != MBEDTLS_ECP_TLS_NAMED_CURVE) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    uint16_t tls_id = (uint16_t)(((uint16_t)(*buf)[1] << 8) | (*buf)[2]);
    *buf += 3u;
    const mbedtls_ecp_curve_info *ci = mbedtls_ecp_curve_info_from_tls_id(tls_id);
    if (!ci) return MBEDTLS_ERR_ECP_FEATURE_UNAVAILABLE;
    *grp = ci->grp_id;
    return 0;
}

int mbedtls_ecp_tls_read_group(mbedtls_ecp_group *grp,
                               const unsigned char **buf,
                               size_t len)
{
    mbedtls_ecp_group_id id = MBEDTLS_ECP_DP_NONE;
    int ret = mbedtls_ecp_tls_read_group_id(&id, buf, len);
    if (ret != 0) return ret;
    return mbedtls_ecp_group_load(grp, id);
}

int mbedtls_ecp_tls_write_group(const mbedtls_ecp_group *grp,
                                size_t *olen,
                                unsigned char *buf,
                                size_t blen)
{
    if (!grp || !olen || !buf || grp->id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    if (blen < 3u) return MBEDTLS_ERR_ECP_BUFFER_TOO_SMALL;
    buf[0] = MBEDTLS_ECP_TLS_NAMED_CURVE;
    buf[1] = 0u;
    buf[2] = 23u;
    *olen = 3u;
    return 0;
}

int mbedtls_ecp_gen_key(mbedtls_ecp_group_id grp_id,
                        mbedtls_ecp_keypair *key,
                        int (*f_rng)(void *, unsigned char *, size_t),
                        void *p_rng)
{
    int ret = mbedtls_ecp_group_load(&key->grp, grp_id);
    if (ret != 0) return ret;
    return mbedtls_ecp_gen_keypair(&key->grp, &key->d, &key->Q, f_rng, p_rng);
}

int mbedtls_ecp_read_key(mbedtls_ecp_group_id grp_id,
                         mbedtls_ecp_keypair *key,
                         const unsigned char *buf,
                         size_t buflen)
{
    if (!key || !buf || grp_id != MBEDTLS_ECP_DP_SECP256R1 || buflen != 32u) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    int ret = mbedtls_ecp_group_load(&key->grp, grp_id);
    if (ret == 0) ret = mbedtls_mpi_read_binary(&key->d, buf, buflen);
    if (ret == 0) ret = mbedtls_ecp_check_privkey(&key->grp, &key->d);
    return ret;
}

int mbedtls_ecp_write_key_ext(const mbedtls_ecp_keypair *key,
                              size_t *olen,
                              unsigned char *buf,
                              size_t buflen)
{
    if (!key || !olen || !buf || key->grp.id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    if (buflen < 32u) return MBEDTLS_ERR_ECP_BUFFER_TOO_SMALL;
    *olen = 32u;
    return mbedtls_mpi_write_binary(&key->d, buf, 32u);
}

int mbedtls_ecp_mul(mbedtls_ecp_group *grp,
                    mbedtls_ecp_point *R,
                    const mbedtls_mpi *m,
                    const mbedtls_ecp_point *P,
                    int (*f_rng)(void *, unsigned char *, size_t),
                    void *p_rng)
{
    (void)grp; (void)R; (void)m; (void)P; (void)f_rng; (void)p_rng;
    return MBEDTLS_ERR_ECP_FEATURE_UNAVAILABLE;
}

#endif /* MBEDTLS_ECP_ALT */

#if defined(MBEDTLS_ECDH_GEN_PUBLIC_ALT)
int mbedtls_ecdh_gen_public(mbedtls_ecp_group *grp,
                            mbedtls_mpi *d,
                            mbedtls_ecp_point *Q,
                            int (*f_rng)(void *, unsigned char *, size_t),
                            void *p_rng)
{
    return mbedtls_ecp_gen_keypair(grp, d, Q, f_rng, p_rng);
}
#endif

#if defined(MBEDTLS_ECDSA_GENKEY_ALT)
int mbedtls_ecdsa_genkey(mbedtls_ecdsa_context *ctx,
                         mbedtls_ecp_group_id gid,
                         int (*f_rng)(void *, unsigned char *, size_t),
                         void *p_rng)
{
    return mbedtls_ecp_gen_key(gid, ctx, f_rng, p_rng);
}
#endif

#else
typedef int tailrtc_ecp_p256_alt_unused_t;
#endif /* __APPLE__ || _WIN32 */
