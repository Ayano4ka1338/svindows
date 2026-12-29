/* USER cursor handles, independent activation/focus, capture and queued key
 * state. win32k routes pointer input to child HWNDs without drawing a cursor. */
extern void SetLastError(DWORD error);

__declspec(dllimport) UINT64 NtUserSetCursor(HCURSOR cursor);
__declspec(dllimport) UINT64 NtUserDestroyCursor(HCURSOR cursor);
__declspec(dllimport) UINT64 NtUserSetFocus(HWND hwnd);
__declspec(dllimport) UINT64 NtUserGetFocus(void);
__declspec(dllimport) UINT64 NtUserSetCapture(HWND hwnd);
__declspec(dllimport) UINT64 NtUserReleaseCapture(void);
__declspec(dllimport) UINT64 SvNtUserGetCapture(void);
static RECT g_sv_clip_cursor_rect;
static BOOL g_sv_cursor_clipped;

USER32_API HCURSOR LoadCursorW(HINSTANCE instance, const WCHAR *name)
{
    if (!name)
        return NULL;
    /* The kernel caches cursors per (module, resource) and hands the same
     * handle back for a repeated request, which is what a window class needs:
     * TRUE from LoadCursorW without a second cursor object. */
    SV_LARGE_STRING resource;
    resource.length = IS_INTRESOURCE(name) ? 0
                                           : (ULONG)(sv_wcslen(name) * sizeof(WCHAR));
    resource.flags = 0;
    resource.buffer = name;
    return (HCURSOR)(UINT_PTR)NtUserFindExistingCursorIcon(instance, &resource, NULL);
}

USER32_API HCURSOR SetCursor(HCURSOR cursor)
{
    return (HCURSOR)NtUserSetCursor(cursor);
}

__declspec(dllimport) UINT64 SvNtUserSetCursorPos(int x, int y);

USER32_API BOOL SetCursorPos(int x, int y)
{
    return SvNtUserSetCursorPos(x, y) != 0;
}

typedef struct { DWORD size, flags; HCURSOR cursor; POINT position; } SV_CURSOR_INFO;
__declspec(dllimport) UINT64 SvNtUserGetCursorInfo(SV_CURSOR_INFO *);
__declspec(dllimport) UINT64 SvNtUserShowCursor(BOOL);

USER32_API int ShowCursor(BOOL show)
{
    return (int)SvNtUserShowCursor(show);
}

USER32_API BOOL GetCursorInfo(SV_CURSOR_INFO *info)
{
    if (!info || info->size!=sizeof(*info)) { SetLastError(87); return FALSE; }
    return SvNtUserGetCursorInfo(info)!=0;
}

USER32_API HCURSOR GetCursor(void)
{
    SV_CURSOR_INFO info;
    info.size=sizeof(info);
    return GetCursorInfo(&info) ? info.cursor : NULL;
}

USER32_API HWND SetFocus(HWND hwnd)
{
    /* NtUserSetFocus returns the previously focused window and makes the window
     * manager generate WM_KILLFOCUS/WM_SETFOCUS for the pair, which is the
     * documented SetFocus contract. */
    return (HWND)(UINT_PTR)NtUserSetFocus(hwnd);
}

USER32_API HWND GetFocus(void)
{
    return (HWND)(UINT_PTR)NtUserGetFocus();
}

__declspec(dllimport) UINT64 NtUserSetActiveWindow(HWND hwnd);
__declspec(dllimport) UINT64 NtUserGetForegroundWindow(void);
__declspec(dllimport) UINT64 NtUserGetKeyState(int key);
__declspec(dllimport) UINT64 NtUserTrackMouseEvent(TRACKMOUSEEVENT *event);
USER32_API HWND SetActiveWindow(HWND hwnd) { return (HWND)(UINT_PTR)NtUserSetActiveWindow(hwnd); }
__declspec(dllimport) UINT64 NtUserQueryWindow(HWND hwnd, UINT type);
__declspec(dllimport) DWORD GetCurrentThreadId(void);
USER32_API HWND GetActiveWindow(void)
{
    HWND hwnd = (HWND)(UINT_PTR)NtUserGetForegroundWindow();
    return hwnd && NtUserQueryWindow(hwnd, 0) == GetCurrentThreadId() ? hwnd : NULL;
}
USER32_API HWND GetForegroundWindow(void) { return (HWND)(UINT_PTR)NtUserGetForegroundWindow(); }
USER32_API BOOL TrackMouseEvent(TRACKMOUSEEVENT *event) { return NtUserTrackMouseEvent(event) != 0; }

USER32_API HWND SetCapture(HWND hwnd)
{
    return (HWND)(UINT_PTR)NtUserSetCapture(hwnd);
}

USER32_API BOOL ReleaseCapture(void)
{
    return NtUserReleaseCapture() != 0;
}

USER32_API HWND GetCapture(void)
{
    return (HWND)(UINT_PTR)SvNtUserGetCapture();
}

USER32_API BOOL ClipCursor(const RECT *rect)
{
    if(!rect){g_sv_cursor_clipped=FALSE;return TRUE;}
    if(rect->left>=rect->right||rect->top>=rect->bottom){SetLastError(87);return FALSE;}
    g_sv_clip_cursor_rect=*rect;g_sv_cursor_clipped=TRUE;return TRUE;
}
USER32_API BOOL GetClipCursor(RECT *rect)
{
    if(!rect){SetLastError(87);return FALSE;}
    if(g_sv_cursor_clipped)*rect=g_sv_clip_cursor_rect;
    else *rect=(RECT){0,0,GetSystemMetrics(0),GetSystemMetrics(1)};
    return TRUE;
}

USER32_API short GetKeyState(int key)
{
    return (short)NtUserGetKeyState(key);
}

__declspec(dllimport) UINT64 SvNtUserGetKeyboardState(BYTE *keys);

USER32_API BOOL GetKeyboardState(BYTE *keys)
{
    if (!keys) {
        SetLastError(87);
        return FALSE;
    }
    return SvNtUserGetKeyboardState(keys) != 0;
}

__declspec(dllimport) UINT64 SvNtUserIsIconic(HWND hwnd);

USER32_API BOOL IsIconic(HWND hwnd)
{
    return SvNtUserIsIconic(hwnd) != 0;
}

USER32_API HANDLE GetKeyboardLayout(DWORD thread)
{
    (void)thread;
    /* The USER keyboard mapper has one installed layout, US English. */
    return (HANDLE)(UINT_PTR)0x04090409;
}

extern void SetLastError(DWORD error);

USER32_API HANDLE ActivateKeyboardLayout(HANDLE layout, UINT flags)
{
    UINT_PTR requested = (UINT_PTR)layout;
    /* PREV/NEXT both select the sole installed layout. Unsupported layouts
       must fail rather than claiming that the keyboard mapping changed. */
    if ((flags & ~(0x100u | 0x8u | 0x10u | 0x40000000u)) ||
        (requested != 0 && requested != 1 && requested != 0x04090409)) {
        SetLastError(87);
        return NULL;
    }
    return GetKeyboardLayout(0);
}

typedef void (*SV_WINEVENTPROC)(HANDLE, DWORD, HWND, LONG, LONG, DWORD, DWORD);
__declspec(dllimport) UINT64 NtUserSetWinEventHook(DWORD first, DWORD last,
    HINSTANCE module, const void *module_name, SV_WINEVENTPROC callback,
    DWORD process, DWORD thread, DWORD flags);
__declspec(dllimport) UINT64 NtUserUnhookWinEvent(HANDLE hook);
extern void SetLastError(DWORD error);

USER32_API HANDLE SetWinEventHook(DWORD first, DWORD last, HINSTANCE module,
    SV_WINEVENTPROC callback, DWORD process, DWORD thread, DWORD flags)
{
    if (!callback || first > last || (flags & ~7u)) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return NULL;
    }
    HANDLE hook = (HANDLE)(UINT_PTR)NtUserSetWinEventHook(first, last, module,
        NULL, callback, process, thread, flags);
    if (!hook) SetLastError(50); /* ERROR_NOT_SUPPORTED */
    return hook;
}

USER32_API BOOL UnhookWinEvent(HANDLE hook)
{
    if (hook && NtUserUnhookWinEvent(hook)) return TRUE;
    SetLastError(6); /* ERROR_INVALID_HANDLE */
    return FALSE;
}

typedef LRESULT (*SV_CBT_PROC)(int, WPARAM, LPARAM);
__declspec(dllimport) DWORD TlsAlloc(void);
__declspec(dllimport) void *TlsGetValue(DWORD);
__declspec(dllimport) BOOL TlsSetValue(DWORD, void *);

enum { SV_WH_GETMESSAGE = 3, SV_WH_CALLWNDPROC, SV_WH_CBT };
static struct { DWORD Slot; int State; } thread_hooks[3];
/* MFC also installs a thread-local WH_MSGFILTER hook (id -1) while creating
 * its main frame. Keep it separate from the three hooks dispatched by the
 * message/window paths below. */
static struct { DWORD Slot; int State; } msgfilter_hook;

static SV_CBT_PROC sv_thread_hook(int type)
{
    if (type < SV_WH_GETMESSAGE || type > SV_WH_CBT) return NULL;
    unsigned index = type - SV_WH_GETMESSAGE;
    return __atomic_load_n(&thread_hooks[index].State, __ATOMIC_ACQUIRE) == 2
        ? (SV_CBT_PROC)TlsGetValue(thread_hooks[index].Slot) : NULL;
}

static SV_CBT_PROC sv_cbt_proc(void)
{
    return sv_thread_hook(SV_WH_CBT);
}

USER32_API BOOL UnhookWindowsHookEx(HANDLE hook)
{
    if (hook && __atomic_load_n(&msgfilter_hook.State, __ATOMIC_ACQUIRE) == 2 &&
        hook == TlsGetValue(msgfilter_hook.Slot))
        return TlsSetValue(msgfilter_hook.Slot, NULL);
    for (int type = SV_WH_GETMESSAGE; hook && type <= SV_WH_CBT; ++type)
        if (hook == (HANDLE)sv_thread_hook(type))
            return TlsSetValue(thread_hooks[type - SV_WH_GETMESSAGE].Slot, NULL);
    SetLastError(6);
    return FALSE;
}
__declspec(dllimport) UINT64 SvNtUserGetAsyncKeyState(int virtual_key);

USER32_API short GetAsyncKeyState(int virtual_key)
{
    return (short)SvNtUserGetAsyncKeyState(virtual_key);
}
USER32_API LRESULT CallNextHookEx(HANDLE hook,int code,WPARAM wparam,LPARAM lparam)
{
    (void)hook;(void)code;(void)wparam;(void)lparam;
    return 0;
}
USER32_API HANDLE SetWindowsHookExW(int hook_id,void *procedure,HINSTANCE module,DWORD thread_id)
{
    (void)module; /* The procedure is called in the installing process. */
    if (hook_id == -1) {
        if (thread_id != GetCurrentThreadId() || !procedure) {
            SetLastError(thread_id != GetCurrentThreadId() ? 50 : 87);
            return NULL;
        }
        if (__sync_bool_compare_and_swap(&msgfilter_hook.State, 0, 1)) {
            DWORD slot = TlsAlloc();
            msgfilter_hook.Slot = slot;
            __atomic_store_n(&msgfilter_hook.State,
                             slot == 0xffffffffu ? 3 : 2, __ATOMIC_RELEASE);
        }
        int state;
        while ((state = __atomic_load_n(&msgfilter_hook.State,
                                        __ATOMIC_ACQUIRE)) == 1)
            __asm__ volatile("pause");
        if (state != 2 || TlsGetValue(msgfilter_hook.Slot) ||
            !TlsSetValue(msgfilter_hook.Slot, procedure)) {
            SetLastError(8);
            return NULL;
        }
        return procedure;
    }
    if (hook_id < SV_WH_GETMESSAGE || hook_id > SV_WH_CBT ||
        thread_id != GetCurrentThreadId()) {
        SetLastError(50);
        return NULL;
    }
    if (!procedure) {
        SetLastError(87);
        return NULL;
    }
    unsigned index = hook_id - SV_WH_GETMESSAGE;
    if (__sync_bool_compare_and_swap(&thread_hooks[index].State, 0, 1)) {
        DWORD slot = TlsAlloc();
        thread_hooks[index].Slot = slot;
        __atomic_store_n(&thread_hooks[index].State, slot == 0xffffffffu ? 3 : 2,
                         __ATOMIC_RELEASE);
    }
    int state;
    while ((state = __atomic_load_n(&thread_hooks[index].State, __ATOMIC_ACQUIRE)) == 1)
        __asm__ volatile("pause");
    if (state != 2 || sv_thread_hook(hook_id) ||
        !TlsSetValue(thread_hooks[index].Slot, procedure)) {
        SetLastError(8);
        return NULL;
    }
    return procedure;
}

USER32_API BOOL IsWinEventHookInstalled(DWORD event)
{
    (void)event;
    /* NtUserSetWinEventHook currently rejects every registration, so no
       event can have an installed hook. Keep this query consistent with it. */
    return FALSE;
}

__declspec(dllimport) UINT64 NtUserSetTimer(HWND window, UINT_PTR id, UINT timeout,
    void (*callback)(HWND, UINT, UINT_PTR, DWORD), UINT tolerance);
__declspec(dllimport) UINT64 NtUserKillTimer(HWND window, UINT_PTR id);

USER32_API UINT_PTR SetTimer(HWND window, UINT_PTR id, UINT timeout,
    void (*callback)(HWND, UINT, UINT_PTR, DWORD))
{
    UINT_PTR timer = NtUserSetTimer(window, id, timeout, callback, 0);
    if (!timer) SetLastError(50); /* ERROR_NOT_SUPPORTED */
    return timer;
}

USER32_API BOOL KillTimer(HWND window, UINT_PTR id)
{
    if (NtUserKillTimer(window, id)) return TRUE;
    SetLastError(87); /* ERROR_INVALID_PARAMETER */
    return FALSE;
}

__declspec(dllimport) UINT64 SvNtUserGetMessagePos(void);

USER32_API DWORD GetMessagePos(void)
{
    return (DWORD)SvNtUserGetMessagePos();
}

/* Carets are currently painted by the EDIT control itself. There is no
 * queue-owned native caret service for applications which manage their own. */
USER32_API BOOL CreateCaret(HWND window, HBITMAP bitmap, int width, int height)
{
    (void)bitmap; (void)window;
    if (width < 0 || height < 0) {
        SetLastError(87);
        return FALSE;
    }
    SetLastError(50);
    return FALSE;
}
USER32_API BOOL DestroyCaret(void)
{ SetLastError(50); return FALSE; }
USER32_API BOOL ShowCaret(HWND window)
{ (void)window; SetLastError(50); return FALSE; }
USER32_API BOOL HideCaret(HWND window)
{ (void)window; SetLastError(50); return FALSE; }
USER32_API BOOL SetCaretPos(int x, int y)
{ (void)x; (void)y; SetLastError(50); return FALSE; }
USER32_API BOOL GetCaretPos(POINT *point)
{ (void)point; SetLastError(50); return FALSE; }

/* Gesture configuration is per HWND. Touch input delivery itself is not
 * implemented yet; retaining the documented configuration still lets apps
 * query their own settings and keeps invalid requests from appearing to work. */
typedef struct { DWORD dwID, dwWant, dwBlock; } SV_GESTURECONFIG;
typedef struct { HWND Window; DWORD Want[8], Block[8]; BOOL Used; } SV_GESTURE_STATE;
static SV_GESTURE_STATE g_sv_gestures[128];

static SV_GESTURE_STATE *sv_gesture_state(HWND hwnd, BOOL create)
{
    SV_GESTURE_STATE *empty = 0;
    for (UINT i=0;i<128;i++) {
        if (g_sv_gestures[i].Used && g_sv_gestures[i].Window == hwnd)
            return &g_sv_gestures[i];
        if (!g_sv_gestures[i].Used && !empty) empty=&g_sv_gestures[i];
    }
    if (create && hwnd && empty) {
        *empty=(SV_GESTURE_STATE){0}; empty->Window=hwnd; empty->Used=TRUE;
        return empty;
    }
    return 0;
}

USER32_API BOOL SetGestureConfig(HWND hwnd, DWORD reserved, UINT count,
                                 SV_GESTURECONFIG *config, UINT cbSize)
{
    if (reserved || !hwnd || (count && !config) ||
        cbSize != sizeof(SV_GESTURECONFIG) || count > 8) {
        SetLastError(87); return FALSE;
    }
    SV_GESTURE_STATE *state=sv_gesture_state(hwnd,TRUE);
    if (!state) { SetLastError(8); return FALSE; }
    for (UINT i=0;i<count;i++) {
        DWORD id=config[i].dwID, valid=0;
        if (id==0) valid=1;
        else if (id==3 || id==5 || id==6 || id==7) valid=1;
        else if (id==4) valid=0x1f;
        else { SetLastError(87); return FALSE; }
        if ((config[i].dwWant|config[i].dwBlock)&~valid ||
            (config[i].dwWant&config[i].dwBlock)) {
            SetLastError(87); return FALSE;
        }
    }
    for (UINT i=0;i<count;i++) {
        DWORD id=config[i].dwID;
        if (!id) { for(UINT j=1;j<8;j++){state->Want[j]=config[i].dwWant;state->Block[j]=config[i].dwBlock;} }
        else {state->Want[id]=config[i].dwWant;state->Block[id]=config[i].dwBlock;}
    }
    return TRUE;
}

typedef struct { HWND Window; DWORD Flags; BOOL Used; } SV_TOUCH_WINDOW;
static SV_TOUCH_WINDOW g_sv_touch_windows[128];

USER32_API BOOL RegisterTouchWindow(HWND hwnd, ULONG flags)
{
    if (!hwnd || (flags & ~3u)) { SetLastError(87); return FALSE; }
    SV_TOUCH_WINDOW *free_slot=0;
    for (UINT i=0;i<128;i++) {
        if (g_sv_touch_windows[i].Used && g_sv_touch_windows[i].Window==hwnd) {
            SetLastError(1419); return FALSE; /* ERROR_ALREADY_REGISTERED */
        }
        if (!g_sv_touch_windows[i].Used && !free_slot) free_slot=&g_sv_touch_windows[i];
    }
    if (!free_slot) { SetLastError(8); return FALSE; }
    free_slot->Window=hwnd; free_slot->Flags=flags; free_slot->Used=TRUE;
    return TRUE;
}

USER32_API BOOL UnregisterTouchWindow(HWND hwnd)
{
    for (UINT i=0;i<128;i++) if (g_sv_touch_windows[i].Used &&
        g_sv_touch_windows[i].Window==hwnd) {
        g_sv_touch_windows[i]=(SV_TOUCH_WINDOW){0}; return TRUE;
    }
    SetLastError(87); return FALSE;
}

USER32_API BOOL IsTouchWindow(HWND hwnd, ULONG *flags)
{
    for (UINT i=0;i<128;i++) if (g_sv_touch_windows[i].Used &&
        g_sv_touch_windows[i].Window==hwnd) {
        if (flags) *flags=g_sv_touch_windows[i].Flags;
        return TRUE;
    }
    if (flags) *flags=0;
    return FALSE;
}

USER32_API BOOL CloseTouchInputHandle(HANDLE input)
{ (void)input; SetLastError(6); return FALSE; }

typedef struct { LONG x, y; HANDLE hSource; DWORD dwID, dwFlags, dwMask;
    DWORD dwTime; ULONG_PTR dwExtraInfo; DWORD cxContact, cyContact;
} SV_TOUCHINPUT;
USER32_API BOOL GetTouchInputInfo(HANDLE input, UINT count,
                                  SV_TOUCHINPUT *contacts, int size)
{
    (void)count; (void)contacts; (void)size; (void)input;
    SetLastError(6); return FALSE;
}

USER32_API BOOL CallMsgFilterW(MSG *message, int code)
{
    if (!message || __atomic_load_n(&msgfilter_hook.State, __ATOMIC_ACQUIRE) != 2)
        return FALSE;
    SV_CBT_PROC hook = (SV_CBT_PROC)TlsGetValue(msgfilter_hook.Slot);
    return hook && hook(code, 0, (LPARAM)message) != 0;
}

USER32_API BOOL GetGestureInfo(HANDLE gesture, void *info)
{
    /* No touch input driver publishes HGESTUREINFO handles yet. */
    SetLastError(gesture && !info ? 87 : 6);
    return FALSE;
}

USER32_API BOOL CloseGestureInfoHandle(HANDLE gesture)
{ (void)gesture; SetLastError(6); return FALSE; }

USER32_API BOOL AttachThreadInput(DWORD from, DWORD to, BOOL attach)
{
    (void)attach;
    /* Queues are still owned by individual kernel threads. */
    SetLastError(!from || !to || from == to ? 87 : 50);
    return FALSE;
}
