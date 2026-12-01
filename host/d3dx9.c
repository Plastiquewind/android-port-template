/* D3DX9: the implemented subset shared by the supported renderer imports.
 *
 * HLSL compilation is served from a content-addressed cache. A miss records
 * the complete request (source, macros, entry, profile, flags) so the cache
 * can be filled offline with Microsoft's own compiler on Windows, without
 * running the game there; the request then fails as a compile error would. */
#define _GNU_SOURCE
#include "d3d9_internal.h"
#include "d3d9_thread.inc"
#include <errno.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

#define D3DX "d3dx9_25.dll"
#define D3DXERR_INVALIDDATA 0x88760B59u

/* The native August 2007 DLL masks D3D's debug-runtime bit, but compares the
 * complete D3DX SDK version. D3DXDebugMute returns the previous raw BOOL. */
static uint32_t d3dx_debug_mute;
#define D3DX_LOG(...) do { if (!__atomic_load_n(&d3dx_debug_mute, __ATOMIC_RELAXED)) void_log(__VA_ARGS__); } while (0)
#define D3DX_VLOG(...) do { if (void_verbose) D3DX_LOG(__VA_ARGS__); } while (0)
WINAPI_EXPORT("d3dx9_35.dll", D3DXCheckVersion, 2)
{
    return (ARG(0) & 0x7FFFFFFFu) == 32 && ARG(1) == 35;
}
WINAPI_EXPORT("d3dx9_35.dll", D3DXDebugMute, 1)
{
    return __atomic_exchange_n(&d3dx_debug_mute, ARG(0), __ATOMIC_SEQ_CST);
}

/* ============================================================ ID3DXBuffer */
typedef struct { void_com_object com; uint32_t data, size; } dxbuffer_t;
static void dxbuffer_destroy(void_com_object *o) { dxbuffer_t *b = (dxbuffer_t *)o; void_gfree(b->data); free(b); }
COM_METHOD(dxb, QueryInterface, 3) { MEM32(ARG(2)) = THIS_; void_com_addref((void_com_object *)void_com_host(THIS_)); return 0; }
COM_METHOD(dxb, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(dxb, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(dxb, GetBufferPointer, 1) { return ((dxbuffer_t *)void_com_host(THIS_))->data; }
COM_METHOD(dxb, GetBufferSize, 1) { return ((dxbuffer_t *)void_com_host(THIS_))->size; }
static const void_fn dxbuffer_methods[] = { dxb_QueryInterface, dxb_AddRef, dxb_Release, dxb_GetBufferPointer, dxb_GetBufferSize };
static void_com_class dxbuffer_class = { "ID3DXBuffer", 5, dxbuffer_methods, 0 };

static uint32_t make_buffer(const void *data, uint32_t size)
{
    dxbuffer_t *b = (dxbuffer_t *)calloc(1, sizeof *b);
    b->size = size;
    b->data = void_galloc(size ? size : 1);
    if (data) memcpy(GPTR(b->data), data, size);
    uint32_t guest = void_com_wrap(&b->com, &dxbuffer_class, 0);
    b->com.destroy = dxbuffer_destroy;
    return guest;
}

WINAPI_EXPORT(D3DX, D3DXCreateBuffer, 2)
{
    MEM32(ARG(1)) = make_buffer(NULL, ARG(0));
    return D3D_OK;
}

/* ================================================================ profiles */
static uint32_t vs_profile, ps_profile;
WINAPI_EXPORT(D3DX, D3DXGetVertexShaderProfile, 1) { if (!vs_profile) vs_profile = void_gstrdup("vs_3_0"); return vs_profile; }
WINAPI_EXPORT(D3DX, D3DXGetPixelShaderProfile, 1) { if (!ps_profile) ps_profile = void_gstrdup("ps_3_0"); return ps_profile; }

/* ====================================================== constant tables */
typedef struct {
    void_com_object com;
    uint32_t blob;           /* guest copy of the CTAB contents */
    uint32_t size;
    uint32_t handles;        /* guest block: one 8-byte cookie per constant */
    int count;
    int pixel;
} ctable_t;

static ctable_t *tables[4096];
static int table_count;

static uint32_t ct_info(ctable_t *t, int i) { return t->blob + MEM32(t->blob + 16) + 20u * (uint32_t)i; }
static uint32_t ct_type(ctable_t *t, int i) { return t->blob + MEM32(ct_info(t, i) + 12); }
static const char *ct_name(ctable_t *t, int i) { return (const char *)GPTR(t->blob + MEM32(ct_info(t, i))); }

static int ct_handle_index(ctable_t *t, uint32_t handle)
{
    if (!handle) return -1;
    if (handle >= t->handles && handle < t->handles + 8u * (uint32_t)t->count && !((handle - t->handles) & 7))
        return (int)((handle - t->handles) / 8);
    /* Not one of our handles: D3DX accepts the constant's name instead. */
    if (!void_vm_readable(handle, 1)) return -1;
    const char *name = (const char *)GPTR(handle);
    for (int i = 0; i < t->count; ++i) if (!strcmp(ct_name(t, i), name)) return i;
    return -1;
}

static void ct_destroy(void_com_object *o) { ctable_t *t = (ctable_t *)o; void_gfree(t->blob); void_gfree(t->handles); free(t); }

#define CT ((ctable_t *)void_com_host(THIS_))
static int ct_trace = -1;
#define CT_TRACE(...) do { if (ct_trace < 0) ct_trace = getenv("VOID_TRACE_CTAB") != NULL;     if (ct_trace) D3DX_LOG("[ctab] " __VA_ARGS__); } while (0)

COM_METHOD(ct, QueryInterface, 3) { void_com_addref(&CT->com); MEM32(ARG(2)) = THIS_; return 0; }
COM_METHOD(ct, AddRef, 1) { return void_com_addref(&CT->com); }
COM_METHOD(ct, Release, 1) { return void_com_release(&CT->com); }
COM_METHOD(ct, GetBufferPointer, 1) { return CT->blob; }
COM_METHOD(ct, GetBufferSize, 1) { return CT->size; }
COM_METHOD(ct, GetDesc, 2)
{
    ctable_t *t = CT;
    uint32_t out = ARG(1);
    MEM32(out) = t->blob + MEM32(t->blob + 4);    /* Creator */
    MEM32(out + 4) = MEM32(t->blob + 8);          /* Version */
    MEM32(out + 8) = (uint32_t)t->count;
    return D3D_OK;
}

static void ct_fill_desc(ctable_t *t, int i, uint32_t out)
{
    uint32_t info = ct_info(t, i), type = ct_type(t, i);
    MEM32(out) = t->blob + MEM32(info);           /* Name */
    MEM32(out + 4) = MEM16(info + 4);             /* RegisterSet */
    MEM32(out + 8) = MEM16(info + 6);             /* RegisterIndex */
    MEM32(out + 12) = MEM16(info + 8);            /* RegisterCount */
    MEM32(out + 16) = MEM16(type);                /* Class */
    MEM32(out + 20) = MEM16(type + 2);            /* Type */
    MEM32(out + 24) = MEM16(type + 4);            /* Rows */
    MEM32(out + 28) = MEM16(type + 6);            /* Columns */
    MEM32(out + 32) = MEM16(type + 8) ? MEM16(type + 8) : 1;   /* Elements */
    MEM32(out + 36) = MEM16(type + 10);           /* StructMembers */
    MEM32(out + 40) = 4u * MEM16(type + 4) * MEM16(type + 6) * (MEM16(type + 8) ? MEM16(type + 8) : 1u);  /* Bytes */
    MEM32(out + 44) = MEM32(info + 16) ? t->blob + MEM32(info + 16) : 0;   /* DefaultValue */
}

COM_METHOD(ct, GetConstantDesc, 4)
{
    ctable_t *t = CT;
    int i = ct_handle_index(t, ARG(1));
    if (i < 0) { CT_TRACE("%08X GetConstantDesc(%08X) invalid", THIS_, ARG(1)); if (ARG(3)) MEM32(ARG(3)) = 0; return D3DERR_INVALIDCALL; }
    if (ARG(2)) ct_fill_desc(t, i, ARG(2));
    if (ARG(3)) MEM32(ARG(3)) = 1;
    CT_TRACE("%08X GetConstantDesc(#%d %s) set %u reg %u count %u class %u type %u", THIS_, i, ct_name(t, i),
        MEM16(ct_info(t, i) + 4), MEM16(ct_info(t, i) + 6), MEM16(ct_info(t, i) + 8), MEM16(ct_type(t, i)), MEM16(ct_type(t, i) + 2));
    return D3D_OK;
}

COM_METHOD(ct, GetSamplerIndex, 2)
{
    ctable_t *t = CT;
    int i = ct_handle_index(t, ARG(1));
    uint32_t r = (i < 0 || MEM16(ct_info(t, i) + 4) != 3) ? 0xFFFFFFFFu : MEM16(ct_info(t, i) + 6);
    CT_TRACE("%08X GetSamplerIndex(%08X -> #%d %s) = %d", THIS_, ARG(1), i, i >= 0 ? ct_name(t, i) : "?", (int)r);
    return r;
}

COM_METHOD(ct, GetConstant, 3)
{
    ctable_t *t = CT;
    if (ARG(1)) { D3DX_LOG("[d3dx] GetConstant on a struct member is unsupported"); return 0; }
    CT_TRACE("%08X GetConstant(%u of %d)", THIS_, ARG(2), t->count);
    return ARG(2) < (uint32_t)t->count ? t->handles + 8u * ARG(2) : 0;
}

COM_METHOD(ct, GetConstantByName, 3)
{
    ctable_t *t = CT;
    if (ARG(1)) { D3DX_LOG("[d3dx] GetConstantByName below a parent is unsupported"); return 0; }
    const char *name = (const char *)GPTR(ARG(2));
    for (int i = 0; i < t->count; ++i) if (!strcmp(ct_name(t, i), name)) {
        CT_TRACE("%08X GetConstantByName(%s) = #%d", THIS_, name, i);
        return t->handles + 8u * (uint32_t)i;
    }
    CT_TRACE("%08X GetConstantByName(%s) = not found", THIS_, name);
    return 0;
}

COM_METHOD(ct, GetConstantElement, 3)
{
    ctable_t *t = CT;
    int i = ct_handle_index(t, ARG(1));
    if (i >= 0 && ARG(2) == 0) return t->handles + 8u * (uint32_t)i;
    D3DX_LOG("[d3dx] GetConstantElement(%u) unsupported", ARG(2));
    return 0;
}

/* Constants reach the GL programs through the render thread's copy of the
 * state (d3d9_thread.c), which counts their generation as they arrive. */

/* Write float4 registers of the table's stage. */
static void write_f(ctable_t *t, uint32_t reg, const float *v, uint32_t count)
{
    d3d_device *d = g_d3d_device;
    if (!d) return;
    uint32_t limit = t->pixel ? 224 : 256;
    for (uint32_t i = 0; i < count && reg + i < limit; ++i) {
        float *to = t->pixel ? d->st.ps_f[reg + i] : d->st.vs_f[reg + i];
        memcpy(to, v + 4 * i, 16);
        d3d_rt_dirty(d, to, 16);
    }
}

static void write_i(ctable_t *t, uint32_t reg, const int32_t *v, uint32_t count)
{
    d3d_device *d = g_d3d_device;
    if (!d) return;
    for (uint32_t i = 0; i < count && reg + i < 16; ++i) {
        int32_t *to = t->pixel ? d->st.ps_i[reg + i] : d->st.vs_i[reg + i];
        memcpy(to, v + 4 * i, 16);
        d3d_rt_dirty(d, to, 16);
    }
}

static void write_b(ctable_t *t, uint32_t reg, const int32_t *v, uint32_t count)
{
    d3d_device *d = g_d3d_device;
    if (!d) return;
    for (uint32_t i = 0; i < count && reg + i < 16; ++i) {
        int32_t *to = &(t->pixel ? d->st.ps_b : d->st.vs_b)[reg + i];
        *to = v[i] != 0;
        d3d_rt_dirty(d, to, 4);
    }
}

/* Set a constant from `n` floats laid out as D3DX does (row-major elements). */
static uint32_t set_floats(ctable_t *t, int i, const float *data, uint32_t n, int transpose)
{
    uint32_t info = ct_info(t, i), type = ct_type(t, i);
    uint32_t set = MEM16(info + 4), reg = MEM16(info + 6), regs = MEM16(info + 8);
    uint32_t cls = MEM16(type), rows = MEM16(type + 4), cols = MEM16(type + 6);
    uint32_t elements = MEM16(type + 8) ? MEM16(type + 8) : 1;
    float buf[4 * 256];
    memset(buf, 0, sizeof buf);
    uint32_t per = rows * cols;
    if (regs > 256) regs = 256;
    for (uint32_t e = 0; e < elements; ++e) {
        const float *m = data + e * per;
        if (e * per >= n) break;
        uint32_t regs_per = elements ? regs / elements : regs;
        for (uint32_t r = 0; r < regs_per; ++r) {
            float *out = buf + 4 * (e * regs_per + r);
            for (uint32_t c = 0; c < 4; ++c) {
                float v = 0.0f;
                if (cls == 3) {             /* MATRIX_COLUMNS: register r is column r */
                    if (r < cols && c < rows) v = transpose ? m[r * rows + c] : m[c * cols + r];
                } else if (cls == 2) {      /* MATRIX_ROWS */
                    if (r < rows && c < cols) v = transpose ? m[c * rows + r] : m[r * cols + c];
                } else {                    /* SCALAR / VECTOR */
                    if (r == 0 && c < cols) v = m[c];
                }
                out[c] = v;
            }
        }
    }
    if (set == 2) write_f(t, reg, buf, regs);
    else if (set == 1) { int32_t iv[4 * 16]; for (uint32_t k = 0; k < 4 * regs && k < 64; ++k) iv[k] = (int32_t)buf[k]; write_i(t, reg, iv, regs); }
    else if (set == 0) { int32_t bv[16]; for (uint32_t k = 0; k < regs && k < 16; ++k) bv[k] = buf[4 * k] != 0.0f; write_b(t, reg, bv, regs); }
    return D3D_OK;
}

COM_METHOD(ct, SetDefaults, 2)
{
    ctable_t *t = CT;
    for (int i = 0; i < t->count; ++i) {
        uint32_t info = ct_info(t, i);
        if (!MEM32(info + 16)) continue;
        uint32_t set = MEM16(info + 4), reg = MEM16(info + 6), regs = MEM16(info + 8);
        const float *def = (const float *)GPTR(t->blob + MEM32(info + 16));
        if (set == 2) write_f(t, reg, def, regs);
        else if (set == 1) write_i(t, reg, (const int32_t *)def, regs);
        else if (set == 0) write_b(t, reg, (const int32_t *)def, regs);
    }
    return D3D_OK;
}

COM_METHOD(ct, SetValue, 5)
{
    ctable_t *t = CT;
    int i = ct_handle_index(t, ARG(2));
    if (i < 0) return D3DERR_INVALIDCALL;
    return set_floats(t, i, (const float *)GPTR(ARG(3)), ARG(4) / 4, 0);
}

COM_METHOD(ct, SetBool, 4)
{
    ctable_t *t = CT;
    int i = ct_handle_index(t, ARG(2));
    if (i < 0) return D3DERR_INVALIDCALL;
    float f = ARG(3) ? 1.0f : 0.0f;
    return set_floats(t, i, &f, 1, 0);
}

static uint32_t set_array(ctable_t *t, uint32_t handle, uint32_t data, uint32_t count, int ints)
{
    int i = ct_handle_index(t, handle);
    if (i < 0) return D3DERR_INVALIDCALL;
    float tmp[1024];
    if (count > 1024) count = 1024;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t raw = MEM32(data + 4 * k);
        if (ints) tmp[k] = (float)(int32_t)raw; else memcpy(&tmp[k], &raw, 4);
    }
    return set_floats(t, i, tmp, count, 0);
}

COM_METHOD(ct, SetBoolArray, 5) { return set_array(CT, ARG(2), ARG(3), ARG(4), 1); }
COM_METHOD(ct, SetInt, 4) { ctable_t *t = CT; int i = ct_handle_index(t, ARG(2)); if (i < 0) return D3DERR_INVALIDCALL; float f = (float)(int32_t)ARG(3); return set_floats(t, i, &f, 1, 0); }
COM_METHOD(ct, SetIntArray, 5) { return set_array(CT, ARG(2), ARG(3), ARG(4), 1); }
COM_METHOD(ct, SetFloat, 4) { ctable_t *t = CT; int i = ct_handle_index(t, ARG(2)); if (i < 0) return D3DERR_INVALIDCALL; uint32_t u = ARG(3); float f; memcpy(&f, &u, 4); return set_floats(t, i, &f, 1, 0); }
COM_METHOD(ct, SetFloatArray, 5) { return set_array(CT, ARG(2), ARG(3), ARG(4), 0); }
COM_METHOD(ct, SetVector, 4) { return set_array(CT, ARG(2), ARG(3), 4, 0); }
COM_METHOD(ct, SetVectorArray, 5) { return set_array(CT, ARG(2), ARG(3), 4 * ARG(4), 0); }
COM_METHOD(ct, SetMatrix, 4)
{
    ctable_t *t = CT;
    int i = ct_handle_index(t, ARG(2));
    if (i < 0) return D3DERR_INVALIDCALL;
    uint32_t type = ct_type(t, i), rows = MEM16(type + 4), cols = MEM16(type + 6);
    /* Pick the rows x cols block out of the 4x4 D3DXMATRIX. */
    const float *m = (const float *)GPTR(ARG(3));
    float block[16];
    for (uint32_t r = 0; r < rows && r < 4; ++r) for (uint32_t c = 0; c < cols && c < 4; ++c) block[r * cols + c] = m[r * 4 + c];
    return set_floats(t, i, block, rows * cols, 0);
}
COM_METHOD(ct, SetMatrixArray, 5)
{
    ctable_t *t = CT;
    int i = ct_handle_index(t, ARG(2));
    if (i < 0) return D3DERR_INVALIDCALL;
    uint32_t type = ct_type(t, i), rows = MEM16(type + 4), cols = MEM16(type + 6), count = ARG(4);
    float *block = (float *)calloc((size_t)count * 16 + 16, sizeof(float));
    const float *m = (const float *)GPTR(ARG(3));
    for (uint32_t e = 0; e < count; ++e)
        for (uint32_t r = 0; r < rows && r < 4; ++r) for (uint32_t c = 0; c < cols && c < 4; ++c)
            block[e * rows * cols + r * cols + c] = m[e * 16 + r * 4 + c];
    uint32_t hr = set_floats(t, i, block, count * rows * cols, 0);
    free(block);
    return hr;
}
COM_METHOD(ct, SetMatrixPointerArray, 5) { D3DX_LOG("[d3dx] SetMatrixPointerArray unsupported"); return D3DERR_INVALIDCALL; }
COM_METHOD(ct, SetMatrixTranspose, 4)
{
    ctable_t *t = CT;
    int i = ct_handle_index(t, ARG(2));
    if (i < 0) return D3DERR_INVALIDCALL;
    uint32_t type = ct_type(t, i), rows = MEM16(type + 4), cols = MEM16(type + 6);
    const float *m = (const float *)GPTR(ARG(3));
    float block[16];
    for (uint32_t r = 0; r < rows && r < 4; ++r) for (uint32_t c = 0; c < cols && c < 4; ++c) block[r * cols + c] = m[c * 4 + r];
    return set_floats(t, i, block, rows * cols, 0);
}
COM_METHOD(ct, SetMatrixTransposeArray, 5) { D3DX_LOG("[d3dx] SetMatrixTransposeArray unsupported"); return D3DERR_INVALIDCALL; }
COM_METHOD(ct, SetMatrixTransposePointerArray, 5) { D3DX_LOG("[d3dx] SetMatrixTransposePointerArray unsupported"); return D3DERR_INVALIDCALL; }

static const void_fn ctable_methods[] = {
    ct_QueryInterface, ct_AddRef, ct_Release, ct_GetBufferPointer, ct_GetBufferSize, ct_GetDesc, ct_GetConstantDesc,
    ct_GetSamplerIndex, ct_GetConstant, ct_GetConstantByName, ct_GetConstantElement, ct_SetDefaults, ct_SetValue,
    ct_SetBool, ct_SetBoolArray, ct_SetInt, ct_SetIntArray, ct_SetFloat, ct_SetFloatArray, ct_SetVector,
    ct_SetVectorArray, ct_SetMatrix, ct_SetMatrixArray, ct_SetMatrixPointerArray, ct_SetMatrixTranspose,
    ct_SetMatrixTransposeArray, ct_SetMatrixTransposePointerArray,
};
static void_com_class ctable_class = { "ID3DXConstantTable", 27, ctable_methods, 0 };

/* Find the CTAB comment in shader bytecode; returns the guest VA of its data. */
static uint32_t find_ctab(uint32_t code, uint32_t *size)
{
    uint32_t p = code + 4;
    for (int guard = 0; guard < 100000; ++guard) {
        uint32_t token = MEM32(p);
        if (token == 0x0000FFFFu) break;
        if ((token & 0xFFFF) == 0xFFFE) {
            uint32_t len = (token >> 16) & 0x7FFF;
            if (len >= 1 && MEM32(p + 4) == FOURCC('C','T','A','B')) { *size = 4 * (len - 1); return p + 8; }
            p += 4 + 4 * len;
            continue;
        }
        break;   /* comments precede instructions */
    }
    return 0;
}

static uint32_t make_ctable(uint32_t code)
{
    uint32_t size = 0, ctab = find_ctab(code, &size);
    if (!ctab) return 0;
    ctable_t *t = (ctable_t *)calloc(1, sizeof *t);
    t->size = size;
    t->blob = void_galloc(size);
    memcpy(GPTR(t->blob), GPTR(ctab), size);
    t->count = (int)MEM32(t->blob + 12);
    t->pixel = (MEM32(code) & 0xFFFF0000u) == 0xFFFF0000u;
    t->handles = void_galloc(8u * (uint32_t)(t->count ? t->count : 1));
    for (int i = 0; i < t->count; ++i) { MEM32(t->handles + 8u * (uint32_t)i) = FOURCC('C','T','H','D'); MEM32(t->handles + 8u * (uint32_t)i + 4) = (uint32_t)i; }
    uint32_t guest = void_com_wrap(&t->com, &ctable_class, 0);
    t->com.destroy = ct_destroy;
    if (table_count < 4096) tables[table_count++] = t;
    return guest;
}

WINAPI_EXPORT(D3DX, D3DXGetShaderConstantTable, 2)
{
    uint32_t t = make_ctable(ARG(0));
    MEM32(ARG(1)) = t;
    return t ? D3D_OK : D3DERR_INVALIDCALL;
}

WINAPI_EXPORT(D3DX, D3DXGetShaderConstantTableEx, 3)
{
    uint32_t t = make_ctable(ARG(0));
    MEM32(ARG(2)) = t;
    return t ? D3D_OK : D3DERR_INVALIDCALL;
}

/* Input semantics from dcl instructions on v# registers. */
WINAPI_EXPORT(D3DX, D3DXGetShaderInputSemantics, 3)
{
    uint32_t code = ARG(0), out = ARG(1), count_out = ARG(2);
    uint32_t p = code + 4, n = 0;
    int pixel = (MEM32(code) & 0xFFFF0000u) == 0xFFFF0000u;
    for (int guard = 0; guard < 100000; ++guard) {
        uint32_t token = MEM32(p);
        if (token == 0x0000FFFFu) break;
        if ((token & 0xFFFF) == 0xFFFE) { p += 4 + 4 * ((token >> 16) & 0x7FFF); continue; }
        uint32_t opcode = token & 0xFFFF, len = (token >> 24) & 0x0F;
        if (opcode == 31 && len >= 2) {
            uint32_t usage = MEM32(p + 4), reg = MEM32(p + 8);
            uint32_t type = ((reg >> 28) & 7) | ((reg >> 8) & 0x18);
            if (type == 1 || (pixel && type == 3)) {
                if (out) { MEM32(out + 8 * n) = usage & 0x1F; MEM32(out + 8 * n + 4) = (usage >> 16) & 0xF; }
                ++n;
            }
        }
        p += 4 + 4 * len;
    }
    if (count_out) MEM32(count_out) = n;
    return D3D_OK;
}

WINAPI_EXPORT(D3DX, D3DXGetShaderOutputSemantics, 3) { if (ARG(2)) MEM32(ARG(2)) = 0; return D3D_OK; }

/* ===================================================== shader compilation */
static uint64_t fnv(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}

static char *read_all(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *data = (char *)malloc((size_t)n + 1);
    if (fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); fclose(f); return NULL; }
    data[n] = 0;
    fclose(f);
    *size = (size_t)n;
    return data;
}

/* ======================================================== texture shaders */
/* tx_1_0 texture shaders fill procedural textures on the CPU in D3DX. The
 * game's few sources are recognised by their exact text and evaluated by an
 * equivalent C procedure; the "bytecode" handed back names the procedure. */
enum { TX_NONE, TX_NORMALIZE_CUBE };
typedef struct { const char *source; int proc; } tx_known_t;
static const tx_known_t tx_known[] = {
    {"float3 main(float3 dir: POSITION, float size: PSIZE): COLOR\n{\n\treturn (normalize(dir) + 1) / 2;\n}", TX_NORMALIZE_CUBE},
};

static int tx_match(const char *src, uint32_t len)
{
    for (size_t i = 0; i < sizeof tx_known / sizeof tx_known[0]; ++i) {
        size_t n = strlen(tx_known[i].source);
        /* Line endings may be CRLF in the original text. */
        size_t a = 0, b = 0;
        while (a < len && b < n) {
            if (src[a] == '\r') { ++a; continue; }
            if (src[a] != tx_known[i].source[b]) break;
            ++a; ++b;
        }
        while (a < len && (src[a] == '\r' || src[a] == '\n' || src[a] == 0)) ++a;
        if (a == len && b == n) return tx_known[i].proc;
    }
    return TX_NONE;
}

static uint32_t tx_bytecode(int proc)
{
    /* version 'TX' 1.0, a VTXS comment naming the procedure, end token */
    uint32_t code[5] = { 0x54580100u, 0x0002FFFEu, FOURCC('V','T','X','S'), (uint32_t)proc, 0x0000FFFFu };
    return make_buffer(code, sizeof code);
}

typedef struct { void_com_object com; int proc; } txshader_t;
#define TXS ((txshader_t *)void_com_host(THIS_))
COM_METHOD(txs, QueryInterface, 3) { void_com_addref(&TXS->com); MEM32(ARG(2)) = THIS_; return 0; }
COM_METHOD(txs, AddRef, 1) { return void_com_addref(&TXS->com); }
COM_METHOD(txs, Release, 1) { return void_com_release(&TXS->com); }
COM_METHOD(txs, GetFunction, 2) { MEM32(ARG(1)) = tx_bytecode(TXS->proc); return D3D_OK; }
COM_METHOD(txs, GetConstantBuffer, 2) { MEM32(ARG(1)) = make_buffer(NULL, 0); return D3D_OK; }
COM_METHOD(txs, GetDesc, 2) { MEM32(ARG(1)) = 0; MEM32(ARG(1) + 4) = 0x54580100u; MEM32(ARG(1) + 8) = 0; return D3D_OK; }
COM_TODO(txs, ConstantAccess)
static const void_fn txshader_methods[] = {
    txs_QueryInterface, txs_AddRef, txs_Release, txs_GetFunction, txs_GetConstantBuffer, txs_GetDesc,
    txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess,
    txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess,
    txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess,
    txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess, txs_ConstantAccess,
};
static void_com_class txshader_class = { "ID3DXTextureShader", 26, txshader_methods, 0 };

WINAPI_EXPORT(D3DX, D3DXCreateTextureShader, 2)
{
    uint32_t code = ARG(0);
    if (MEM32(code) != 0x54580100u || MEM32(code + 8) != FOURCC('V','T','X','S')) {
        D3DX_LOG("[d3dx] D3DXCreateTextureShader: unknown texture shader bytecode");
        return D3DERR_INVALIDCALL;
    }
    txshader_t *t = (txshader_t *)calloc(1, sizeof *t);
    t->proc = (int)MEM32(code + 12);
    MEM32(ARG(1)) = void_com_wrap(&t->com, &txshader_class, 0);
    return D3D_OK;
}

static void tx_eval(int proc, const float in[3], float size, float out[4])
{
    (void)size;
    switch (proc) {
    case TX_NORMALIZE_CUBE: {
        float len = sqrtf(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
        for (int k = 0; k < 3; ++k) out[k] = (in[k] / len + 1.0f) / 2.0f;
        out[3] = 1.0f;
        break;
    }
    default:
        out[0] = out[1] = out[2] = 0.0f;
        out[3] = 1.0f;
    }
}

/* Store one texel of a byte format from a float colour (D3DX rounding). */
static void tx_store(uint8_t *p, uint32_t format, const float c[4])
{
    uint32_t q[4];
    for (int k = 0; k < 4; ++k) {
        float v = c[k] < 0.0f ? 0.0f : c[k] > 1.0f ? 1.0f : c[k];
        q[k] = (uint32_t)(v * 255.0f + 0.5f);
    }
    switch (format) {
    case 21: case 22:
        p[0] = (uint8_t)q[2]; p[1] = (uint8_t)q[1]; p[2] = (uint8_t)q[0]; p[3] = format == 22 ? 255 : (uint8_t)q[3];
        break;
    case 50: p[0] = (uint8_t)q[0]; break;
    case 51: p[0] = (uint8_t)q[0]; p[1] = (uint8_t)q[3]; break;
    case 28: p[0] = (uint8_t)q[3]; break;
    default: p[0] = (uint8_t)q[2]; p[1] = (uint8_t)q[1]; p[2] = (uint8_t)q[0]; p[3] = (uint8_t)q[3]; break;
    }
}

static uint32_t tx_fill(d3d_texture *t, int proc)
{
    const d3d_format *f = t->fmt;
    if (f->block_bytes || !(t->format == 21 || t->format == 22 || t->format == 50 || t->format == 51 || t->format == 28)) {
        D3DX_LOG("[d3dx] texture shader fill into format %u unsupported", t->format);
        return D3DERR_INVALIDCALL;
    }
    uint32_t bpp = f->bits / 8;
    for (int face = 0; face < t->faces; ++face) {
        for (uint32_t l = 0; l < t->levels; ++l) {
            uint32_t w, h;
            d3d_texture_level_size(t, l, &w, &h);
            uint32_t pitch = d3d_format_pitch(f, w);
            uint8_t *data = (uint8_t *)calloc((size_t)pitch * h, 1);
            for (uint32_t y = 0; y < h; ++y) {
                for (uint32_t x = 0; x < w; ++x) {
                    float in[3], out[4], size;
                    if (t->rtype == D3DRTYPE_CUBETEXTURE) {
                        /* D3DX cube face directions (texel centres in [-1, 1]). */
                        float u = ((float)x + 0.5f) / (float)w * 2.0f - 1.0f, v = ((float)y + 0.5f) / (float)h * 2.0f - 1.0f;
                        switch (face) {
                        case 0: in[0] = 1.0f; in[1] = -v; in[2] = -u; break;
                        case 1: in[0] = -1.0f; in[1] = -v; in[2] = u; break;
                        case 2: in[0] = u; in[1] = 1.0f; in[2] = v; break;
                        case 3: in[0] = u; in[1] = -1.0f; in[2] = -v; break;
                        case 4: in[0] = u; in[1] = -v; in[2] = 1.0f; break;
                        default: in[0] = -u; in[1] = -v; in[2] = -1.0f; break;
                        }
                        size = 2.0f / (float)w;
                    } else {
                        in[0] = ((float)x + 0.5f) / (float)w;
                        in[1] = ((float)y + 0.5f) / (float)h;
                        in[2] = 0.0f;
                        size = 1.0f / (float)w;
                    }
                    tx_eval(proc, in, size, out);
                    tx_store(data + (size_t)y * pitch + (size_t)x * bpp, t->format, out);
                }
            }
            d3d_texture_upload_level(t, (uint32_t)face, l, data, pitch);
            if (t->sysmem) {
                uint32_t index = (uint32_t)face * t->levels + l;
                if (!t->sysmem[index]) t->sysmem[index] = void_galloc(pitch * h);
                memcpy(GPTR(t->sysmem[index]), data, (size_t)pitch * h);
            }
            free(data);
        }
    }
    return D3D_OK;
}

WINAPI_EXPORT(D3DX, D3DXFillTextureTX, 2)
{
    return tx_fill((d3d_texture *)void_com_host(ARG(0)), ((txshader_t *)void_com_host(ARG(1)))->proc);
}

WINAPI_EXPORT(D3DX, D3DXFillCubeTextureTX, 2)
{
    return tx_fill((d3d_texture *)void_com_host(ARG(0)), ((txshader_t *)void_com_host(ARG(1)))->proc);
}

/* The files the game's ID3DXInclude serves for a source, in the order a depth-first walk of its
 * #include lines meets them. UE3 generates Material.usf and VertexFactory.usf for every material,
 * so they belong to the cache key and to a recorded request: two materials with equal macros
 * differ only there, and the PC compiler must see exactly the game's files. A #include inside an
 * inactive #if is asked for too; the compiler then gets a file it does not open. */
#define SHADER_INCLUDES 128
typedef struct { char name[256]; uint8_t *data; uint32_t size; } shader_include;
typedef struct { shader_include file[SHADER_INCLUDES]; int count, overflow; } shader_includes;

static void collect_includes(shader_includes *set, uint32_t handler, const uint8_t *text, uint32_t size,
    uint32_t parent, int depth);

static void open_include(shader_includes *set, uint32_t handler, uint32_t type, const char *name, uint32_t parent,
    int depth)
{
    size_t length = strlen(name);
    uint32_t scratch = void_galloc((uint32_t)(8 + length + 1));
    if (!scratch) return;
    MEM32(scratch) = 0;
    MEM32(scratch + 4) = 0;
    memcpy(GPTR(scratch + 8), name, length + 1);
    /* ID3DXInclude: Open(this, type, name, parent, &data, &bytes) and Close(this, data), __stdcall. */
    uint32_t table = MEM32(handler);
    uint32_t args[6] = { handler, type, scratch + 8, parent, scratch, scratch + 4 };
    uint32_t hr = void_call_guest(MEM32(table), 6, args, 1);
    uint32_t data = MEM32(scratch), bytes = MEM32(scratch + 4);
    void_gfree(scratch);
    if (hr || !data) return;
    if (bytes <= (16u << 20) && void_vm_readable(data, bytes ? bytes : 1)) {
        shader_include *file = &set->file[set->count++];
        snprintf(file->name, sizeof file->name, "%s", name);
        file->data = (uint8_t *)malloc(bytes ? bytes : 1);
        if (file->data) memcpy(file->data, GPTR(data), bytes);
        file->size = file->data ? bytes : 0;
        collect_includes(set, handler, file->data, file->size, data, depth + 1);
    }
    uint32_t close_args[2] = { handler, data };
    void_call_guest(MEM32(table + 4), 2, close_args, 1);
}

static void collect_includes(shader_includes *set, uint32_t handler, const uint8_t *text, uint32_t size,
    uint32_t parent, int depth)
{
    if (!handler || !text || depth > 32) return;
    for (uint32_t line = 0; line < size;) {
        uint32_t end = line;
        while (end < size && text[end] != '\n') ++end;
        uint32_t p = line;
        while (p < end && (text[p] == ' ' || text[p] == '\t')) ++p;
        if (p < end && text[p] == '#') {
            ++p;
            while (p < end && (text[p] == ' ' || text[p] == '\t')) ++p;
            if (end - p > 7 && !memcmp(text + p, "include", 7)) {
                p += 7;
                while (p < end && (text[p] == ' ' || text[p] == '\t')) ++p;
                if (p < end && (text[p] == '"' || text[p] == '<')) {
                    char close = text[p] == '"' ? '"' : '>';
                    uint32_t type = text[p] == '"' ? 0u : 1u;      /* D3DXINC_LOCAL, D3DXINC_SYSTEM */
                    uint32_t start = ++p;
                    while (p < end && text[p] != close) ++p;
                    if (p < end && p > start && p - start < 256) {
                        char name[256];
                        memcpy(name, text + start, p - start);
                        name[p - start] = 0;
                        int seen = 0;
                        for (int i = 0; i < set->count && !seen; ++i) seen = !strcasecmp(set->file[i].name, name);
                        if (!seen) {
                            if (set->count == SHADER_INCLUDES) set->overflow = 1;
                            else open_include(set, handler, type, name, parent, depth);
                        }
                    }
                }
            }
        }
        line = end + 1;
    }
}

static void free_includes(shader_includes *set)
{
    for (int i = 0; i < set->count; ++i) free(set->file[i].data);
    set->count = 0;
}

/* A cache entry, written whole: <data>/shadercache/<key>.bin or .err. */
static void cache_store(uint64_t key, const char *suffix, const void *head, size_t head_size, const void *data, size_t size)
{
    char dir[1100], path[1200], partial[1210];
    snprintf(dir, sizeof dir, "%s/shadercache", void_data_dir());
    mkdir(dir, 0775);
    snprintf(path, sizeof path, "%s/%016llx.%s", dir, (unsigned long long)key, suffix);
    snprintf(partial, sizeof partial, "%s.part", path);
    FILE *f = fopen(partial, "wb");
    if (!f) return;
    int ok = (!head_size || fwrite(head, 1, head_size, f) == head_size) && fwrite(data, 1, size, f) == size;
    if (fclose(f)) ok = 0;
    if (!ok || rename(partial, path)) unlink(partial);
}

/* HLSL no cache holds is compiled here (hlsl_vkd3d.c, vkd3d-shader) and kept in the cache, so any
 * mod's materials work: the game's thread waits for it as UE3 waits for D3DX on Windows, and the
 * guest machine is released meanwhile (the compile touches no guest memory). Its answers carry
 * DEVICE_COMPILER in their names (<key>.vkd3d-2.1-r1.bin/.err): bytecode or errors of d3dx9_35
 * itself (<key>.bin/.err, from tools/compile_shader_requests.py) win over them, and a port with a
 * changed compiler (a new tag) compiles again instead of trusting the old one's results. */
#define DEVICE_COMPILER "vkd3d-2.1-r1"
extern int void_hlsl_compile(const char *source, size_t size, const char *entry, const char *profile, uint32_t flags,
    const char *const *macro_names, const char *const *macro_values, unsigned macro_count,
    const char *const *include_names, const unsigned char *const *include_data, const uint32_t *include_sizes,
    unsigned include_count, void **code, size_t *code_size, char **messages);

static int compile_on_device(uint64_t key, uint32_t src, uint32_t len, uint32_t defines, const char *function,
    const char *profile, uint32_t flags, const shader_includes *includes, uint32_t *out, uint32_t *hr)
{
    static uint64_t compiles, failures, nanoseconds;
    char *source = (char *)malloc(len ? len : 1), *entry = strdup(function), *target = strdup(profile);
    const char *names[256], *values[256];
    unsigned count = 0;
    for (uint32_t d = defines; d && MEM32(d) && count < 256; d += 8, ++count) {
        names[count] = strdup((const char *)GPTR(MEM32(d)));
        values[count] = strdup(MEM32(d + 4) ? (const char *)GPTR(MEM32(d + 4)) : "");
    }
    const char *include_names[SHADER_INCLUDES];
    const unsigned char *include_data[SHADER_INCLUDES];
    uint32_t include_sizes[SHADER_INCLUDES];
    for (int i = 0; i < includes->count; ++i) {
        include_names[i] = includes->file[i].name;
        include_data[i] = includes->file[i].data;
        include_sizes[i] = includes->file[i].size;
    }
    if (source && len) memcpy(source, GPTR(src), len);
    void *code = NULL;
    size_t code_size = 0;
    char *messages = NULL;
    uint64_t started = void_perf_now_ns();
    int ok = 0;
    if (source && entry && target) {
        void_blocking_begin();
        ok = void_hlsl_compile(source, len, entry, target, flags, names, values, count, include_names, include_data,
            include_sizes, (unsigned)includes->count, &code, &code_size, &messages);
        if (ok) {
            /* The bytecode must suit MojoShader too: the GLES renderer translates it, and UE3 stops
             * with appError when D3DXDisassembleShader (MojoShader's D3D profile here) fails on a
             * shader it compiled. Bytecode MojoShader rejects is a compile error instead: UE3 then
             * draws the material with its default one, as for any shader Windows does not compile. */
            const MOJOSHADER_parseData *pd = MOJOSHADER_parse(MOJOSHADER_PROFILE_GLSL, "main", (const unsigned char *)code,
                (unsigned)code_size, NULL, 0, NULL, 0, NULL, NULL, NULL);
            if (!pd || pd->error_count) {
                char text[600];
                snprintf(text, sizeof text, "error X0000: the device's compiler made bytecode the port cannot translate: %s\n",
                    pd && pd->error_count && pd->errors[0].error ? pd->errors[0].error : "MojoShader parse failed");
                free(messages);
                messages = strdup(text);
                free(code);
                code = NULL;
                ok = 0;
            }
            if (pd) MOJOSHADER_freeParseData(pd);
        }
        void_blocking_end();
    }
    uint64_t took = void_perf_now_ns() - started;
    void_perf_add(VOID_PERF_SHADER_COMPILE, took, len);
    ++compiles;
    nanoseconds += took;
    int answer;
    if (ok) {
        *out = make_buffer(code, (uint32_t)code_size);
        /* The bytecode walker D3DXDisassembleShader and CreateVertex/PixelShader use must see all of it. */
        if (d3d_shader_bytecode_size(((dxbuffer_t *)void_com_host(*out))->data) != (uint32_t)code_size) {
            void_com_release((void_com_object *)void_com_host(*out));
            *out = 0;
            free(messages);
            messages = strdup("error X0000: the device's compiler made bytecode the port's shader reader rejects\n");
            ok = 0;
        }
    }
    if (ok) {
        cache_store(key, DEVICE_COMPILER ".bin", NULL, 0, code, code_size);
        answer = 1;
    } else {
        /* The compiler's messages, as d3dx would return them; the next run reads the same answer. */
        const char *text = messages ? messages : "error X0000: HLSL compilation failed\n";
        char head[32];
        int head_size = snprintf(head, sizeof head, "hr=%08X\n", (unsigned)E_FAIL_);
        cache_store(key, DEVICE_COMPILER ".err", head, (size_t)head_size, text, strlen(text));
        size_t n = strlen(text);
        *out = make_buffer(text, (uint32_t)n + 1);
        *hr = E_FAIL_;
        ++failures;
        answer = -1;
        if (failures <= 16) void_log("[d3dx] %s/%s %016llx did not compile on the device: %.400s", function, profile,
            (unsigned long long)key, text);
    }
    if (compiles <= 4 || compiles % 50 == 0)
        void_log("[d3dx] %llu shaders compiled on the device (%llu failed), %.1f ms average, last %s/%s %.1f ms",
            (unsigned long long)compiles, (unsigned long long)failures, (double)nanoseconds / 1e6 / (double)compiles,
            function, profile, (double)took / 1e6);
    free(code); free(messages); free(source); free(entry); free(target);
    for (unsigned i = 0; i < count; ++i) { free((void *)names[i]); free((void *)values[i]); }
    return answer;
}

/* Shader bytecode from the content-addressed cache <data>/shadercache, keyed by
 * everything the result depends on (source, macros, entry, profile, flags and
 * the files the game's ID3DXInclude served). HLSL it does not hold is compiled
 * on the device (compile_on_device). Bytecode of the game's own d3dx9_35.dll,
 * made on the PC from recorded requests (tools/compile_shader_requests.py),
 * wins over the device's: <hash>.bin/.err before <hash>.<DEVICE_COMPILER>.*.
 * A miss the device cannot answer is recorded as such a request and, with
 * VOID_SHADER_WAIT=<seconds>, waited for. `function` "@asm" with profile "asm"
 * stands for D3DXAssembleShader. Failures are cached as well (.err,
 * "hr=XXXXXXXX" then the messages), so the game sees the error Windows gives.
 * Returns 1 with *out an ID3DXBuffer of bytecode, -1 with *out an ID3DXBuffer
 * of messages and *hr the HRESULT, or 0 when the cache cannot answer. */
static int cache_file(uint64_t h, const char *tag, uint32_t *out, uint32_t *hr)
{
    char path[1200];
    size_t size = 0;
    snprintf(path, sizeof path, "%s/shadercache/%016llx%s.bin", void_data_dir(), (unsigned long long)h, tag);
    char *blob = read_all(path, &size);
    if (blob) {
        *out = make_buffer(blob, (uint32_t)size);
        free(blob);
        return 1;
    }
    snprintf(path, sizeof path, "%s/shadercache/%016llx%s.err", void_data_dir(), (unsigned long long)h, tag);
    blob = read_all(path, &size);
    if (!blob) return 0;
    unsigned long code = 0;
    char *messages = blob;
    if (sscanf(blob, "hr=%lx", &code) == 1) {
        char *nl = memchr(blob, '\n', size);
        messages = nl ? nl + 1 : blob + size;
    }
    *hr = code ? (uint32_t)code : E_FAIL_;
    size_t n = size - (size_t)(messages - blob);
    *out = make_buffer(messages, (uint32_t)n + 1);
    ((char *)GPTR(((dxbuffer_t *)void_com_host(*out))->data))[n] = 0;
    free(blob);
    return -1;
}

static int cache_answer(uint64_t h, uint32_t *out, uint32_t *hr)
{
    int answer = cache_file(h, "", out, hr);
    return answer ? answer : cache_file(h, "." DEVICE_COMPILER, out, hr);
}

static int shader_service(uint32_t src, uint32_t len, uint32_t defines, uint32_t include, const char *function,
    const char *profile, uint32_t flags, uint32_t *out, uint32_t *hr)
{
    uint64_t h = 0xCBF29CE484222325ull;
    h = fnv(h, GPTR(src), len);
    h = fnv(h, "\0", 1);
    char macros[16384];
    size_t mlen = 0;
    macros[0] = 0;
    for (uint32_t d = defines; d && MEM32(d); d += 8) {
        const char *name = (const char *)GPTR(MEM32(d));
        const char *value = MEM32(d + 4) ? (const char *)GPTR(MEM32(d + 4)) : "";
        mlen += (size_t)snprintf(macros + mlen, sizeof macros - mlen, "%s=%s\n", name, value);
        if (mlen >= sizeof macros) mlen = sizeof macros - 1;
    }
    h = fnv(h, macros, mlen);
    h = fnv(h, function, strlen(function) + 1);
    h = fnv(h, profile, strlen(profile) + 1);
    h = fnv(h, &flags, 4);
    static shader_includes includes;                  /* the game's thread compiles one shader at a time */
    includes.overflow = 0;
    collect_includes(&includes, include, (const uint8_t *)GPTR(src), len, 0, 0);
    for (int i = 0; i < includes.count; ++i) {
        uint32_t size = includes.file[i].size;
        h = fnv(h, includes.file[i].name, strlen(includes.file[i].name) + 1);
        h = fnv(h, &size, 4);
        h = fnv(h, includes.file[i].data, size);
    }
    char dir[1100], path[1200];
    int answer = cache_answer(h, out, hr);
    if (answer) {
        D3DX_VLOG("[d3dx] %s/%s from cache %016llx (%s)", function, profile, (unsigned long long)h, answer > 0 ? "bytecode" : "error");
        free_includes(&includes);
        return answer;
    }
    static int wait_seconds = -1;          /* VOID_SHADER_WAIT: the PC-side service of development */
    if (wait_seconds < 0) {
        const char *wait = getenv("VOID_SHADER_WAIT");
        wait_seconds = wait && atoi(wait) > 0 ? atoi(wait) : 0;
    }
    int device = 0;
    if (function[0] != '@') {
        device = compile_on_device(h, src, len, defines, function, profile, flags, &includes, out, hr);
        if (device > 0) { free_includes(&includes); return 1; }
    } else if (!wait_seconds) {
        /* D3DXDisassembleShader/D3DXAssembleShader answer from MojoShader; UE3 disassembles every
         * shader it compiles (for its instruction count), so these misses are not recorded. */
        free_includes(&includes);
        return 0;
    }
    /* A miss repeats while the game retries a material: record it once a process. */
    static uint64_t recorded[256];
    static unsigned recorded_count;
    int known = 0;
    for (unsigned i = 0; i < recorded_count && i < 256 && !known; ++i) known = recorded[i] == h;
    if (!known) {
        recorded[recorded_count++ % 256] = h;
        snprintf(dir, sizeof dir, "%s/shadercache", void_data_dir());
        mkdir(dir, 0775);
        snprintf(dir, sizeof dir, "%s/shadercache/requests", void_data_dir());
        mkdir(dir, 0775);
        snprintf(path, sizeof path, "%s/%016llx.req", dir, (unsigned long long)h);
        FILE *f = fopen(path, "wb");
        if (f) {
            /* tools/compile_shader_requests.py reads this layout. */
            fprintf(f, "ARKSHADERREQ 2\nkey=%016llx\nfunction=%s\nprofile=%s\nflags=%u\nmacros=%zu\n",
                (unsigned long long)h, function, profile, flags, mlen);
            fwrite(macros, 1, mlen, f);
            for (int i = 0; i < includes.count; ++i) {
                fprintf(f, "include %u %s\n", includes.file[i].size, includes.file[i].name);
                fwrite(includes.file[i].data, 1, includes.file[i].size, f);
            }
            fprintf(f, "source=%u\n", len);
            fwrite(GPTR(src), 1, len, f);
            fclose(f);
        }
        D3DX_LOG("[d3dx] %s/%s flags %X: cache miss %016llx recorded (%u bytes, %d included files%s)", function,
            profile, flags, (unsigned long long)h, len, includes.count, includes.overflow ? ", list truncated" : "");
    }
    free_includes(&includes);
    if (device < 0) return -1;              /* the device compiler's error, as Windows reports one */
    /* Development: wait for the PC-side service (tools/shader_service.py --watch). */
    int wait_ms = wait_seconds * 1000;
    if (wait_ms <= 0) return 0;
    char bin[1200], err[1200];
    snprintf(bin, sizeof bin, "%s/shadercache/%016llx.bin", void_data_dir(), (unsigned long long)h);
    snprintf(err, sizeof err, "%s/shadercache/%016llx.err", void_data_dir(), (unsigned long long)h);
    void_blocking_begin();
    for (int waited = 0; waited < wait_ms && access(bin, F_OK) && access(err, F_OK); waited += 100) usleep(100000);
    void_blocking_end();
    usleep(200000);   /* let the push finish writing */
    answer = cache_answer(h, out, hr);
    if (answer) D3DX_LOG("[d3dx] %016llx served by the live compile service (%s)", (unsigned long long)h,
        answer > 0 ? "bytecode" : "error");
    return answer;
}

/* D3DXCompileShader(src, len, defines, include, function, profile, flags,
 *                   ppShader, ppErrors, ppConstantTable) */
WINAPI_EXPORT(D3DX, D3DXCompileShader, 10)
{
    uint32_t src = ARG(0), len = ARG(1), defines = ARG(2), include = ARG(3);
    const char *function = ARG(4) ? (const char *)GPTR(ARG(4)) : "";
    const char *profile = ARG(5) ? (const char *)GPTR(ARG(5)) : "";
    uint32_t flags = ARG(6);
    if (!strcmp(profile, "tx_1_0")) {
        int proc = tx_match((const char *)GPTR(src), len);
        if (proc != TX_NONE) {
            if (ARG(7)) MEM32(ARG(7)) = tx_bytecode(proc);
            if (ARG(8)) MEM32(ARG(8)) = 0;
            if (ARG(9)) MEM32(ARG(9)) = 0;
            D3DX_VLOG("[d3dx] texture shader recognised as procedure %d", proc);
            return D3D_OK;
        }
    }
    uint32_t buffer = 0, hr = 0;
    int answer = shader_service(src, len, defines, include, function, profile, flags, &buffer, &hr);
    if (answer > 0) {
        if (ARG(7)) MEM32(ARG(7)) = buffer;
        if (ARG(8)) MEM32(ARG(8)) = 0;
        if (ARG(9)) MEM32(ARG(9)) = make_ctable(((dxbuffer_t *)void_com_host(buffer))->data);
        return D3D_OK;
    }
    if (answer < 0) {
        D3DX_LOG("[d3dx] D3DXCompileShader %s/%s fails as on Windows: %s", function, profile,
            (const char *)GPTR(((dxbuffer_t *)void_com_host(buffer))->data));
        if (ARG(8)) MEM32(ARG(8)) = buffer; else void_com_release((void_com_object *)void_com_host(buffer));
        if (ARG(7)) MEM32(ARG(7)) = 0;
        if (ARG(9)) MEM32(ARG(9)) = 0;
        return hr;
    }
    const char *message = "error X0000: HLSL compilation is served from the offline cache only\n";
    if (ARG(8)) MEM32(ARG(8)) = make_buffer(message, (uint32_t)strlen(message) + 1);
    if (ARG(7)) MEM32(ARG(7)) = 0;
    if (ARG(9)) MEM32(ARG(9)) = 0;
    return E_FAIL_;
}

WINAPI_EXPORT(D3DX, D3DXCompileShaderFromFileA, 9)
{
    char *file = void_astr_utf8(ARG(0));
    D3DX_LOG("[d3dx] D3DXCompileShaderFromFileA(%s) unsupported", file ? file : "");
    free(file);
    if (ARG(6)) MEM32(ARG(6)) = 0;
    if (ARG(7)) MEM32(ARG(7)) = 0;
    if (ARG(8)) MEM32(ARG(8)) = 0;
    return E_FAIL_;
}

/* D3DXAssembleShader(src, len, defines, include, flags, ppShader, ppErrors):
 * Microsoft's assembler through the shader cache; MojoShader's assembler only
 * when the cache cannot answer (it drops ps_3_0 input semantics). */
WINAPI_EXPORT(D3DX, D3DXAssembleShader, 7)
{
    uint32_t src = ARG(0), len = ARG(1), defines = ARG(2);
    uint32_t buffer = 0, hr = 0;
    int answer = shader_service(src, len, defines, ARG(3), "@asm", "asm", ARG(4), &buffer, &hr);
    if (answer > 0) {
        if (ARG(5)) MEM32(ARG(5)) = buffer;
        if (ARG(6)) MEM32(ARG(6)) = 0;
        return D3D_OK;
    }
    if (answer < 0) {
        D3DX_LOG("[d3dx] D3DXAssembleShader fails as on Windows: %s", (const char *)GPTR(((dxbuffer_t *)void_com_host(buffer))->data));
        if (ARG(6)) MEM32(ARG(6)) = buffer; else void_com_release((void_com_object *)void_com_host(buffer));
        if (ARG(5)) MEM32(ARG(5)) = 0;
        return hr;
    }
    MOJOSHADER_preprocessorDefine defs[64];
    unsigned ndefs = 0;
    for (uint32_t d = defines; d && MEM32(d) && ndefs < 64; d += 8, ++ndefs) {
        defs[ndefs].identifier = (const char *)GPTR(MEM32(d));
        defs[ndefs].definition = MEM32(d + 4) ? (const char *)GPTR(MEM32(d + 4)) : "";
    }
    const MOJOSHADER_parseData *pd = MOJOSHADER_assemble(NULL, (const char *)GPTR(src), len, NULL, 0, NULL, 0,
        defs, ndefs, NULL, NULL, NULL, NULL, NULL);
    if (!pd || pd->error_count) {
        const char *err = pd && pd->error_count ? pd->errors[0].error : "assembler failure";
        D3DX_LOG("[d3dx] D3DXAssembleShader failed: %s", err);
        if (ARG(6)) MEM32(ARG(6)) = make_buffer(err, (uint32_t)strlen(err) + 1);
        if (ARG(5)) MEM32(ARG(5)) = 0;
        if (pd) MOJOSHADER_freeParseData(pd);
        return D3DXERR_INVALIDDATA;
    }
    if (ARG(5)) MEM32(ARG(5)) = make_buffer(pd->output, (uint32_t)pd->output_len);
    if (ARG(6)) MEM32(ARG(6)) = 0;
    MOJOSHADER_freeParseData(pd);
    return D3D_OK;
}

/* The instructions of Shader Model 2/3 bytecode of `words` tokens that execute: all but comments,
 * declarations, definitions and nops (d3dx9's count also weighs macros such as m4x4 as several
 * slots; UE3 only shows it). 0 for Shader Model 1, whose tokens carry no instruction length. */
static unsigned shader_instruction_slots(const uint32_t *t, uint32_t words)
{
    if (words < 2 || ((t[0] >> 8) & 255) < 2) return 0;
    unsigned slots = 0;
    for (uint32_t i = 1; i < words;) {
        uint32_t token = t[i], opcode = token & 0xFFFF;
        if (token == 0x0000FFFFu) break;
        uint32_t length = opcode == 0xFFFE ? (token >> 16) & 0x7FFF : (token >> 24) & 15;
        if (opcode != 0xFFFE && opcode != 0 && opcode != 0x1F && opcode != 0x51 && opcode != 0x30 && opcode != 0x2F)
            ++slots;                       /* not NOP, DCL, DEF, DEFI or DEFB */
        i += 1 + length;
    }
    return slots;
}

/* D3DXDisassembleShader(code, colorcode, comments, ppDisassembly): Microsoft's
 * text through the shader cache, since games edit and reassemble it (request
 * "@disasm": the bytecode as source, the colour flag as flags, the comment
 * string as the one macro). MojoShader's disassembler only as a fallback. */
WINAPI_EXPORT(D3DX, D3DXDisassembleShader, 4)
{
    uint32_t code = ARG(0), out = ARG(3);
    if (!out || !void_vm_writable(out, 4)) return D3DERR_INVALIDCALL;
    MEM32(out) = 0;
    uint32_t size = d3d_shader_bytecode_size(code);
    if (!size) return D3DXERR_INVALIDDATA;
    if (size) {
        /* The comment travels as a one-entry D3DXMACRO list. */
        uint32_t macro = 0;
        if (ARG(2)) {
            macro = void_galloc(16);
            MEM32(macro) = void_gstrdup("comments");
            MEM32(macro + 4) = ARG(2);
            MEM32(macro + 8) = 0;
            MEM32(macro + 12) = 0;
        }
        uint32_t buffer = 0, hr = 0;
        int answer = shader_service(code, size, macro, 0, "@disasm", "disasm", ARG(1), &buffer, &hr);
        if (macro) { void_gfree(MEM32(macro)); void_gfree(macro); }
        if (answer > 0) { MEM32(out) = buffer; return D3D_OK; }
        if (answer < 0) { void_com_release((void_com_object *)void_com_host(buffer)); MEM32(out) = 0; return hr; }
    }
    /* UE3 disassembles every shader it compiles, reads the instruction count from the last line
     * ("// approximately N instruction slots used", as d3dx9 writes it) and stops with appError
     * when this fails (D3D9ShaderCompiler.cpp), so an answer is always given: MojoShader's text,
     * or only the count when MojoShader cannot read the bytecode. */
    const MOJOSHADER_parseData *pd = MOJOSHADER_parse(MOJOSHADER_PROFILE_D3D, "main", (const unsigned char *)GPTR(code),
        size, NULL, 0, NULL, 0, NULL, NULL, NULL);
    const int readable = pd && !pd->error_count && pd->output;
    const char *body = readable ? pd->output : "";
    char note[256] = "";
    if (!readable)
        snprintf(note, sizeof note, "// (no disassembly: %s)\n",
            pd && pd->error_count && pd->errors[0].error ? pd->errors[0].error : "MojoShader cannot read the bytecode");
    char tail[96] = "";
    unsigned slots = shader_instruction_slots((const uint32_t *)GPTR(code), size / 4);
    if (slots) snprintf(tail, sizeof tail, "\n// approximately %u instruction slots used\n", slots);
    size_t body_size = strlen(body), note_size = strlen(note), tail_size = strlen(tail);
    char *text = (char *)malloc(note_size + body_size + tail_size + 1);
    if (!text) { if (pd) MOJOSHADER_freeParseData(pd); return E_OUTOFMEMORY_; }
    memcpy(text, note, note_size);
    memcpy(text + note_size, body, body_size);
    memcpy(text + note_size + body_size, tail, tail_size + 1);
    if (!readable) D3DX_LOG("[d3dx] D3DXDisassembleShader: %s", note);
    MEM32(out) = make_buffer(text, (uint32_t)(note_size + body_size + tail_size + 1));
    free(text);
    if (pd) MOJOSHADER_freeParseData(pd);
    return D3D_OK;
}

/* ================================================================ textures */
typedef struct {
    uint32_t width, height, depth, mips, format, rtype;   /* rtype: 3 texture, 5 cube, 4 volume */
    uint32_t data_offset;
    const d3d_native_format *native;   /* a texture the launcher converted */
} dds_info;

static uint32_t dds_format(const uint8_t *pf)
{
    uint32_t flags = *(const uint32_t *)(pf + 4), fourcc = *(const uint32_t *)(pf + 8);
    uint32_t bits = *(const uint32_t *)(pf + 12), r = *(const uint32_t *)(pf + 16), g = *(const uint32_t *)(pf + 20);
    uint32_t b = *(const uint32_t *)(pf + 24), a = *(const uint32_t *)(pf + 28);
    if (flags & 0x4) return fourcc;                              /* DDPF_FOURCC (also numeric D3DFMTs) */
    if (flags & 0x40) {                                          /* DDPF_RGB */
        if (bits == 32) {
            if (r == 0xFF0000 && g == 0xFF00 && b == 0xFF) return (flags & 1) && a ? 21 : 22;
            if (r == 0xFF && g == 0xFF00 && b == 0xFF0000) return (flags & 1) && a ? 32 : 33;
            if (r == 0x3FF00000 && g == 0xFFC00 && b == 0x3FF) return 35;
            if (r == 0x3FF && g == 0xFFC00 && b == 0x3FF00000) return 31;
            if (r == 0xFFFF && g == 0xFFFF0000) return 34;
        }
        if (bits == 24) return 20;
        if (bits == 16) {
            if (r == 0xF800 && g == 0x7E0 && b == 0x1F) return 23;
            if (r == 0x7C00 && g == 0x3E0 && b == 0x1F) return (flags & 1) && a ? 25 : 24;
            if (r == 0xF00 && g == 0xF0 && b == 0xF) return 26;
        }
    }
    if (flags & 0x20000) {                                       /* DDPF_LUMINANCE */
        if (bits == 8) return 50;
        if (bits == 16) return (flags & 1) ? 51 : 81;
    }
    if ((flags & 0x2) && bits == 8) return 28;                   /* DDPF_ALPHA */
    if ((flags & 0x80000) && bits == 16) return 60;              /* DDPF_BUMPDUDV */
    return 0;
}

static int parse_dds(const uint8_t *data, uint32_t size, dds_info *info)
{
    if (size < 128 || memcmp(data, "DDS ", 4)) return 0;
    const uint8_t *h = data + 4;
    info->height = *(const uint32_t *)(h + 8);
    info->width = *(const uint32_t *)(h + 12);
    info->depth = *(const uint32_t *)(h + 20);
    info->mips = *(const uint32_t *)(h + 24);
    if (!info->mips) info->mips = 1;
    info->format = dds_format(h + 72);
    info->native = NULL;
    /* Converted: GPU blocks in the original DXT's level slots, the format the
     * game sees (marker at 36, original FourCC at 44). */
    const d3d_native_format *native = d3d_native_find(info->format);
    if (native && *(const uint32_t *)(data + 36) == FOURCC('H', '5', 'T', 'C')) {
        uint32_t original = *(const uint32_t *)(data + 44);
        const d3d_format *of = d3d_format_find(original);
        if (!of || !of->block_bytes) return 0;
        info->native = native;
        info->format = original;
    }
    uint32_t caps2 = *(const uint32_t *)(h + 108);
    info->rtype = (caps2 & 0x200) ? 5 : (caps2 & 0x200000) ? 4 : 3;
    if (info->rtype != 4) info->depth = 1;
    info->data_offset = 128;
    return info->format != 0 && d3d_format_find(info->format) != NULL;
}

static uint32_t level_bytes(const d3d_format *f, uint32_t w, uint32_t h)
{
    return d3d_format_pitch(f, w) * d3d_format_rows(f, h);
}

#define D3DX_DEFAULT_ 0xFFFFFFFFu
#define D3DX_DEFAULT_NONPOW2_ 0xFFFFFFFEu
#define D3DX_FROM_FILE_ 0xFFFFFFFDu

static void fill_image_info(uint32_t out, const dds_info *info)
{
    if (!out) return;
    MEM32(out) = info->width; MEM32(out + 4) = info->height; MEM32(out + 8) = info->depth;
    MEM32(out + 12) = info->mips; MEM32(out + 16) = info->format;
    MEM32(out + 20) = info->rtype; MEM32(out + 24) = 4;           /* D3DXIFF_DDS */
}

/* The file level a power-of-two smaller request starts from (TextureQuality
 * below full), as a box-filtered resize would; 0 keeps the file's size. */
static uint32_t resize_skip(uint32_t *w, uint32_t *h, uint32_t file_levels, uint32_t want_w, uint32_t want_h)
{
    if (want_w == *w && want_h == *h) return 0;
    uint32_t k = 1;
    while (k < file_levels && ((*w >> k) > want_w || (*h >> k) > want_h)) ++k;
    uint32_t kw = *w >> k ? *w >> k : 1, kh = *h >> k ? *h >> k : 1;
    if (k < file_levels && kw == want_w && kh == want_h) {
        *w = kw;
        *h = kh;
        return k;
    }
    D3DX_LOG("[d3dx] resize %ux%u -> %ux%u not supported: using file size", *w, *h, want_w, want_h);
    return 0;
}

/* A converted texture: its stored levels go to the GPU as they are. */
static uint32_t load_native(const uint8_t *data, uint32_t size, const dds_info *info, uint32_t width, uint32_t height,
    uint32_t mips, uint32_t usage, uint32_t pool, uint32_t filter, uint32_t out, int cube)
{
    if (!d3d_native_supported(info->native) || pool == D3DPOOL_SYSTEMMEM || pool == D3DPOOL_SCRATCH) {
        D3DX_LOG("[d3dx] converted texture %.4s cannot load (GPU support %d, pool %u)", (const char *)&info->native->fourcc,
                 d3d_native_supported(info->native), pool);
        return D3DXERR_INVALIDDATA;
    }
    uint32_t skip = (filter != D3DX_DEFAULT_ && (filter >> 26) & 0x1F) ? (filter >> 26) & 0x1F : 0;
    if (skip >= info->mips) skip = info->mips - 1;
    uint32_t w = info->width >> skip ? info->width >> skip : 1, h = info->height >> skip ? info->height >> skip : 1;
    uint32_t file_levels = info->mips - skip;
    uint32_t want_w = (width == D3DX_DEFAULT_ || width == D3DX_DEFAULT_NONPOW2_ || width == D3DX_FROM_FILE_ || !width) ? w : width;
    uint32_t want_h = (height == D3DX_DEFAULT_ || height == D3DX_DEFAULT_NONPOW2_ || height == D3DX_FROM_FILE_ || !height) ? h : height;
    if (cube) want_h = want_w;
    uint32_t k = resize_skip(&w, &h, file_levels, want_w, want_h);
    skip += k;
    file_levels -= k;
    uint32_t levels = (mips == D3DX_FROM_FILE_) ? file_levels : (mips == D3DX_DEFAULT_ || mips == 0) ? 0 : mips;
    d3d_texture *t = d3d_texture_new_native(g_d3d_device, cube ? D3DRTYPE_CUBETEXTURE : D3DRTYPE_TEXTURE, w, h, levels,
                                            usage, info->format, pool, info->native);
    if (!t) return D3DERR_INVALIDCALL;
    const d3d_format *ff = d3d_format_find(info->format);
    uint32_t offset = info->data_offset;
    for (int face = 0; face < (cube ? 6 : 1); ++face)
        for (uint32_t l = 0; l < info->mips; ++l) {
            uint32_t lw = info->width >> l ? info->width >> l : 1, lh = info->height >> l ? info->height >> l : 1;
            uint32_t slot = level_bytes(ff, lw, lh), bytes = d3d_native_size(info->native, lw, lh);
            if (offset + slot > size) { D3DX_LOG("[d3dx] truncated converted DDS"); goto done; }
            if (l >= skip && l - skip < t->levels && bytes <= slot)
                d3d_texture_upload_native(t, (uint32_t)face, l - skip, data + offset, bytes);
            offset += slot;
        }
done:
    MEM32(out) = d3d_wrap_texture(t);
    VLOG("[d3dx] converted texture %ux%u levels %u/%u %.4s as %.4s pool %u = %08X", w, h, t->levels, file_levels,
         (const char *)&info->native->fourcc, (const char *)&info->format, pool, MEM32(out));
    return D3D_OK;
}

/* Shared body of the texture loaders. `cube` selects cube textures. */
static uint32_t load_texture(uint32_t device, const uint8_t *data, uint32_t size, uint32_t width, uint32_t height,
    uint32_t mips, uint32_t usage, uint32_t format, uint32_t pool, uint32_t filter, uint32_t mipfilter,
    uint32_t srcinfo, uint32_t out, int cube)
{
    (void)device; (void)mipfilter;
    dds_info info;
    if (!parse_dds(data, size, &info)) {
        D3DX_LOG("[d3dx] texture data is not a supported DDS (%u bytes, magic %.4s)", size, (const char *)data);
        return D3DXERR_INVALIDDATA;
    }
    fill_image_info(srcinfo, &info);
    if ((info.rtype == 5) != (cube != 0)) {
        D3DX_LOG("[d3dx] DDS resource type %u does not match the %s loader", info.rtype, cube ? "cube" : "2D");
        return D3DXERR_INVALIDDATA;
    }
    if (info.native) return load_native(data, size, &info, width, height, mips, usage, pool, filter, out, cube);
    const d3d_format *ff = d3d_format_find(info.format);
    /* D3DX_SKIP_DDS_MIP_LEVELS(n, filter): drop the n largest file levels. */
    uint32_t skip = (filter != D3DX_DEFAULT_ && (filter >> 26) & 0x1F) ? (filter >> 26) & 0x1F : 0;
    if (skip >= info.mips) skip = info.mips - 1;
    uint32_t w = info.width >> skip, h = info.height >> skip;
    if (!w) w = 1;
    if (!h) h = 1;
    uint32_t file_levels = info.mips - skip;
    uint32_t want_w = (width == D3DX_DEFAULT_ || width == D3DX_DEFAULT_NONPOW2_ || width == D3DX_FROM_FILE_ || !width) ? w : width;
    uint32_t want_h = (height == D3DX_DEFAULT_ || height == D3DX_DEFAULT_NONPOW2_ || height == D3DX_FROM_FILE_ || !height) ? h : height;
    if (cube) want_h = want_w;
    uint32_t k = resize_skip(&w, &h, file_levels, want_w, want_h);
    skip += k;
    file_levels -= k;
    uint32_t levels = (mips == D3DX_FROM_FILE_) ? file_levels : (mips == D3DX_DEFAULT_ || mips == 0) ? 0 : mips;
    uint32_t fmt = (format == 0 || format == D3DX_DEFAULT_ || format == D3DX_FROM_FILE_) ? info.format : format;
    if (fmt != info.format) {
        VLOG("[d3dx] texture format %u requested for a %u file: kept file format", fmt, info.format);
        fmt = info.format;
    }
    d3d_texture *t = d3d_texture_new(g_d3d_device, cube ? D3DRTYPE_CUBETEXTURE : D3DRTYPE_TEXTURE, w, h, 1, levels, usage, fmt, pool);
    if (!t) return D3DERR_INVALIDCALL;
    uint32_t offset = info.data_offset;
    int faces = cube ? 6 : 1;
    for (int face = 0; face < faces; ++face) {
        for (uint32_t l = 0; l < info.mips; ++l) {
            uint32_t lw = info.width >> l, lh = info.height >> l;
            if (!lw) lw = 1;
            if (!lh) lh = 1;
            uint32_t bytes = level_bytes(ff, lw, lh);
            if (offset + bytes > size) { D3DX_LOG("[d3dx] truncated DDS"); goto done; }
            if (l >= skip && l - skip < t->levels) {
                uint32_t tl = l - skip;
                d3d_texture_upload_level(t, (uint32_t)face, tl, data + offset, d3d_format_pitch(ff, lw));
                if (t->sysmem) {
                    uint32_t index = (uint32_t)face * t->levels + tl;
                    t->sysmem[index] = void_galloc(bytes);
                    memcpy(GPTR(t->sysmem[index]), data + offset, bytes);
                }
            }
            offset += bytes;
        }
    }
done:
    if (t->levels > file_levels) d3d_generate_mips(t);
    MEM32(out) = d3d_wrap_texture(t);
    VLOG("[d3dx] texture %ux%u levels %u/%u format %.4s pool %u = %08X", w, h, t->levels, file_levels,
        info.format > 0xFFFF ? (const char *)&info.format : "num", pool, MEM32(out));
    return D3D_OK;
}

/* D3DXCreateTextureFromFileInMemoryEx(device, data, size, w, h, mips, usage,
 *   format, pool, filter, mipfilter, colorkey, srcinfo, palette, texture) */
WINAPI_EXPORT(D3DX, D3DXCreateTextureFromFileInMemoryEx, 15)
{
    return load_texture(ARG(0), (const uint8_t *)GPTR(ARG(1)), ARG(2), ARG(3), ARG(4), ARG(5), ARG(6), ARG(7), ARG(8),
        ARG(9), ARG(10), ARG(12), ARG(14), 0);
}

/* D3DXCreateCubeTextureFromFileInMemoryEx(device, data, size, edge, mips,
 *   usage, format, pool, filter, mipfilter, colorkey, srcinfo, palette, cube) */
WINAPI_EXPORT(D3DX, D3DXCreateCubeTextureFromFileInMemoryEx, 14)
{
    return load_texture(ARG(0), (const uint8_t *)GPTR(ARG(1)), ARG(2), ARG(3), ARG(3), ARG(4), ARG(5), ARG(6), ARG(7),
        ARG(8), ARG(9), ARG(11), ARG(13), 1);
}

WINAPI_EXPORT(D3DX, D3DXGetImageInfoFromFileInMemory, 3)
{
    dds_info info;
    if (!parse_dds((const uint8_t *)GPTR(ARG(0)), ARG(1), &info)) {
        D3DX_LOG("[d3dx] D3DXGetImageInfoFromFileInMemory: unsupported image (%u bytes)", ARG(1));
        return D3DXERR_INVALIDDATA;
    }
    fill_image_info(ARG(2), &info);
    return D3D_OK;
}

static uint8_t *read_guest_path(uint32_t name_va, int wide, uint32_t *size)
{
    char *name = wide ? void_wstr_utf8(name_va) : void_astr_utf8(name_va);
    char *host = name ? void_path_to_host(name) : NULL;
    size_t n = 0;
    uint8_t *data = host ? (uint8_t *)read_all(host, &n) : NULL;
    if (!data) D3DX_LOG("[d3dx] cannot read %s", name ? name : "(null)");
    free(name);
    free(host);
    *size = (uint32_t)n;
    return data;
}

WINAPI_EXPORT(D3DX, D3DXGetImageInfoFromFileW, 2)
{
    uint32_t size;
    uint8_t *data = read_guest_path(ARG(0), 1, &size);
    if (!data) return D3DERR_NOTFOUND;
    dds_info info;
    int ok = parse_dds(data, size, &info);
    free(data);
    if (!ok) return D3DXERR_INVALIDDATA;
    fill_image_info(ARG(1), &info);
    return D3D_OK;
}

/* D3DXCreateTextureFromFileExW(device, file, w, h, mips, usage, format, pool,
 *   filter, mipfilter, colorkey, srcinfo, palette, texture) */
WINAPI_EXPORT(D3DX, D3DXCreateTextureFromFileExW, 14)
{
    uint32_t size;
    uint8_t *data = read_guest_path(ARG(1), 1, &size);
    if (!data) return D3DERR_NOTFOUND;
    uint32_t hr = load_texture(ARG(0), data, size, ARG(2), ARG(3), ARG(4), ARG(5), ARG(6), ARG(7), ARG(8), ARG(9), ARG(11), ARG(13), 0);
    free(data);
    return hr;
}

/* D3DXCreateCubeTextureFromFileExW(device, file, edge, mips, usage, format,
 *   pool, filter, mipfilter, colorkey, srcinfo, palette, cube) */
WINAPI_EXPORT(D3DX, D3DXCreateCubeTextureFromFileExW, 13)
{
    uint32_t size;
    uint8_t *data = read_guest_path(ARG(1), 1, &size);
    if (!data) return D3DERR_NOTFOUND;
    uint32_t hr = load_texture(ARG(0), data, size, ARG(2), ARG(2), ARG(3), ARG(4), ARG(5), ARG(6), ARG(7), ARG(8), ARG(10), ARG(12), 1);
    free(data);
    return hr;
}

WINAPI_EXPORT(D3DX, D3DXFilterTexture, 4)
{
    d3d_texture *t = (d3d_texture *)void_com_host(ARG(0));
    d3d_generate_mips(t);
    return D3D_OK;
}

static uint32_t check_requirements(uint32_t w, uint32_t h, uint32_t levels, uint32_t format, int cube)
{
    if (w && MEM32(w) == 0) MEM32(w) = 256;
    if (h && !cube && MEM32(h) == 0) MEM32(h) = 256;
    if (levels && (MEM32(levels) == 0 || MEM32(levels) == D3DX_DEFAULT_)) {
        uint32_t m = w ? MEM32(w) : 1, n = 1;
        if (h && !cube && MEM32(h) > m) m = MEM32(h);
        while (m > 1) { m >>= 1; ++n; }
        MEM32(levels) = n;
    }
    if (format && !d3d_format_find(MEM32(format))) MEM32(format) = 21;
    return D3D_OK;
}

/* D3DXCheckTextureRequirements(device, w*, h*, levels*, usage, format*, pool) */
WINAPI_EXPORT(D3DX, D3DXCheckTextureRequirements, 7) { return check_requirements(ARG(1), ARG(2), ARG(3), ARG(5), 0); }
/* D3DXCheckCubeTextureRequirements(device, size*, levels*, usage, format*, pool) */
WINAPI_EXPORT(D3DX, D3DXCheckCubeTextureRequirements, 6) { return check_requirements(ARG(1), 0, ARG(2), ARG(4), 1); }

/* Heroes calls this with A8R8G8B8, width*4 pitch, no palettes/key and FILTER_NONE. */
WINAPI_EXPORT(D3DX, D3DXLoadSurfaceFromMemory, 10)
{
    if (!ARG(0) || !ARG(3) || !ARG(7) || !void_vm_readable(ARG(0), 8) ||
        !void_vm_readable(ARG(7), 16) || (ARG(2) && !void_vm_readable(ARG(2), 16)))
        return D3DERR_INVALIDCALL;
    d3d_surface *dst = (d3d_surface *)void_com_host(ARG(0));
    if (strcmp(dst->com.cls->name, "IDirect3DSurface9")) return D3DERR_INVALIDCALL;
    if (ARG(4) == 40 || ARG(4) == 41 || dst->format == 40 || dst->format == 41)
        return E_NOTIMPL_;
    const d3d_format *src = d3d_format_find(ARG(4));
    if (!src || !src->bits || src->depth || !dst->fmt || !dst->fmt->bits || dst->fmt->depth)
        return D3DERR_INVALIDCALL;
    if (dst->fmt->block_bytes) return E_NOTIMPL_;
    uint32_t sr[4], dr[4] = {0, 0, dst->width, dst->height};
    for (uint32_t i = 0; i < 4; ++i) {
        sr[i] = MEM32(ARG(7) + 4 * i);
        if (ARG(2)) dr[i] = MEM32(ARG(2) + 4 * i);
        if (sr[i] > INT32_MAX || dr[i] > INT32_MAX) return D3DERR_INVALIDCALL;
    }
    if (sr[2] <= sr[0] || sr[3] <= sr[1] || dr[2] <= dr[0] || dr[3] <= dr[1] ||
        dr[2] > dst->width || dr[3] > dst->height) return D3DERR_INVALIDCALL;
    uint32_t sw = sr[2] - sr[0], sh = sr[3] - sr[1], dw = dr[2] - dr[0], dh = dr[3] - dr[1];
    uint32_t filter = ARG(8);
    // shortcut: only NONE, POINT and 2x BOX are used here; add other filters when a real caller needs them.
    if (filter != 1 && filter != 2 && filter != 5) return E_NOTIMPL_;
    if (filter == 5 && (sw != 2ull * dw || sh != 2ull * dh)) return E_NOTIMPL_;
    uint32_t bx = src->block_bytes ? sr[0] & ~3u : sr[0], by = src->block_bytes ? sr[1] & ~3u : sr[1];
    uint32_t bw = src->block_bytes ? ((sr[2] + 3) & ~3u) - bx : sw;
    uint32_t bh = src->block_bytes ? ((sr[3] + 3) & ~3u) - by : sh;
    uint64_t row_bytes = src->block_bytes ? ((uint64_t)sr[2] + 3) / 4 * src->block_bytes : (uint64_t)sr[2] * (src->bits / 8);
    uint64_t rows = src->block_bytes ? ((uint64_t)sr[3] + 3) / 4 : sr[3];
    uint64_t span = (rows - 1) * ARG(5) + row_bytes;
    if (ARG(5) < row_bytes || span > UINT32_MAX || !void_vm_readable(ARG(3), (uint32_t)span))
        return D3DERR_INVALIDCALL;
    if ((uint64_t)bw * bh > SIZE_MAX / 16 || (uint64_t)bw * bh > UINT32_MAX ||
        (uint64_t)dw * dh > SIZE_MAX / 16 || (uint64_t)dw * dh > UINT32_MAX)
        return E_OUTOFMEMORY_;
    uint64_t offset = src->block_bytes ? (uint64_t)(by / 4) * ARG(5) + (bx / 4) * src->block_bytes
                                      : (uint64_t)by * ARG(5) + bx * (src->bits / 8);
    float *pixels = (float *)malloc((size_t)bw * bh * 16);
    if (!pixels) return E_OUTOFMEMORY_;
    d3d_format_decode(src, (const uint8_t *)GPTR(ARG(3)) + offset, bw, bh, ARG(5), pixels);
    if (bw != sw || bh != sh) {
        for (uint32_t y = 0; y < sh; ++y)
            memmove(pixels + (size_t)y * sw * 4, pixels + ((size_t)(sr[1] - by + y) * bw + sr[0] - bx) * 4, (size_t)sw * 16);
    }
    if (ARG(9)) {
        for (uint64_t i = 0; i < (uint64_t)sw * sh; ++i) {
            uint32_t color;
            d3d_format_encode(21, pixels + i * 4, 1, (uint8_t *)&color);
            if (color == ARG(9)) memset(pixels + i * 4, 0, 16);
        }
    }
    if (sw != dw || sh != dh) {
        float *scaled = (float *)calloc((size_t)dw * dh, 16);
        if (!scaled) { free(pixels); return E_OUTOFMEMORY_; }
        if (filter == 1) {
            uint32_t w = sw < dw ? sw : dw, h = sh < dh ? sh : dh;
            for (uint32_t y = 0; y < h; ++y) memcpy(scaled + (size_t)y * dw * 4, pixels + (size_t)y * sw * 4, (size_t)w * 16);
        } else if (filter == 2) {
            for (uint32_t y = 0; y < dh; ++y) {
                uint32_t sy = (uint32_t)(((2ull * y + 1) * sh) / (2ull * dh));
                for (uint32_t x = 0; x < dw; ++x) {
                    uint32_t sx = (uint32_t)(((2ull * x + 1) * sw) / (2ull * dw));
                    memcpy(scaled + ((size_t)y * dw + x) * 4, pixels + ((size_t)sy * sw + sx) * 4, 16);
                }
            }
        } else d3d_rgba_resample(pixels, sw, sh, scaled, dw, dh);
        free(pixels);
        pixels = scaled;
    }
    int ok = d3d_surface_write_rgba(dst, dr, pixels);
    free(pixels);
    return ok ? D3D_OK : D3DERR_INVALIDCALL;
}

/* D3DXLoadSurfaceFromSurface(dst, dstpal, dstrect, src, srcpal, srcrect, filter, colorkey) */
WINAPI_EXPORT(D3DX, D3DXLoadSurfaceFromSurface, 8)
{
    d3d_surface *dst = (d3d_surface *)void_com_host(ARG(0)), *src = (d3d_surface *)void_com_host(ARG(3));
    uint32_t dr[4] = {0, 0, dst->width, dst->height}, sr[4] = {0, 0, src->width, src->height};
    if (ARG(2)) for (int i = 0; i < 4; ++i) dr[i] = MEM32(ARG(2) + 4u * (uint32_t)i);
    if (ARG(5)) for (int i = 0; i < 4; ++i) sr[i] = MEM32(ARG(5) + 4u * (uint32_t)i);
    if (!src->fmt || !dst->fmt || sr[2] <= sr[0] || sr[3] <= sr[1] || dr[2] <= dr[0] || dr[3] <= dr[1] ||
        sr[2] > src->width || sr[3] > src->height || dr[2] > dst->width || dr[3] > dst->height)
        return D3DERR_INVALIDCALL;
    /* GPU to GPU between render-target formats: a framebuffer blit. */
    if (!src->sysmem && !dst->sysmem && !(src->container && src->container->sysmem) && !(dst->container && dst->container->sysmem) &&
        src->fmt->render_target && dst->fmt->render_target && src->format == dst->format) {
        d3d_gl_blit(src, sr, dst, dr, (ARG(6) & 0xFF) >= 3 ? 2 : 1);
        return D3D_OK;
    }
    /* Otherwise through logical RGBA: decode or read back, resample, encode. */
    uint32_t sw = sr[2] - sr[0], sh = sr[3] - sr[1], dw = dr[2] - dr[0], dh = dr[3] - dr[1];
    float *px = (float *)malloc((size_t)sw * sh * 16);
    if (!d3d_surface_read_rgba(src, sr, px)) {
        D3DX_LOG("[d3dx] D3DXLoadSurfaceFromSurface: format %u source cannot be read", src->format);
        free(px);
        return D3DERR_INVALIDCALL;
    }
    if (sw != dw || sh != dh) {
        float *scaled = (float *)malloc((size_t)dw * dh * 16);
        d3d_rgba_resample(px, sw, sh, scaled, dw, dh);
        free(px);
        px = scaled;
    }
    int ok = d3d_surface_write_rgba(dst, dr, px);
    free(px);
    if (!ok) {
        D3DX_LOG("[d3dx] D3DXLoadSurfaceFromSurface: format %u destination unsupported", dst->format);
        return D3DERR_INVALIDCALL;
    }
    return D3D_OK;
}

/* ================================================================== fonts */
typedef struct { void_com_object com; uint32_t height; } font_t;
#define FONT ((font_t *)void_com_host(THIS_))
COM_METHOD(font, QueryInterface, 3) { void_com_addref(&FONT->com); MEM32(ARG(2)) = THIS_; return 0; }
COM_METHOD(font, AddRef, 1) { return void_com_addref(&FONT->com); }
COM_METHOD(font, Release, 1) { return void_com_release(&FONT->com); }
COM_METHOD(font, GetDevice, 2) { void_com_addref(&g_d3d_device->com); MEM32(ARG(1)) = g_d3d_device->com.guest; return D3D_OK; }
COM_METHOD(font, GetDescA, 2) { memset(GPTR(ARG(1)), 0, 56); MEM32(ARG(1)) = FONT->height; return D3D_OK; }
COM_METHOD(font, GetDescW, 2) { memset(GPTR(ARG(1)), 0, 92); MEM32(ARG(1)) = FONT->height; return D3D_OK; }
COM_METHOD(font, GetTextMetricsA, 2) { memset(GPTR(ARG(1)), 0, 53); MEM32(ARG(1)) = FONT->height; return 1; }
COM_METHOD(font, GetTextMetricsW, 2) { memset(GPTR(ARG(1)), 0, 57); MEM32(ARG(1)) = FONT->height; return 1; }
COM_METHOD(font, GetDC, 1) { return 0x00040002u; }
COM_METHOD(font, GetGlyphData, 5) { return D3DERR_INVALIDCALL; }
COM_METHOD(font, PreloadCharacters, 3) { return D3D_OK; }
COM_METHOD(font, PreloadGlyphs, 3) { return D3D_OK; }
COM_METHOD(font, PreloadTextA, 3) { return D3D_OK; }
COM_METHOD(font, PreloadTextW, 3) { return D3D_OK; }
/* DrawText(sprite, text, count, rect, format, color): debug overlays only. */
COM_METHOD(font, DrawTextA, 7) { return FONT->height; }
COM_METHOD(font, DrawTextW, 7) { return FONT->height; }
COM_METHOD(font, OnLostDevice, 1) { return D3D_OK; }
COM_METHOD(font, OnResetDevice, 1) { return D3D_OK; }
static const void_fn font_methods[] = {
    font_QueryInterface, font_AddRef, font_Release, font_GetDevice, font_GetDescA, font_GetDescW, font_GetTextMetricsA,
    font_GetTextMetricsW, font_GetDC, font_GetGlyphData, font_PreloadCharacters, font_PreloadGlyphs, font_PreloadTextA,
    font_PreloadTextW, font_DrawTextA, font_DrawTextW, font_OnLostDevice, font_OnResetDevice,
};
static void_com_class font_class = { "ID3DXFont", 18, font_methods, 0 };

WINAPI_EXPORT(D3DX, D3DXCreateFontA, 12)
{
    font_t *f = (font_t *)calloc(1, sizeof *f);
    f->height = ARG(1) ? ARG(1) : 16;
    char *face = void_astr_utf8(ARG(10));
    D3DX_LOG("[d3dx] D3DXCreateFontA(%u, %s): text drawing is not rendered", ARG(1), face ? face : "");
    free(face);
    MEM32(ARG(11)) = void_com_wrap(&f->com, &font_class, 0);
    return D3D_OK;
}

/* ================================================================== lines */
typedef struct { void_com_object com; float width; } line_t;
#define LINE ((line_t *)void_com_host(THIS_))
COM_METHOD(line, QueryInterface, 3) { void_com_addref(&LINE->com); MEM32(ARG(2)) = THIS_; return 0; }
COM_METHOD(line, AddRef, 1) { return void_com_addref(&LINE->com); }
COM_METHOD(line, Release, 1) { return void_com_release(&LINE->com); }
COM_METHOD(line, GetDevice, 2) { void_com_addref(&g_d3d_device->com); MEM32(ARG(1)) = g_d3d_device->com.guest; return D3D_OK; }
COM_METHOD(line, Begin, 1) { return D3D_OK; }
COM_METHOD(line, Draw, 4) { return D3D_OK; }
COM_METHOD(line, DrawTransform, 5) { return D3D_OK; }
COM_METHOD(line, SetPattern, 2) { return D3D_OK; }
COM_METHOD(line, GetPattern, 1) { return 0xFFFFFFFFu; }
COM_METHOD(line, SetPatternScale, 2) { return D3D_OK; }
static void line_GetPatternScale(void) { fp_push_impl(g_st, &g_fp_top, 1.0); g_esp += 8; }
COM_METHOD(line, SetWidth, 2) { uint32_t u = ARG(1); memcpy(&LINE->width, &u, 4); return D3D_OK; }
static void line_GetWidth(void) { line_t *l = (line_t *)void_com_host(ARG(0)); fp_push_impl(g_st, &g_fp_top, l->width); g_esp += 8; }
COM_METHOD(line, SetAntialias, 2) { return D3D_OK; }
COM_METHOD(line, GetAntialias, 1) { return 0; }
COM_METHOD(line, SetGLLines, 2) { return D3D_OK; }
COM_METHOD(line, GetGLLines, 1) { return 0; }
COM_METHOD(line, End, 1) { return D3D_OK; }
COM_METHOD(line, OnLostDevice, 1) { return D3D_OK; }
COM_METHOD(line, OnResetDevice, 1) { return D3D_OK; }
static const void_fn line_methods[] = {
    line_QueryInterface, line_AddRef, line_Release, line_GetDevice, line_Begin, line_Draw, line_DrawTransform,
    line_SetPattern, line_GetPattern, line_SetPatternScale, line_GetPatternScale, line_SetWidth, line_GetWidth,
    line_SetAntialias, line_GetAntialias, line_SetGLLines, line_GetGLLines, line_End, line_OnLostDevice, line_OnResetDevice,
};
static void_com_class line_class = { "ID3DXLine", 20, line_methods, 0 };

WINAPI_EXPORT(D3DX, D3DXCreateLine, 2)
{
    line_t *l = (line_t *)calloc(1, sizeof *l);
    l->width = 1.0f;
    MEM32(ARG(1)) = void_com_wrap(&l->com, &line_class, 0);
    return D3D_OK;
}

/* ============================================================ math helpers */
WINAPI_EXPORT(D3DX, D3DXMatrixTranslation, 4)
{
    float *m = (float *)GPTR(ARG(0));
    memset(m, 0, 64);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
    memcpy(&m[12], &g_esp, 0);
    uint32_t x = ARG(1), y = ARG(2), z = ARG(3);
    memcpy(&m[12], &x, 4); memcpy(&m[13], &y, 4); memcpy(&m[14], &z, 4);
    return ARG(0);
}

/* ======================================================= unsupported tools */
#define D3DX_UNSUPPORTED(name, nargs) \
    WINAPI_EXPORT(D3DX, name, nargs) { D3DX_LOG("[d3dx] " #name " is not available (caller %08X)", g_cur_func); return E_NOTIMPL_; }

D3DX_UNSUPPORTED(D3DXSaveTextureToFileA, 4)
D3DX_UNSUPPORTED(D3DXSaveTextureToFileW, 4)
D3DX_UNSUPPORTED(D3DXSaveSurfaceToFileW, 5)
D3DX_UNSUPPORTED(D3DXSaveTextureToFileInMemory, 4)
D3DX_UNSUPPORTED(D3DXComputeNormalMap, 6)
D3DX_UNSUPPORTED(D3DXCreateBox, 6)
D3DX_UNSUPPORTED(D3DXCreateCylinder, 8)
D3DX_UNSUPPORTED(D3DXCreateSphere, 6)
D3DX_UNSUPPORTED(D3DXCreateMeshFVF, 6)
D3DX_UNSUPPORTED(D3DXConcatenateMeshes, 8)
D3DX_UNSUPPORTED(D3DXIntersect, 11)
D3DX_UNSUPPORTED(D3DXOptimizeFaces, 5)
D3DX_UNSUPPORTED(D3DXOptimizeVertices, 5)
D3DX_UNSUPPORTED(D3DXUVAtlasPartition, 18)
D3DX_UNSUPPORTED(D3DXComputeIMTFromPerTexelSignal, 12)
D3DX_UNSUPPORTED(D3DXValidMesh, 3)
