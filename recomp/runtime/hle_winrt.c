/* WinRT / COM base services: HSTRING, activation, error reporting, and
 * miscellaneous small imports (ETW, sockets helpers, OLE automation). */
#include "winrt.h"

/* ------------------------------------------------------------------ HSTRING
 * Our HSTRING is a pointer to HStr.  String references (fast-pass) use the
 * caller-supplied 24-byte HSTRING_HEADER with the same leading layout. */
typedef struct HStr {
    uint32_t flags;      /* 1 = reference (not owned) */
    uint32_t len;
    uint64_t buf;        /* wchar16* */
    int32_t refs;
    uint32_t pad;
    wchar16 data[];
} HStr;

static uint64_t hstr_make(const wchar16 *s, uint32_t n)
{
    if (!n) return 0;
    HStr *h = malloc(sizeof(HStr) + (n + 1) * 2);
    h->flags = 0;
    h->len = n;
    h->refs = 1;
    memcpy(h->data, s, n * 2);
    h->data[n] = 0;
    h->buf = (uint64_t)h->data;
    return (uint64_t)h;
}
HLE(WindowsCreateString) { uint64_t out = A3; S64(out, hstr_make(PTR(A1), (uint32_t)A2)); RET(S_OK_); }
HLE(WindowsCreateStringReference)
{
    uint64_t s = A1, hdr = A3, out = A4;
    uint32_t n = (uint32_t)A2;
    if (!n) { S64(out, 0); RET(S_OK_); }
    S32(hdr, 1); S32(hdr + 4, n); S64(hdr + 8, s);
    S64(out, hdr);
    RET(S_OK_);
}
HLE(WindowsDeleteString)
{
    HStr *h = PTR(A1);
    if (h && !(h->flags & 1) && __atomic_sub_fetch(&h->refs, 1, __ATOMIC_SEQ_CST) == 0) free(h);
    RET(S_OK_);
}
HLE(WindowsDuplicateString)
{
    HStr *h = PTR(A1);
    if (!h) { S64(A2, 0); RET(S_OK_); }
    if (h->flags & 1) { S64(A2, hstr_make(PTR(h->buf), h->len)); RET(S_OK_); }
    __atomic_add_fetch(&h->refs, 1, __ATOMIC_SEQ_CST);
    S64(A2, A1);
    RET(S_OK_);
}
static const wchar16 empty_w[1];
HLE(WindowsGetStringRawBuffer)
{
    HStr *h = PTR(A1);
    if (A2) S32(A2, h ? h->len : 0);
    RET(h ? h->buf : (uint64_t)empty_w);
}
HLE(WindowsGetStringLen) { HStr *h = PTR(A1); RET(h ? h->len : 0); }
HLE(WindowsIsStringEmpty) { HStr *h = PTR(A1); RET(!h || !h->len); }
HLE(WindowsStringHasEmbeddedNull)
{
    HStr *h = PTR(A1);
    int r = 0;
    if (h) for (uint32_t i = 0; i < h->len; i++) if (!L16(h->buf + 2 * i)) r = 1;
    S32(A2, r);
    RET(S_OK_);
}
HLE(WindowsCompareStringOrdinal)
{
    HStr *a = PTR(A1), *b = PTR(A2);
    uint32_t la = a ? a->len : 0, lb = b ? b->len : 0;
    int r = 0;
    for (uint32_t i = 0; i < la && i < lb && !r; i++) {
        uint16_t x = L16(a->buf + 2 * i), y = L16(b->buf + 2 * i);
        r = x < y ? -1 : x > y;
    }
    if (!r) r = la < lb ? -1 : la > lb;
    S32(A3, (uint32_t)r);
    RET(S_OK_);
}
HLE(WindowsConcatString)
{
    HStr *a = PTR(A1), *b = PTR(A2);
    uint32_t la = a ? a->len : 0, lb = b ? b->len : 0;
    wchar16 *t = malloc((la + lb + 1) * 2);
    if (la) memcpy(t, PTR(a->buf), la * 2);
    if (lb) memcpy(t + la, PTR(b->buf), lb * 2);
    S64(A3, hstr_make(t, la + lb));
    free(t);
    RET(S_OK_);
}

/* ------------------------------------------------------------------ errors */
HLE(RoOriginateError) { RET(1); }
HLE(RoOriginateErrorW) { RET(1); }
HLE(RoTransformError) { RET(1); }
HLE(SetRestrictedErrorInfo) { RET(S_OK_); }
HLE(GetRestrictedErrorInfo) { S64(A1, 0); RET(S_FALSE_); }
HLE(RoReportUnhandledError) { RET(S_OK_); }
HLE(RoFailFastWithErrorContext) { xr_fatal(c, "RoFailFastWithErrorContext(0x%08x)", (uint32_t)A1); }

/* ------------------------------------------------------------------ COM / activation */
HLE(CoTaskMemAlloc) { RET(malloc(A1 ? A1 : 1)); }
HLE(CoTaskMemFree) { free(PTR(A1)); RET(0); }
HLE(CoCreateGuid)
{
    for (int i = 0; i < 16; i++) S8(A1 + i, (uint8_t)(os_ticks_ns() >> (i % 8) * 3) ^ (uint8_t)(i * 37));
    RET(S_OK_);
}
HLE(CoGetContextToken) { S64(A1, 0x1); RET(S_OK_); }
HLE(CoGetApartmentType) { S32(A1, 1); S32(A2, 0); RET(S_OK_); } /* MTA */
HLE(CoGetObjectContext) { S64(A2, 0); RET(E_NOINTERFACE_); }
HLE(CoCreateFreeThreadedMarshaler) { S64(A2, 0); RET(E_NOTIMPL_); }
HLE(CoIncrementMTAUsage) { S64(A1, 1); RET(S_OK_); }
HLE(CoInitializeEx) { RET(S_OK_); }
HLE(CoUninitialize) { RET(0); }
HLE(RoInitialize) { RET(S_OK_); }
HLE(RoUninitialize) { RET(0); }
HLE(RoGetApartmentIdentifier) { S64(A1, 1); RET(S_OK_); }
HLE(RoRegisterForApartmentShutdown) { if (A2) S64(A2, 1); if (A3) S64(A3, 1); RET(S_OK_); }
HLE(RoUnregisterForApartmentShutdown) { RET(S_OK_); }
HLE(RoRegisterActivationFactories) { RET(S_OK_); }
HLE(RoRevokeActivationFactories) { RET(0); }

uint64_t winrt_activation_factory(Ctx *c, const char *name, const uint8_t *iid, uint64_t out);
uint64_t hstring_from_utf8(const char *s)
{
    wchar16 *w = utf8_to_w16(s);
    uint64_t h = hstr_make(w, (uint32_t)w16len(w));
    free(w);
    return h;
}
void hstring_release(uint64_t hs)
{
    HStr *h = PTR(hs);
    if (h && !(h->flags & 1) && __atomic_sub_fetch(&h->refs, 1, __ATOMIC_SEQ_CST) == 0) free(h);
}
char *hstring_to_utf8(uint64_t h)
{
    HStr *s = PTR(h);
    return s ? w16_to_utf8(PTR(s->buf), s->len) : strdup("");
}
HLE(RoGetActivationFactory)
{
    char *name = hstring_to_utf8(A1);
    uint64_t iid = A2, out = A3;
    uint64_t r = winrt_activation_factory(c, name, PTR(iid), out);
    if (xr_trace || r) { char g[48]; winrt_iid_str(PTR(iid), g); xr_log("[winrt] RoGetActivationFactory %s {%s} -> %08x\n", name, g, (uint32_t)r); }
    free(name);
    RET(r);
}
HLE(RoActivateInstance)
{
    HStr *h = PTR(A1);
    char *name = h ? w16_to_utf8(PTR(h->buf), h->len) : strdup("");
    xr_log("[winrt] RoActivateInstance %s not implemented\n", name);
    free(name);
    S64(A2, 0);
    RET(REGDB_E_CLASSNOTREG_);
}
HLE(CoCreateInstance)
{
    char g[64];
    winrt_iid_str(PTR(A1), g);
    xr_log("[com] CoCreateInstance {%s} not implemented\n", g);
    S64(ARG(5), 0);
    RET(REGDB_E_CLASSNOTREG_);
}
HLE(CoMarshalInterThreadInterfaceInStream) { RET(E_NOTIMPL_); }
HLE(CoGetInterfaceAndReleaseStream) { RET(E_NOTIMPL_); }
HLE(CoAddRefServerProcess) { RET(1); }
HLE(CoReleaseServerProcess) { RET(0); }

/* ------------------------------------------------------------------ OLE automation (BSTR) */
HLE(SysAllocString)
{
    if (!A1) RET(0);
    uint32_t n = (uint32_t)w16len(PTR(A1));
    uint8_t *p = malloc(4 + (n + 1) * 2);
    S32((uint64_t)p, n * 2);
    memcpy(p + 4, PTR(A1), (n + 1) * 2);
    RET(p + 4);
}
HLE(SysAllocStringLen)
{
    uint32_t n = (uint32_t)A2;
    uint8_t *p = calloc(1, 4 + (n + 1) * 2);
    S32((uint64_t)p, n * 2);
    if (A1) memcpy(p + 4, PTR(A1), n * 2);
    RET(p + 4);
}
HLE(SysFreeString) { if (A1) free(PTR(A1 - 4)); RET(0); }

/* ------------------------------------------------------------------ ETW (no-op) */
HLE(EtxRegister) { if (A2) S64(A2, 1); RET(0); }
HLE(EtxUnregister) { RET(0); }
HLE(EtxEventWrite) { RET(0); }
HLE(EtxFillCommonFields_v7) { RET(0); }
HLE(EventRegister) { if (A4) S64(A4, 1); RET(0); }
HLE(EventUnregister) { RET(0); }
HLE(EventWrite) { RET(0); }

/* ------------------------------------------------------------------ sockets helpers */
HLE(htons) { uint16_t v = (uint16_t)A1; RET((uint16_t)((v >> 8) | (v << 8))); }

const HleEntry hle_winrt_table[] = {
    REG(WindowsCreateString), REG(WindowsCreateStringReference), REG(WindowsDeleteString), REG(WindowsDuplicateString),
    REG(WindowsGetStringRawBuffer), REG(WindowsGetStringLen), REG(WindowsIsStringEmpty), REG(WindowsStringHasEmbeddedNull),
    REG(WindowsCompareStringOrdinal), REG(WindowsConcatString),
    REG(RoOriginateError), REG(RoOriginateErrorW), REG(RoTransformError), REG(SetRestrictedErrorInfo), REG(GetRestrictedErrorInfo),
    REG(RoReportUnhandledError), REG(RoFailFastWithErrorContext),
    REG(CoTaskMemAlloc), REG(CoTaskMemFree), REG(CoCreateGuid), REG(CoGetContextToken), REG(CoGetApartmentType), REG(CoGetObjectContext),
    REG(CoCreateFreeThreadedMarshaler), REG(CoIncrementMTAUsage), REG(CoInitializeEx), REG(CoUninitialize), REG(RoInitialize), REG(RoUninitialize),
    REG(RoGetApartmentIdentifier), REG(RoRegisterForApartmentShutdown), REG(RoUnregisterForApartmentShutdown), REG(RoRegisterActivationFactories),
    REG(RoRevokeActivationFactories), REG(RoGetActivationFactory), REG(RoActivateInstance), REG(CoCreateInstance),
    REG(CoMarshalInterThreadInterfaceInStream), REG(CoGetInterfaceAndReleaseStream), REG(CoAddRefServerProcess), REG(CoReleaseServerProcess),
    REGAS("oleaut32.dll!#2", SysAllocString), REGAS("oleaut32.dll!#4", SysAllocStringLen), REGAS("oleaut32.dll!#6", SysFreeString),
    REG(SysAllocString), REG(SysAllocStringLen), REG(SysFreeString),
    REG(EtxRegister), REG(EtxUnregister), REG(EtxEventWrite), REG(EtxFillCommonFields_v7), REG(EventRegister), REG(EventUnregister), REG(EventWrite),
    REGAS("ws2_32.dll!#9", htons), REG(htons),
    {0, 0}};

const HleEntry hle_misc_table[] = {{0, 0}};
void hle_winrt_obj_init(void);
void hle_winrt_classes_init(void);
void hle_winrt_init(void) { hle_winrt_obj_init(); hle_winrt_classes_init(); }
