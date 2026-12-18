/* A2-1654: streaming session implementation. See wpu_uov_svc.h. */
#include "wpu_uov_svc.h"
#include <string.h>

void wpu_uov_svc_reset(wpu_uov_svc_t *s)
{
    memset(s, 0, sizeof *s);
}

int wpu_uov_svc_begin(wpu_uov_svc_t *s, unsigned v, unsigned o)
{
    uov_params_t p;
    if (!s || v > 255 || o > 255) return -1;
    p.v = (uint8_t)v; p.o = (uint8_t)o;
    if (!uov_params_valid(&p)) return -1;
    if (uov_pk_len(&p) > WPU_UOV_SVC_MAX_PK ||
        uov_sig_len(&p) > WPU_UOV_SVC_MAX_SIG ||
        uov_digest_len(&p) > WPU_UOV_SVC_MAX_DIGEST) return -1;
    memset(s, 0, sizeof *s);
    s->params = p;
    s->pk_len = uov_pk_len(&p);
    s->sig_len = uov_sig_len(&p);
    s->digest_len = uov_digest_len(&p);
    s->active = 1;
    return 0;
}

int wpu_uov_svc_feed(wpu_uov_svc_t *s, uint8_t byte)
{
    size_t total;
    if (!s || !s->active) return -1;
    total = s->pk_len + s->sig_len + s->digest_len;
    if (s->fed >= total) { s->overflow = 1; return -1; }
    if (s->fed < s->pk_len) s->pk[s->fed] = byte;
    else if (s->fed < s->pk_len + s->sig_len) s->sig[s->fed - s->pk_len] = byte;
    else s->digest[s->fed - s->pk_len - s->sig_len] = byte;
    s->fed++;
    return 0;
}

int wpu_uov_svc_final(wpu_uov_svc_t *s)
{
    int r;
    if (!s) return -1;
    if (!s->active || s->overflow ||
        s->fed != s->pk_len + s->sig_len + s->digest_len) {
        s->active = 0;
        return -1;
    }
    r = uov_verify(&s->params, s->pk, s->pk_len, s->sig, s->sig_len,
                   s->digest, s->digest_len);
    s->active = 0;
    return r;
}
