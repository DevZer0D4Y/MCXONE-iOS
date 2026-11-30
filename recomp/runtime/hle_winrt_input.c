/* Xbox users, controllers and gamepads; WinRT collections. */
#include "winrt.h"
#include "input.h"

#define M(name) static void name(Ctx *c)

/* ---------------------------------------------------------------- SHA-1 (for parameterized IIDs) */
typedef struct { uint32_t h[5]; uint64_t n; uint8_t b[64]; } Sha1;
static uint32_t rol(uint32_t v, int s) { return (v << s) | (v >> (32 - s)); }
static void sha1_block(Sha1 *s, const uint8_t *p)
{
    uint32_t w[80], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5a827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
        else { f = b ^ c ^ d; k = 0xca62c1d6; }
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}
static void sha1(const uint8_t *data, size_t len, uint8_t out[20])
{
    Sha1 s = {{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0}, 0, {0}};
    size_t i = 0;
    for (; i + 64 <= len; i += 64) sha1_block(&s, data + i);
    uint8_t blk[128] = {0};
    size_t r = len - i;
    memcpy(blk, data + i, r);
    blk[r] = 0x80;
    size_t tot = r + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int k = 0; k < 8; k++) blk[tot - 1 - k] = (uint8_t)(bits >> (8 * k));
    for (size_t k = 0; k < tot; k += 64) sha1_block(&s, blk + k);
    for (int k = 0; k < 5; k++) { out[4 * k] = (uint8_t)(s.h[k] >> 24); out[4 * k + 1] = (uint8_t)(s.h[k] >> 16); out[4 * k + 2] = (uint8_t)(s.h[k] >> 8); out[4 * k + 3] = (uint8_t)s.h[k]; }
}
/* WinRT parameterized interface IID from its signature string */
void winrt_piid(const char *sig, uint8_t iid[16])
{
    static const uint8_t ns[16] = {0x11, 0xf4, 0x7a, 0xd5, 0x7b, 0x73, 0x42, 0xc0, 0xab, 0xae, 0x87, 0x8b, 0x1e, 0x16, 0xad, 0xee};
    size_t n = strlen(sig);
    uint8_t *buf = malloc(16 + n), h[20];
    memcpy(buf, ns, 16);
    memcpy(buf + 16, sig, n);
    sha1(buf, 16 + n, h);
    free(buf);
    h[6] = (uint8_t)((h[6] & 0x0f) | 0x50);
    h[8] = (uint8_t)((h[8] & 0x3f) | 0x80);
    /* big-endian GUID bytes -> little-endian in-memory GUID */
    iid[0] = h[3]; iid[1] = h[2]; iid[2] = h[1]; iid[3] = h[0];
    iid[4] = h[5]; iid[5] = h[4]; iid[6] = h[7]; iid[7] = h[6];
    memcpy(iid + 8, h + 8, 8);
}
static void iid_sig(const char *iface, char *out)
{
    const WIfaceMeta *m = winrt_meta_by_name(iface);
    char g[48];
    winrt_iid_str(m->iid, g);
    sprintf(out, "{%s}", g);
}
static void rc_sig(const char *cls, char *out)
{
    char is[64];
    iid_sig(winrt_default_iface(cls), is);
    sprintf(out, "rc(%s;%s)", cls, is);
}

/* ---------------------------------------------------------------- collections */
static const WMethod m_vview[] = {{6, "GetAt", 2, 8, ""}, {7, "get_Size", 1, 4, ""}, {8, "IndexOf", 3, 4, ""}, {9, "GetMany", 4, 4, ""}, {0}};
static const WMethod m_iterable[] = {{6, "First", 1, 8, ""}, {0}};
static const WMethod m_iterator[] = {{6, "get_Current", 1, 8, ""}, {7, "get_HasCurrent", 1, 1, ""}, {8, "MoveNext", 1, 1, ""}, {9, "GetMany", 3, 4, ""}, {0}};
typedef struct VecState { uint64_t items[16]; uint32_t n; } VecState;
typedef struct IterState { WObj *vec; uint32_t pos; } IterState;

M(Vec_GetAt)
{
    VecState *v = wthis(c)->state;
    uint32_t i = (uint32_t)A2;
    if (i >= v->n) { S64(A3, 0); RET(0x8000000bu); } /* E_BOUNDS */
    wguest_addref(c, v->items[i]);
    S64(A3, v->items[i]);
    RET(S_OK_);
}
M(Vec_get_Size) { VecState *v = wthis(c)->state; S32(A2, v->n); RET(S_OK_); }
M(Vec_IndexOf)
{
    VecState *v = wthis(c)->state;
    for (uint32_t i = 0; i < v->n; i++)
        if (v->items[i] == A2) { S32(A3, i); S8(A4, 1); RET(S_OK_); }
    S32(A3, 0); S8(A4, 0);
    RET(S_OK_);
}
M(Vec_GetMany)
{
    VecState *v = wthis(c)->state;
    uint32_t start = (uint32_t)A2, cap = (uint32_t)A3, k = 0;
    for (uint32_t i = start; i < v->n && k < cap; i++, k++) { wguest_addref(c, v->items[i]); S64(A4 + 8 * k, v->items[i]); }
    S32(ARG(5), k);
    RET(S_OK_);
}
static const WClass iter_cls;
M(Vec_First)
{
    IterState *s = calloc(1, sizeof *s);
    s->vec = wthis(c);
    wobj_addref(s->vec);
    WObj *it = wobj_new(&iter_cls, s);
    /* expose the iterator interface matching the vector's element type */
    WObj *vo = wthis(c);
    for (int i = 0; i < vo->niface; i++)
        if (strstr(vo->ifaces[i].meta->name, "IIterable")) {
            char nm[300];
            snprintf(nm, sizeof nm, "%s", vo->ifaces[i].meta->name);
            char *p = strstr(nm, "IIterable");
            memcpy(p, "IIterator", 9);
            const WIfaceMeta *m = winrt_meta_by_name(nm);
            if (m) { WIface *wi = wobj_iface(it, m); S64(A2, (uint64_t)wi); RET(S_OK_); }
        }
    S64(A2, wobj_default(it));
    RET(S_OK_);
}
M(It_get_Current)
{
    IterState *s = wthis(c)->state;
    VecState *v = s->vec->state;
    if (s->pos >= v->n) { S64(A2, 0); RET(0x8000000bu); }
    wguest_addref(c, v->items[s->pos]);
    S64(A2, v->items[s->pos]);
    RET(S_OK_);
}
M(It_get_HasCurrent) { IterState *s = wthis(c)->state; S8(A2, s->pos < ((VecState *)s->vec->state)->n); RET(S_OK_); }
M(It_MoveNext) { IterState *s = wthis(c)->state; s->pos++; S8(A2, s->pos < ((VecState *)s->vec->state)->n); RET(S_OK_); }

/* Dynamic metadata for IVectorView<T>/IIterable<T>/IIterator<T> over a given element signature */
typedef struct DynMeta { WIfaceMeta m; struct DynMeta *next; } DynMeta;
static DynMeta *dyn;
static OsMutex dyn_lock;
const WIfaceMeta *winrt_dyn_meta(const char *name, const char *sig, const WMethod *methods, int nslots)
{
    os_mutex_lock(&dyn_lock);
    for (DynMeta *d = dyn; d; d = d->next)
        if (!strcmp(d->m.name, name)) { os_mutex_unlock(&dyn_lock); return &d->m; }
    DynMeta *d = calloc(1, sizeof *d);
    d->m.name = strdup(name);
    winrt_piid(sig, d->m.iid);
    d->m.has_iid = 1;
    d->m.nslots = nslots;
    d->m.methods = methods;
    d->next = dyn;
    dyn = d;
    os_mutex_unlock(&dyn_lock);
    return &d->m;
}
static const WIfaceMeta *dyn_by_name(const char *name)
{
    for (DynMeta *d = dyn; d; d = d->next) if (!strcmp(d->m.name, name)) return &d->m;
    return 0;
}

typedef struct VecClass { WClass cls; WImpl impls[16]; } VecClass;
static VecClass *vec_classes[32];
static int nvec_classes;

/* make IVectorView/IIterable/IIterator metadata for an element signature (two
 * signatures: as runtime class and as interface, either may be requested) */
static const WClass *vec_class_for(const char *label, const char *const *sigs, int nsigs)
{
    for (int i = 0; i < nvec_classes; i++) if (!strcmp(vec_classes[i]->cls.name, label)) return &vec_classes[i]->cls;
    VecClass *vc = calloc(1, sizeof *vc);
    const char **ifs = calloc(8, sizeof(char *));
    int ni = 0, k = 0;
    for (int s = 0; s < nsigs; s++) {
        char nm[300], sg[512];
        snprintf(nm, sizeof nm, "IVectorView<%s>", sigs[s]);
        snprintf(sg, sizeof sg, "pinterface({bbe1fa4c-b0e3-4583-baef-1f1b2e483e56};%s)", sigs[s]);
        const WIfaceMeta *mv = winrt_dyn_meta(nm, sg, m_vview, 10);
        ifs[ni++] = mv->name;
        snprintf(nm, sizeof nm, "IIterable<%s>", sigs[s]);
        snprintf(sg, sizeof sg, "pinterface({faa585ea-6214-4217-afda-7f46de5869b3};%s)", sigs[s]);
        const WIfaceMeta *mi = winrt_dyn_meta(nm, sg, m_iterable, 7);
        ifs[ni++] = mi->name;
        snprintf(nm, sizeof nm, "IIterator<%s>", sigs[s]);
        snprintf(sg, sizeof sg, "pinterface({6a79e863-4300-459a-9966-cbb660963ee1};%s)", sigs[s]);
        winrt_dyn_meta(nm, sg, m_iterator, 10);
        vc->impls[k++] = (WImpl){mv->name, "GetAt", Vec_GetAt};
        vc->impls[k++] = (WImpl){mv->name, "get_Size", Vec_get_Size};
        vc->impls[k++] = (WImpl){mv->name, "IndexOf", Vec_IndexOf};
        vc->impls[k++] = (WImpl){mv->name, "GetMany", Vec_GetMany};
        vc->impls[k++] = (WImpl){mi->name, "First", Vec_First};
    }
    vc->cls.name = strdup(label);
    vc->cls.impls = vc->impls;
    vc->cls.ifaces = ifs;
    vc->cls.accept_any_known = 0;
    vec_classes[nvec_classes++] = vc;
    return &vc->cls;
}
/* iterator vtables need the dynamic interface names: impls are added as
 * element types appear (before any iterator vtable for them is built) */
static WImpl iter_dyn_impls[64];
static int niter_dyn;
static const WClass iter_cls = {"IIterator", iter_dyn_impls, 0, 0, 0};
static void iter_register(const char *iname)
{
    for (int i = 0; i < niter_dyn; i++) if (!strcmp(iter_dyn_impls[i].iface, iname)) return;
    iter_dyn_impls[niter_dyn++] = (WImpl){iname, "get_Current", It_get_Current};
    iter_dyn_impls[niter_dyn++] = (WImpl){iname, "get_HasCurrent", It_get_HasCurrent};
    iter_dyn_impls[niter_dyn++] = (WImpl){iname, "MoveNext", It_MoveNext};
}

uint64_t winrt_vector(const char *label, const char *const *sigs, int nsigs, const uint64_t *items, uint32_t n)
{
    const WClass *cls = vec_class_for(label, sigs, nsigs);
    for (int s = 0; s < nsigs; s++) { char nm[300]; snprintf(nm, sizeof nm, "IIterator<%s>", sigs[s]); iter_register(nm); }
    VecState *v = calloc(1, sizeof *v);
    v->n = n > 16 ? 16 : n;
    memcpy(v->items, items, 8 * (size_t)v->n);
    WObj *o = wobj_new(cls, v);
    return wobj_default(o);
}

/* ---------------------------------------------------------------- user, gamepad */
static WObj *g_user, *g_gamepad, *g_display;
static uint64_t user_vec_items[1], pad_items[1];
static char sig_user_rc[128], sig_user_if[64], sig_pad_if[64], sig_ctrl_if[64];

M(User_get_Id) { S32(A2, 1); RET(S_OK_); }
M(User_get_IsGuest) { S8(A2, 0); RET(S_OK_); }
M(User_get_IsSignedIn) { S8(A2, 1); RET(S_OK_); }
M(User_get_Location) { S32(A2, 0); RET(S_OK_); }
M(User_get_XboxUserId) { S64(A2, hstring_from_utf8("2533274800000001")); RET(S_OK_); }
M(User_get_XboxUserHash) { S64(A2, hstring_from_utf8("1234567890")); RET(S_OK_); }
M(User_get_Sponsor) { S64(A2, 0); RET(S_OK_); }
M(User_get_DisplayInfo) { wobj_addref(g_display); S64(A2, (uint64_t)wobj_iface_by_name(g_display, "Windows.Xbox.System.IUserDisplayInfo")); RET(S_OK_); }
M(User_get_Controllers)
{
    const char *sigs[] = {sig_ctrl_if};
    uint64_t it = (uint64_t)wobj_iface_by_name(g_gamepad, "Windows.Xbox.Input.IController");
    S64(A2, winrt_vector("controllers", sigs, 1, &it, 1));
    RET(S_OK_);
}
M(User_get_AudioDevices) { const char *sigs[] = {"{00000000-0000-0000-0000-000000000000}"}; S64(A2, winrt_vector("audio", sigs, 1, 0, 0)); RET(S_OK_); }
static const WImpl user_impls[] = {
    {"Windows.Xbox.System.IUser", "get_Id", User_get_Id}, {"Windows.Xbox.System.IUser", "get_IsGuest", User_get_IsGuest},
    {"Windows.Xbox.System.IUser", "get_IsSignedIn", User_get_IsSignedIn}, {"Windows.Xbox.System.IUser", "get_Location", User_get_Location},
    {"Windows.Xbox.System.IUser", "get_XboxUserId", User_get_XboxUserId}, {"Windows.Xbox.System.IUser", "get_XboxUserHash", User_get_XboxUserHash},
    {"Windows.Xbox.System.IUser", "get_Sponsor", User_get_Sponsor}, {"Windows.Xbox.System.IUser", "get_DisplayInfo", User_get_DisplayInfo},
    {"Windows.Xbox.System.IUser", "get_Controllers", User_get_Controllers}, {"Windows.Xbox.System.IUser", "get_AudioDevices", User_get_AudioDevices},
    {0}};
static const char *const user_ifaces[] = {"Windows.Xbox.System.IUser", 0};
static const WClass user_cls = {"Windows.Xbox.System.User", user_impls, user_ifaces, 1, 0};

static const char *gamertag(void) { const char *g = getenv("XR_GAMERTAG"); return g ? g : "Player"; }
M(Disp_get_Gamertag) { S64(A2, hstring_from_utf8(gamertag())); RET(S_OK_); }
M(Disp_get_Name) { S64(A2, hstring_from_utf8(gamertag())); RET(S_OK_); }
M(Disp_get_AgeGroup) { S32(A2, 3); RET(S_OK_); } /* Adult */
static const WImpl disp_impls[] = {
    {"Windows.Xbox.System.IUserDisplayInfo", "get_Gamertag", Disp_get_Gamertag},
    {"Windows.Xbox.System.IUserDisplayInfo", "get_ApplicationDisplayName", Disp_get_Name},
    {"Windows.Xbox.System.IUserDisplayInfo", "get_GameDisplayName", Disp_get_Name},
    {"Windows.Xbox.System.IUserDisplayInfo", "get_AgeGroup", Disp_get_AgeGroup},
    {0}};
static const char *const disp_ifaces[] = {"Windows.Xbox.System.IUserDisplayInfo", 0};
static const WClass disp_cls = {"Windows.Xbox.System.UserDisplayInfo", disp_impls, disp_ifaces, 1, 0};

M(UserStatics_get_Users)
{
    const char *sigs[] = {sig_user_rc, sig_user_if};
    S64(A2, winrt_vector("users", sigs, 2, user_vec_items, 1));
    RET(S_OK_);
}
M(UserStatics_GetUserById) { wobj_addref(g_user); S64(A3, user_vec_items[0]); RET(S_OK_); }
M(UserStatics_get_OnlineState) { S32(A2, 1); RET(S_OK_); } /* offline */
M(ev_add) { if (A3) S64(A3, 1); RET(S_OK_); }
M(ev_remove) { RET(S_OK_); }
static const WImpl user_statics_impls[] = {
    {"Windows.Xbox.System.IUserStatics", "get_Users", UserStatics_get_Users},
    {"Windows.Xbox.System.IUserStatics", "GetUserById", UserStatics_GetUserById},
    {"Windows.Xbox.System.IUserStatics", "get_OnlineState", UserStatics_get_OnlineState},
    {"Windows.Xbox.System.IUserStatics", "add_UserAdded", ev_add}, {"Windows.Xbox.System.IUserStatics", "add_UserRemoved", ev_add},
    {"Windows.Xbox.System.IUserStatics", "add_OnlineStateChanged", ev_add}, {"Windows.Xbox.System.IUserStatics", "add_SignOutStarted", ev_add},
    {"Windows.Xbox.System.IUserStatics", "add_SignInCompleted", ev_add}, {"Windows.Xbox.System.IUserStatics", "add_AudioDeviceAdded", ev_add},
    {"Windows.Xbox.System.IUserStatics", "add_AudioDeviceRemoved", ev_add}, {"Windows.Xbox.System.IUserStatics", "add_AudioDeviceChanged", ev_add},
    {0}};
static const WClass user_statics_cls = {"Windows.Xbox.System.User", user_statics_impls, 0, 1, 0};

/* gamepad reading */
typedef struct ReadState { XrPad p; } ReadState;
#define RB(name, bit) M(Rd_##name) { ReadState *r = wthis(c)->state; S8(A2, (r->p.buttons >> bit) & 1); RET(S_OK_); }
RB(Menu, 2) RB(View, 3) RB(A, 4) RB(B, 5) RB(X, 6) RB(Y, 7) RB(Up, 8) RB(Down, 9) RB(Left, 10) RB(Right, 11)
RB(LS, 12) RB(RS, 13) RB(LT_, 14) RB(RT_, 15)
#define RF(name, field) M(Rd_##name) { ReadState *r = wthis(c)->state; memcpy(PTR(A2), &r->p.field, 4); RET(S_OK_); }
RF(LTrig, lt) RF(RTrig, rt) RF(LX, lx) RF(LY, ly) RF(RX, rx) RF(RY, ry)
M(Rd_get_Buttons) { ReadState *r = wthis(c)->state; S32(A2, r->p.buttons); RET(S_OK_); }
M(Rd_get_Timestamp) { ReadState *r = wthis(c)->state; S64(A2, r->p.timestamp); RET(S_OK_); }
#define RI "Windows.Xbox.Input.IGamepadReading"
static const WImpl read_impls[] = {
    {RI, "get_Timestamp", Rd_get_Timestamp}, {RI, "get_Buttons", Rd_get_Buttons},
    {RI, "get_IsDPadUpPressed", Rd_Up}, {RI, "get_IsDPadDownPressed", Rd_Down}, {RI, "get_IsDPadLeftPressed", Rd_Left},
    {RI, "get_IsDPadRightPressed", Rd_Right}, {RI, "get_IsMenuPressed", Rd_Menu}, {RI, "get_IsViewPressed", Rd_View},
    {RI, "get_IsLeftThumbstickPressed", Rd_LT_}, {RI, "get_IsRightThumbstickPressed", Rd_RT_},
    {RI, "get_IsLeftShoulderPressed", Rd_LS}, {RI, "get_IsRightShoulderPressed", Rd_RS},
    {RI, "get_IsAPressed", Rd_A}, {RI, "get_IsBPressed", Rd_B}, {RI, "get_IsXPressed", Rd_X}, {RI, "get_IsYPressed", Rd_Y},
    {RI, "get_LeftTrigger", Rd_LTrig}, {RI, "get_RightTrigger", Rd_RTrig}, {RI, "get_LeftThumbstickX", Rd_LX},
    {RI, "get_LeftThumbstickY", Rd_LY}, {RI, "get_RightThumbstickX", Rd_RX}, {RI, "get_RightThumbstickY", Rd_RY},
    {0}};
static const char *const read_ifaces[] = {RI, 0};
static void read_destroy(WObj *o) { free(o->state); }
static const WClass read_cls = {"Windows.Xbox.Input.GamepadReading", read_impls, read_ifaces, 1, read_destroy};

M(Pad_GetCurrentReading)
{
    ReadState *r = calloc(1, sizeof *r);
    xr_input_poll(0, &r->p);
    WObj *o = wobj_new(&read_cls, r);
    S64(A2, wobj_default(o));
    RET(S_OK_);
}
M(Pad_GetRawCurrentReading)
{
    XrPad p;
    xr_input_poll(0, &p);
    uint64_t o = A2;
    memset(PTR(o), 0, 40);
    S64(o, p.timestamp); S32(o + 8, p.buttons);
    memcpy(PTR(o + 12), &p.lt, 4); memcpy(PTR(o + 16), &p.rt, 4);
    memcpy(PTR(o + 20), &p.lx, 4); memcpy(PTR(o + 24), &p.ly, 4);
    memcpy(PTR(o + 28), &p.rx, 4); memcpy(PTR(o + 32), &p.ry, 4);
    RET(S_OK_);
}
M(Pad_SetVibration) { RET(S_OK_); }
M(Ctrl_get_Id) { S64(A2, 0x1001); RET(S_OK_); }
M(Ctrl_get_Type) { S64(A2, hstring_from_utf8("Windows.Xbox.Input.Gamepad")); RET(S_OK_); }
M(Ctrl_get_User) { wobj_addref(g_user); S64(A2, user_vec_items[0]); RET(S_OK_); }
static const WImpl pad_impls[] = {
    {"Windows.Xbox.Input.IGamepad", "GetCurrentReading", Pad_GetCurrentReading},
    {"Windows.Xbox.Input.IGamepad", "GetRawCurrentReading", Pad_GetRawCurrentReading},
    {"Windows.Xbox.Input.IGamepad", "SetVibration", Pad_SetVibration},
    {"Windows.Xbox.Input.IGamepad", "add_ReadingChanged", ev_add}, {"Windows.Xbox.Input.IGamepad", "remove_ReadingChanged", ev_remove},
    {"Windows.Xbox.Input.IController", "get_Id", Ctrl_get_Id}, {"Windows.Xbox.Input.IController", "get_Type", Ctrl_get_Type},
    {"Windows.Xbox.Input.IController", "get_User", Ctrl_get_User},
    {0}};
static const char *const pad_ifaces[] = {"Windows.Xbox.Input.IGamepad", "Windows.Xbox.Input.IController", 0};
static const WClass pad_cls = {"Windows.Xbox.Input.Gamepad", pad_impls, pad_ifaces, 1, 0};

M(PadStatics_get_Gamepads)
{
    const char *sigs[] = {sig_pad_if};
    S64(A2, winrt_vector("gamepads", sigs, 1, pad_items, 1));
    RET(S_OK_);
}
static const WImpl pad_statics_impls[] = {
    {"Windows.Xbox.Input.IGamepadStatics", "get_Gamepads", PadStatics_get_Gamepads},
    {"Windows.Xbox.Input.IGamepadStatics", "add_GamepadAdded", ev_add}, {"Windows.Xbox.Input.IGamepadStatics", "add_GamepadRemoved", ev_add},
    {0}};
static const WClass pad_statics_cls = {"Windows.Xbox.Input.Gamepad", pad_statics_impls, 0, 1, 0};

M(CtrlStatics_get_Controllers)
{
    const char *sigs[] = {sig_ctrl_if};
    uint64_t it = (uint64_t)wobj_iface_by_name(g_gamepad, "Windows.Xbox.Input.IController");
    S64(A2, winrt_vector("controllers", sigs, 1, &it, 1));
    RET(S_OK_);
}
static const WImpl ctrl_statics_impls[] = {
    {"Windows.Xbox.Input.IControllerStatics", "get_Controllers", CtrlStatics_get_Controllers},
    {"Windows.Xbox.Input.IControllerStatics", "add_ControllerAdded", ev_add}, {"Windows.Xbox.Input.IControllerStatics", "add_ControllerRemoved", ev_add},
    {"Windows.Xbox.Input.IControllerStatics", "add_ControllerPairingChanged", ev_add},
    {"Windows.Xbox.Input.IControllerStatics", "add_ControllerOrderChanged", ev_add},
    {0}};
static const WClass ctrl_statics_cls = {"Windows.Xbox.Input.Controller", ctrl_statics_impls, 0, 1, 0};

uint64_t winrt_signed_in_user(void) { wobj_addref(g_user); return user_vec_items[0]; }

/* SystemUI: the account picker immediately "picks" our signed-in user */
M(Picker_get_User) { wobj_addref(g_user); S64(A2, user_vec_items[0]); RET(S_OK_); }
static const WImpl picker_impls[] = {{"Windows.Xbox.UI.IAccountPickerResult", "get_User", Picker_get_User}, {0}};
static const char *const picker_ifaces[] = {"Windows.Xbox.UI.IAccountPickerResult", 0};
static const WClass picker_cls = {"Windows.Xbox.UI.AccountPickerResult", picker_impls, picker_ifaces, 1, 0};
M(SysUI_ShowAccountPickerAsync)
{
    uint64_t out = A4;   /* (controller, options, out) */
    WObj *r = wobj_new(&picker_cls, 0);
    xr_log("[winrt] SystemUI.ShowAccountPickerAsync -> signed-in user\n");
    S64(out, winrt_async_new(wobj_default(r), 0, 0));
    RET(S_OK_);
}
static const WImpl sysui_impls[] = {{"Windows.Xbox.UI.ISystemUIStatics", "ShowAccountPickerAsync", SysUI_ShowAccountPickerAsync}, {0}};
static const WClass sysui_cls = {"Windows.Xbox.UI.SystemUI", sysui_impls, 0, 1, 0};

const WIfaceMeta *winrt_dyn_lookup_iid(const uint8_t *iid)
{
    for (DynMeta *d = dyn; d; d = d->next) if (!memcmp(d->m.iid, iid, 16)) return &d->m;
    return 0;
}
const WIfaceMeta *winrt_dyn_lookup_name(const char *n) { return dyn_by_name(n); }
const WImpl *winrt_dyn_impls(void) { return iter_dyn_impls; }

void hle_winrt_input_init(void)
{
    os_mutex_init(&dyn_lock);
    iid_sig("Windows.Xbox.System.IUser", sig_user_if);
    rc_sig("Windows.Xbox.System.User", sig_user_rc);
    iid_sig("Windows.Xbox.Input.IGamepad", sig_pad_if);
    iid_sig("Windows.Xbox.Input.IController", sig_ctrl_if);
    g_display = wobj_new(&disp_cls, 0);
    g_user = wobj_new(&user_cls, 0);
    g_gamepad = wobj_new(&pad_cls, 0);
    user_vec_items[0] = wobj_default(g_user);
    pad_items[0] = wobj_default(g_gamepad);
    winrt_register_class(&user_statics_cls);
    winrt_register_class(&pad_statics_cls);
    winrt_register_class(&ctrl_statics_cls);
    winrt_register_class(&sysui_cls);
    xr_input_init();
}
