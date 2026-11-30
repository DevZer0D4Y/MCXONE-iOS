/* Runtime classes with real behaviour: the application model (CoreApplication,
 * CoreApplicationView, CoreWindow, CoreDispatcher).  Everything else falls
 * back to logged stubs (hle_winrt_obj.c). */
#include "winrt.h"

#define M(name) static void name(Ctx *c)

/* ---------------------------------------------------------------- event lists */
typedef struct EvList { uint64_t h[16]; int n; } EvList;
static uint64_t ev_add(Ctx *c, EvList *l, uint64_t handler)
{
    if (l->n >= 16) return 0;
    wguest_addref(c, handler);
    l->h[l->n++] = handler;
    return (uint64_t)l->n;
}
static void ev_fire(Ctx *c, EvList *l, uint64_t sender, uint64_t args)
{
    for (int i = 0; i < l->n; i++)
        if (l->h[i]) WCALL(c, l->h[i], 3, sender, args);
}

/* ---------------------------------------------------------------- CoreDispatcher */
M(Dispatcher_ProcessEvents) { RET(S_OK_); }
M(Dispatcher_get_HasThreadAccess) { S8(A2, 1); RET(S_OK_); }
static const WImpl dispatcher_impls[] = {
    {"Windows.UI.Core.ICoreDispatcher", "ProcessEvents", Dispatcher_ProcessEvents},
    {"Windows.UI.Core.ICoreDispatcher", "get_HasThreadAccess", Dispatcher_get_HasThreadAccess},
    {0}};
static const char *const dispatcher_ifaces[] = {"Windows.UI.Core.ICoreDispatcher", 0};
static const WClass dispatcher_cls = {"Windows.UI.Core.CoreDispatcher", dispatcher_impls, dispatcher_ifaces, 1, 0};

/* ---------------------------------------------------------------- CoreWindow */
typedef struct WindowState {
    WObj *dispatcher;
    EvList closed, visibility, activated, sizechanged, keydown, keyup, character;
    float width, height;
} WindowState;
static WObj *core_window;
static WindowState wstate = {.width = 1920, .height = 1080};

M(Window_Activate) { xr_log("[app] CoreWindow.Activate\n"); RET(S_OK_); }
M(Window_get_Dispatcher) { wobj_addref(wstate.dispatcher); S64(A2, wobj_default(wstate.dispatcher)); RET(S_OK_); }
M(Window_get_Bounds) { uint64_t r = A2; S32(r, 0); S32(r + 4, 0); memcpy(PTR(r + 8), &wstate.width, 4); memcpy(PTR(r + 12), &wstate.height, 4); RET(S_OK_); }
M(Window_get_Visible) { S8(A2, 1); RET(S_OK_); }
#define EVADD(fn, list) M(fn) { S64(A3, ev_add(c, &wstate.list, A2)); RET(S_OK_); }
EVADD(Window_add_Closed, closed)
EVADD(Window_add_VisibilityChanged, visibility)
EVADD(Window_add_Activated, activated)
EVADD(Window_add_SizeChanged, sizechanged)
EVADD(Window_add_KeyDown, keydown)
EVADD(Window_add_KeyUp, keyup)
EVADD(Window_add_CharacterReceived, character)
M(Window_remove_event) { RET(S_OK_); }
static const WImpl window_impls[] = {
    {"Windows.UI.Core.ICoreWindow", "Activate", Window_Activate},
    {"Windows.UI.Core.ICoreWindow", "get_Dispatcher", Window_get_Dispatcher},
    {"Windows.UI.Core.ICoreWindow", "get_Bounds", Window_get_Bounds},
    {"Windows.UI.Core.ICoreWindow", "get_Visible", Window_get_Visible},
    {"Windows.UI.Core.ICoreWindow", "add_Closed", Window_add_Closed},
    {"Windows.UI.Core.ICoreWindow", "add_VisibilityChanged", Window_add_VisibilityChanged},
    {"Windows.UI.Core.ICoreWindow", "add_Activated", Window_add_Activated},
    {"Windows.UI.Core.ICoreWindow", "add_SizeChanged", Window_add_SizeChanged},
    {"Windows.UI.Core.ICoreWindow", "add_KeyDown", Window_add_KeyDown},
    {"Windows.UI.Core.ICoreWindow", "add_KeyUp", Window_add_KeyUp},
    {"Windows.UI.Core.ICoreWindow", "add_CharacterReceived", Window_add_CharacterReceived},
    {"Windows.UI.Core.ICoreWindow", "remove_Closed", Window_remove_event},
    {"Windows.UI.Core.ICoreWindow", "remove_VisibilityChanged", Window_remove_event},
    {"Windows.UI.Core.ICoreWindow", "remove_KeyDown", Window_remove_event},
    {"Windows.UI.Core.ICoreWindow", "remove_KeyUp", Window_remove_event},
    {"Windows.UI.Core.ICoreWindow", "remove_CharacterReceived", Window_remove_event},
    {0}};
static const char *const window_ifaces[] = {"Windows.UI.Core.ICoreWindow", 0};
static const WClass window_cls = {"Windows.UI.Core.CoreWindow", window_impls, window_ifaces, 1, 0};

static WObj *get_core_window(void)
{
    if (!core_window) {
        wstate.dispatcher = wobj_new(&dispatcher_cls, 0);
        core_window = wobj_new(&window_cls, &wstate);
    }
    return core_window;
}
M(WindowStatic_GetForCurrentThread) { WObj *w = get_core_window(); wobj_addref(w); S64(A2, wobj_default(w)); RET(S_OK_); }
static const WImpl window_static_impls[] = {
    {"Windows.UI.Core.ICoreWindowStatic", "GetForCurrentThread", WindowStatic_GetForCurrentThread}, {0}};
static const WClass window_factory_cls = {"Windows.UI.Core.CoreWindow", window_static_impls, 0, 1, 0};

/* ---------------------------------------------------------------- activation args */
M(Args_get_Kind) { S32(A2, 0); RET(S_OK_); }                 /* ActivationKind.Launch */
M(Args_get_PreviousExecutionState) { S32(A2, 0); RET(S_OK_); } /* NotRunning */
static const WImpl args_impls[] = {
    {"Windows.ApplicationModel.Activation.IActivatedEventArgs", "get_Kind", Args_get_Kind},
    {"Windows.ApplicationModel.Activation.IActivatedEventArgs", "get_PreviousExecutionState", Args_get_PreviousExecutionState},
    {0}};
static const char *const args_ifaces[] = {"Windows.ApplicationModel.Activation.IActivatedEventArgs", 0};
static const WClass args_cls = {"Windows.ApplicationModel.Activation.LaunchActivatedEventArgs", args_impls, args_ifaces, 1, 0};

/* ---------------------------------------------------------------- CoreApplicationView */
static EvList view_activated;
static WObj *app_view;
M(View_add_Activated) { S64(A3, ev_add(c, &view_activated, A2)); RET(S_OK_); }
M(View_get_CoreWindow) { WObj *w = get_core_window(); wobj_addref(w); S64(A2, wobj_default(w)); RET(S_OK_); }
static const WImpl view_impls[] = {
    {"Windows.ApplicationModel.Core.ICoreApplicationView", "add_Activated", View_add_Activated},
    {"Windows.ApplicationModel.Core.ICoreApplicationView", "get_CoreWindow", View_get_CoreWindow},
    {0}};
static const char *const view_ifaces[] = {"Windows.ApplicationModel.Core.ICoreApplicationView", 0};
static const WClass view_cls = {"Windows.ApplicationModel.Core.CoreApplicationView", view_impls, view_ifaces, 1, 0};

/* ---------------------------------------------------------------- CoreApplication */
static EvList app_suspending, app_resuming;
M(App_add_Suspending) { S64(A3, ev_add(c, &app_suspending, A2)); RET(S_OK_); }
M(App_add_Resuming) { S64(A3, ev_add(c, &app_resuming, A2)); RET(S_OK_); }
M(App_remove_event) { RET(S_OK_); }
M(App_GetCurrentView) { wobj_addref(app_view); S64(A2, wobj_default(app_view)); RET(S_OK_); }
M(App_get_Id) { S64(A2, hstring_from_utf8("App")); RET(S_OK_); }

/* IFrameworkView: Initialize 6, SetWindow 7, Load 8, Run 9, Uninitialize 10 */
M(App_Run)
{
    uint64_t source = A2;
    uint64_t view = 0;
    if (!app_view) app_view = wobj_new(&view_cls, 0);
    WObj *win = get_core_window();
    xr_log("[app] CoreApplication.Run: creating the game's view\n");
    uint64_t hr = WCALL(c, source, 6, (uint64_t)&view);                 /* IFrameworkViewSource.CreateView */
    if ((int32_t)hr < 0 || !view) xr_fatal(c, "CreateView failed %08x", (uint32_t)hr);
    {
        char b[64];
        for (int s = 6; s <= 10; s++) xr_log("[app] view vtable slot %d = %s\n", s, xr_describe(L64(L64(view) + 8 * s), b, sizeof b));
    }
    xr_log("[app] IFrameworkView.Initialize\n");
    hr = WCALL(c, view, 6, wobj_default(app_view));
    xr_log("[app] IFrameworkView.SetWindow (%08x)\n", (uint32_t)hr);
    hr = WCALL(c, view, 7, wobj_default(win));
    xr_log("[app] IFrameworkView.Load (%08x)\n", (uint32_t)hr);
    uint64_t entry = hstring_from_utf8("Minecraft.Client.App");
    hr = WCALL(c, view, 8, entry);
    xr_log("[app] firing Activated (%08x)\n", (uint32_t)hr);
    WObj *args = wobj_new(&args_cls, 0);
    ev_fire(c, &view_activated, wobj_default(app_view), wobj_default(args));
    xr_log("[app] IFrameworkView.Run\n");
    hr = WCALL(c, view, 9, 0);
    xr_log("[app] IFrameworkView.Run returned %08x\n", (uint32_t)hr);
    WCALL(c, view, 10, 0);
    RET(S_OK_);
}
static const WImpl app_impls[] = {
    {"Windows.ApplicationModel.Core.ICoreApplication", "Run", App_Run},
    {"Windows.ApplicationModel.Core.ICoreApplication", "add_Suspending", App_add_Suspending},
    {"Windows.ApplicationModel.Core.ICoreApplication", "add_Resuming", App_add_Resuming},
    {"Windows.ApplicationModel.Core.ICoreApplication", "remove_Suspending", App_remove_event},
    {"Windows.ApplicationModel.Core.ICoreApplication", "remove_Resuming", App_remove_event},
    {"Windows.ApplicationModel.Core.ICoreApplication", "GetCurrentView", App_GetCurrentView},
    {"Windows.ApplicationModel.Core.ICoreApplication", "get_Id", App_get_Id},
    {0}};
static const WClass app_cls = {"Windows.ApplicationModel.Core.CoreApplication", app_impls, 0, 1, 0};

void hle_winrt_input_init(void);
void hle_winrt_storage_init(void);
void hle_winrt_classes_init(void)
{
    hle_winrt_input_init();
    hle_winrt_storage_init();
    winrt_register_class(&app_cls);
    winrt_register_class(&window_factory_cls);
}
