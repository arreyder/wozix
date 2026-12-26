/* Host reference model for the dynamic WPU runtime ABI v1 (A2-3803).
 * Deterministic streaming session/fuel/output/error modelling around
 * wpu_verify() and wpu_vm_exec_fuel(); zero dynamic allocation. */
#include "wpu_rt_host.h"

#include <string.h>

static void invalidate_output(wpu_rt_host_t *c)
{
    c->out_len = 0u;
    c->out_pos = 0u;
    c->has_output = 0;
}

int wpu_rt_probe_route(wpu_rt_probe_model_t *m)
{
    if (m == NULL)
        return WPU_RT_ROUTE_SW;
    /* Read-only probe: no writes, no lease creation. */
    if (!m->offload_enabled)
        return WPU_RT_ROUTE_SW;
    if (m->id0 != 0x57u || m->id1 != 0x50u || m->slot != 1u)
        return WPU_RT_ROUTE_SW;
    if ((m->caps & WPU_S1F_CAP_RUNTIME) == 0u)
        return WPU_RT_ROUTE_SW;
    return WPU_RT_ROUTE_RUNTIME;
}

uint32_t wpu_rt_host_info(uint32_t selector)
{
    switch (selector) {
    case WPU_RT_INFO_SIGNATURE: return WPU_RT_SIGNATURE;
    case WPU_RT_INFO_ABI_VERSION: return WPU_RT_ABI_VERSION;
    case WPU_RT_INFO_MAX_MODULE_BYTES: return WPU_RT_MAX_MODULE_BYTES;
    case WPU_RT_INFO_MAX_ARENA_BYTES: return WPU_RT_MAX_ARENA_BYTES;
    case WPU_RT_INFO_MAX_INSTRUCTION_BUDGET:
        return WPU_RT_MAX_INSTRUCTION_BUDGET;
    case WPU_RT_INFO_MAX_STACK_ENTRIES: return WPU_RT_MAX_STACK_ENTRIES;
    case WPU_RT_INFO_MAX_LOAD_CHUNK_BYTES:
        return WPU_RT_MAX_LOAD_CHUNK_BYTES;
    case WPU_RT_INFO_MAX_STREAM_CHUNK_BYTES:
        return WPU_RT_MAX_STREAM_CHUNK_BYTES;
    case WPU_RT_INFO_MAX_EXEC_ONESHOT_BYTES:
        return WPU_RT_MAX_EXEC_ONESHOT_BYTES;
    case WPU_RT_INFO_MAX_OUTPUT_BYTES: return WPU_RT_MAX_OUTPUT_BYTES;
    case WPU_RT_INFO_MAX_MODULES: return WPU_RT_MAX_MODULES;
    case WPU_RT_INFO_STREAM_WINDOW_BYTES: return WPU_RT_STREAM_WINDOW_BYTES;
    case WPU_RT_INFO_FEATURE_FLAGS: return WPU_RT_FEATURE_FLAGS_V1;
    case WPU_RT_INFO_STAGE_BYTES: return WPU_RT_STAGE_BYTES;
    default: return 0u;
    }
}

void wpu_rt_host_init(wpu_rt_host_t *c, uint8_t *arena, size_t arena_cap)
{
    if (c == NULL)
        return;
    memset(c, 0, sizeof(*c));
    c->arena = arena;
    c->arena_cap = arena_cap;
}

int wpu_rt_host_load(wpu_rt_host_t *c, const uint8_t *image, size_t len)
{
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    int rc;

    if (c == NULL)
        return WPU_RT_ERR_BAD_STATE;
    if (c->session_active) {
        c->last_err = WPU_RT_ERR_BAD_STATE;
        c->last_detail = 0u;
        return WPU_RT_ERR_BAD_STATE;
    }
    if (image == NULL || len == 0u || len > WPU_RT_MAX_MODULE_BYTES) {
        c->last_err = WPU_S1F_ERR_TOO_BIG;
        c->last_detail = 0u;
        return WPU_S1F_ERR_TOO_BIG;
    }
    rc = wpu_verify(image, len);
    if (rc != WPU_OK) {
        c->last_err = WPU_RT_ERR_VERIFY;
        c->last_detail = (uint32_t)rc;
        return WPU_RT_ERR_VERIFY;
    }
    rc = wpu_parse_header(image, len, &hdr, &code);
    if (rc != WPU_OK) {
        c->last_err = WPU_RT_ERR_VERIFY;
        c->last_detail = (uint32_t)rc;
        return WPU_RT_ERR_VERIFY;
    }
    (void)code;
    memcpy(c->image, image, len);
    c->image_len = (uint32_t)len;
    c->hdr = hdr;
    c->loaded = 1;
    c->result = 0u;
    c->last_err = WPU_S1F_ERR_OK;
    c->last_detail = 0u;
    return WPU_S1F_ERR_OK;
}

int wpu_rt_host_unload(wpu_rt_host_t *c, uint32_t module_id)
{
    if (c == NULL)
        return WPU_RT_ERR_BAD_STATE;
    if (c->session_active) {
        c->last_err = WPU_RT_ERR_BAD_STATE;
        c->last_detail = 0u;
        return WPU_RT_ERR_BAD_STATE;
    }
    if (!c->loaded || c->hdr.module_id != module_id) {
        c->last_err = WPU_RT_ERR_NO_MODULE;
        c->last_detail = 0u;
        return WPU_RT_ERR_NO_MODULE;
    }
    c->loaded = 0;
    c->image_len = 0u;
    c->result = 0u;
    c->last_err = WPU_S1F_ERR_OK;
    c->last_detail = 0u;
    invalidate_output(c);
    return WPU_S1F_ERR_OK;
}

int wpu_rt_host_reset(wpu_rt_host_t *c)
{
    if (c == NULL)
        return WPU_RT_ERR_BAD_STATE;
    c->session_active = 0;
    c->loaded = 0;
    c->image_len = 0u;
    c->result = 0u;
    c->last_err = WPU_S1F_ERR_OK;
    c->last_detail = 0u;
    invalidate_output(c);
    c->reset_gen++;
    return WPU_S1F_ERR_OK;
}

int wpu_rt_host_cancel(wpu_rt_host_t *c)
{
    if (c == NULL)
        return WPU_RT_ERR_BAD_STATE;
    invalidate_output(c);
    c->result = 0u;
    if (c->session_active) {
        c->session_active = 0;
        c->last_err = WPU_RT_ERR_CANCELLED;
        c->last_detail = 0u;
        return WPU_RT_ERR_CANCELLED;
    }
    c->last_err = WPU_S1F_ERR_OK;
    c->last_detail = 0u;
    return WPU_S1F_ERR_OK;
}

uint8_t wpu_rt_host_fifo_read(wpu_rt_host_t *c)
{
    if (c == NULL || !c->has_output || c->out_pos >= c->out_len)
        return 0u;
    return c->out_buf[c->out_pos++];
}

static int rt_err_from_vm(int rc)
{
    switch (rc) {
    case WPU_ERR_FUEL: return WPU_RT_ERR_FUEL;
    case WPU_ERR_BOUNDS: return WPU_RT_ERR_BOUNDS;
    case WPU_ERR_TRAP: return WPU_RT_ERR_TRAP;
    case WPU_ERR_CAP: return WPU_RT_ERR_CAP;
    case WPU_ERR_FORMAT:
    case WPU_ERR_VERIFY: return WPU_RT_ERR_VERIFY;
    default: return WPU_RT_ERR_BAD_STATE;
    }
}

static int abort_session_error(wpu_rt_host_t *c, int rt_err, uint32_t detail)
{
    c->session_active = 0;
    c->result = 0u;
    invalidate_output(c);
    c->last_err = (uint32_t)rt_err;
    c->last_detail = detail;
    return rt_err;
}

/* Publish final output per §3.4.1 rule 3 / §3.4.2 rule 3. */
static int publish_output(wpu_rt_host_t *c, uint32_t vm_result)
{
    uint32_t actual = (c->hdr.caps & WPU_CAP_OUT_LEN) ? vm_result
                                                       : c->max_out_len;
    if (actual > c->max_out_len || actual > WPU_RT_MAX_OUTPUT_BYTES)
        return abort_session_error(c, WPU_S1F_ERR_OVERFLOW, 0u);
    memcpy(c->out_buf, c->arena, actual);
    c->out_len = actual;
    c->out_pos = 0u;
    c->has_output = 1;
    c->result = vm_result;
    c->last_err = WPU_S1F_ERR_OK;
    c->last_detail = 0u;
    return WPU_S1F_ERR_OK;
}

int wpu_rt_host_exec_oneshot(wpu_rt_host_t *c, uint32_t module_id,
                             const uint8_t *in, size_t in_len,
                             uint32_t max_out_len)
{
    wpu_vm_t vm;
    uint32_t res = 0u;
    int rc;

    if (c == NULL || c->arena == NULL)
        return WPU_RT_ERR_BAD_STATE;
    if (c->session_active) {
        c->last_err = WPU_RT_ERR_BAD_STATE;
        c->last_detail = 0u;
        return WPU_RT_ERR_BAD_STATE;
    }
    if (!c->loaded || c->hdr.module_id != module_id) {
        c->last_err = WPU_RT_ERR_NO_MODULE;
        c->last_detail = 0u;
        return WPU_RT_ERR_NO_MODULE;
    }
    if (max_out_len > WPU_RT_MAX_OUTPUT_BYTES ||
        max_out_len > c->hdr.mem_ceiling) {
        c->last_err = WPU_RT_ERR_BAD_PAYLOAD;
        c->last_detail = 0u;
        return WPU_RT_ERR_BAD_PAYLOAD;
    }
    if (in_len > WPU_RT_MAX_EXEC_ONESHOT_BYTES ||
        in_len > c->hdr.mem_ceiling || in_len > c->arena_cap) {
        c->last_err = WPU_S1F_ERR_TOO_BIG;
        c->last_detail = 0u;
        return WPU_S1F_ERR_TOO_BIG;
    }
    if (c->hdr.mem_ceiling > c->arena_cap) {
        c->last_err = WPU_RT_ERR_BOUNDS;
        c->last_detail = (uint32_t)WPU_ERR_BOUNDS;
        return WPU_RT_ERR_BOUNDS;
    }
    invalidate_output(c);
    memset(c->arena, 0, c->hdr.mem_ceiling);
    if (in_len > 0u && in != NULL)
        memcpy(c->arena, in, in_len);
    c->max_out_len = max_out_len;
    c->last_vm_steps = 0u;
    rc = wpu_vm_exec_fuel(c->image, c->image_len, c->arena, c->arena_cap,
                          &vm, (uint32_t)in_len, c->hdr.fuel_budget, &res);
    c->last_vm_steps = (uint32_t)vm.steps;
    if (rc != WPU_OK) {
        int re = rt_err_from_vm(rc);
        c->result = 0u;
        c->last_err = (uint32_t)re;
        c->last_detail = (uint32_t)rc;
        return re;
    }
    return publish_output(c, res);
}

int wpu_rt_host_exec_begin(wpu_rt_host_t *c, uint32_t module_id,
                           uint32_t max_out_len)
{
    if (c == NULL || c->arena == NULL)
        return WPU_RT_ERR_BAD_STATE;
    if (c->session_active) {
        c->last_err = WPU_RT_ERR_BAD_STATE;
        c->last_detail = 0u;
        return WPU_RT_ERR_BAD_STATE;
    }
    if (!c->loaded || c->hdr.module_id != module_id) {
        c->last_err = WPU_RT_ERR_NO_MODULE;
        c->last_detail = 0u;
        return WPU_RT_ERR_NO_MODULE;
    }
    if (max_out_len > WPU_RT_MAX_OUTPUT_BYTES ||
        max_out_len > c->hdr.mem_ceiling) {
        c->last_err = WPU_RT_ERR_BAD_PAYLOAD;
        c->last_detail = 0u;
        return WPU_RT_ERR_BAD_PAYLOAD;
    }
    if (c->hdr.mem_ceiling > c->arena_cap) {
        c->last_err = WPU_RT_ERR_BOUNDS;
        c->last_detail = (uint32_t)WPU_ERR_BOUNDS;
        return WPU_RT_ERR_BOUNDS;
    }
    invalidate_output(c);
    memset(c->arena, 0, c->hdr.mem_ceiling);
    c->session_active = 1;
    c->session_seq++;
    c->session_module_id = module_id;
    c->max_out_len = max_out_len;
    c->fuel_left = c->hdr.fuel_budget;
    c->total_in = 0u;
    c->chunk_count = 0u;
    c->session_steps = 0u;
    c->session_result = 0u;
    c->last_vm_steps = 0u;
    c->result = 0u;
    c->last_err = WPU_S1F_ERR_OK;
    c->last_detail = 0u;
    return WPU_S1F_ERR_OK;
}

int wpu_rt_host_exec_chunk(wpu_rt_host_t *c, const uint8_t *in, size_t len)
{
    wpu_vm_t vm;
    uint32_t res = 0u;
    int rc;

    if (c == NULL || c->arena == NULL)
        return WPU_RT_ERR_BAD_STATE;
    if (!c->session_active) {
        c->last_err = WPU_RT_ERR_BAD_STATE;
        c->last_detail = 0u;
        return WPU_RT_ERR_BAD_STATE;
    }
    if (len == 0u) {
        return abort_session_error(c, WPU_RT_ERR_BAD_PAYLOAD, 0u);
    }
    if (len > WPU_RT_MAX_STREAM_CHUNK_BYTES || len > c->hdr.mem_ceiling) {
        return abort_session_error(c, WPU_S1F_ERR_TOO_BIG, 0u);
    }
    if (in == NULL)
        return abort_session_error(c, WPU_RT_ERR_BAD_PAYLOAD, 0u);

    memcpy(c->arena, in, len);
    {
        uint32_t zero_end = WPU_RT_STREAM_WINDOW_BYTES;
        if (zero_end > c->hdr.mem_ceiling)
            zero_end = c->hdr.mem_ceiling;
        if (zero_end > (uint32_t)len)
            memset(c->arena + len, 0, zero_end - (uint32_t)len);
    }
    rc = wpu_vm_exec_fuel(c->image, c->image_len, c->arena, c->arena_cap,
                          &vm, (uint32_t)len, c->fuel_left, &res);
    c->last_vm_steps = (uint32_t)vm.steps;
    if (rc != WPU_OK) {
        int re = rt_err_from_vm(rc);
        return abort_session_error(c, re, (uint32_t)rc);
    }
    c->fuel_left = vm.fuel_left;
    c->total_in += (uint32_t)len;
    c->chunk_count++;
    c->session_steps += vm.steps;
    c->session_result = res;
    c->result = res;
    invalidate_output(c);
    c->last_err = WPU_S1F_ERR_OK;
    c->last_detail = 0u;
    return WPU_S1F_ERR_OK;
}

int wpu_rt_host_exec_end(wpu_rt_host_t *c)
{
    wpu_vm_t vm;
    uint32_t res = 0u;
    int rc;

    if (c == NULL || c->arena == NULL)
        return WPU_RT_ERR_BAD_STATE;
    if (!c->session_active) {
        c->last_err = WPU_RT_ERR_BAD_STATE;
        c->last_detail = 0u;
        return WPU_RT_ERR_BAD_STATE;
    }
    {
        uint32_t zlen = WPU_RT_STREAM_WINDOW_BYTES;
        if (zlen > c->hdr.mem_ceiling)
            zlen = c->hdr.mem_ceiling;
        memset(c->arena, 0, zlen);
    }
    rc = wpu_vm_exec_fuel(c->image, c->image_len, c->arena, c->arena_cap,
                          &vm, 0u, c->fuel_left, &res);
    c->last_vm_steps = (uint32_t)vm.steps;
    if (rc != WPU_OK) {
        int re = rt_err_from_vm(rc);
        return abort_session_error(c, re, (uint32_t)rc);
    }
    c->fuel_left = vm.fuel_left;
    c->session_steps += vm.steps;
    c->session_result = res;
    c->session_active = 0;
    {
        int prc = publish_output(c, res);
        if (prc != WPU_S1F_ERR_OK)
            return prc;
    }
    return WPU_S1F_ERR_OK;
}
