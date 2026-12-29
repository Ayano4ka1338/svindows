/*
 * user/w/user32/User32Message.inc - the message loop of user32.dll.
 *
 * Included by User32.c. The kernel owns the queues (kernel/win32k/
 * UserMessages.inc: one posted-message queue per thread, plus the window update
 * regions that turn into WM_PAINT) and runs the window procedure itself through
 * its kernel-to-user callback path (kernel/win32k/UserCallbacks.inc). This file
 * is therefore only the Win32-shaped spelling of those services.
 */

__declspec(dllimport) UINT64 NtUserGetMessage(MSG *message, HWND hwnd,
                                              UINT first, UINT last);
__declspec(dllimport) UINT64 NtUserPeekMessage(MSG *message, HWND hwnd, UINT first,
                                               UINT last, UINT remove);
__declspec(dllimport) UINT64 NtUserTranslateMessage(const MSG *message);
__declspec(dllimport) UINT64 NtUserDispatchMessage(const MSG *message);
__declspec(dllimport) UINT64 NtUserPostMessage(HWND hwnd, UINT message,
                                               WPARAM wparam, LPARAM lparam);
__declspec(dllimport) UINT64 NtUserMessageCall(HWND hwnd, UINT message,
                                               WPARAM wparam, LPARAM lparam,
                                               void *result_info, ULONG type,
                                               ULONG ansi);
__declspec(dllimport) DWORD GetCurrentThreadId(void);
typedef struct { DWORD Thread; UINT Depth; } SV_SEND_STATE;
static SV_SEND_STATE g_sv_send_state[64];
static SV_SEND_STATE *sv_send_state(BOOL create)
{
    DWORD tid=GetCurrentThreadId();SV_SEND_STATE *empty=0;
    for(UINT i=0;i<64;i++){if(g_sv_send_state[i].Thread==tid)return &g_sv_send_state[i];if(!g_sv_send_state[i].Thread&&!empty)empty=&g_sv_send_state[i];}
    if(create&&empty){empty->Thread=tid;return empty;}return 0;
}

USER32_API BOOL SetForegroundWindow(HWND hwnd);

/* Only hardware presses removed from the queue participate in activation.
 * Run WM_MOUSEACTIVATE synchronously so MA_NOACTIVATE and the two EAT
 * results take effect before hooks or the application's message loop. */
static BOOL sv_mouse_activate(MSG *msg)
{
    if (!(msg->lPrivate & 0x20000u)) return TRUE;
    msg->lPrivate &= ~0x20000u;
    HWND root = (HWND)(UINT_PTR)NtUserGetAncestor(msg->hwnd, 2 /* GA_ROOT */);
    if (!root || root == GetForegroundWindow()) return TRUE;
    LRESULT result = SendMessageW(msg->hwnd, WM_MOUSEACTIVATE, (WPARAM)root,
                                  ((LPARAM)msg->message << 16) | 1 /* HTCLIENT */);
    if (result != 3 && result != 4) SetForegroundWindow(root);
    return result != 2 && result != 4;
}

/* The USER message pump ABI supplies unhooked entry points. The hook is
 * shared by the process, but only threads that registered it opt in. */
typedef struct {
    DWORD size;
    BOOL (*message)(MSG *, HWND, UINT, UINT, UINT, BOOL);
    BOOL (*wait)(UINT, DWORD);
    DWORD (*status)(UINT);
    DWORD (*objects)(DWORD, const HANDLE *, DWORD, DWORD, DWORD);
} SV_PUMP;
typedef BOOL (*SV_PUMP_INIT)(BOOL, SV_PUMP *);
__declspec(dllimport) DWORD GetLastError(void);
static DWORD pump_status(UINT flags);
static DWORD pump_objects(DWORD, const HANDLE *, DWORD, DWORD, DWORD);
__declspec(dllimport) UINT64 NtUserWaitMessage(void);

static BOOL pump_message(MSG *msg, HWND hwnd, UINT first, UINT last, UINT flags, BOOL get)
{
    if (get) return (BOOL)(INT64)NtUserGetMessage(msg, hwnd, first, last);
    return NtUserPeekMessage(msg, hwnd, first, last, flags) != 0;
}

static BOOL pump_wait(UINT mask, DWORD timeout)
{
    if (!timeout && mask == 0x4ff) return NtUserWaitMessage() != 0;
    return pump_objects(0, NULL, timeout ? timeout : (DWORD)-1, mask, 0) == 0;
}

static const SV_PUMP default_pump = {
    sizeof(SV_PUMP), pump_message, pump_wait, pump_status, pump_objects
};
static SV_PUMP installed_pump;
static SV_PUMP_INIT pump_init;
static DWORD pump_slot = (DWORD)-1, pump_refs;
static int pump_lock;

static UINT_PTR pump_depth(void)
{
    if (__atomic_load_n(&pump_slot, __ATOMIC_ACQUIRE) == (DWORD)-1) return 0;
    DWORD error = GetLastError();
    UINT_PTR depth = (UINT_PTR)TlsGetValue(pump_slot);
    SetLastError(error);
    return depth;
}

static const SV_PUMP *current_pump(void)
{
    return pump_depth() ? &installed_pump : &default_pump;
}

USER32_API BOOL RegisterMessagePumpHook(SV_PUMP_INIT init)
{
    if (!init) { SetLastError(87); return FALSE; }
    while (__atomic_exchange_n(&pump_lock, 1, __ATOMIC_ACQUIRE)) __asm__("pause");
    BOOL ok = FALSE;
    if (pump_slot == (DWORD)-1)
        __atomic_store_n(&pump_slot, TlsAlloc(), __ATOMIC_RELEASE);
    if (pump_slot == (DWORD)-1 || (pump_refs && pump_init != init)) goto done;
    if (!pump_refs) {
        SV_PUMP table = default_pump;
        if (!init(FALSE, &table)) goto done;
        if (table.size != sizeof(table) || !table.message || !table.wait ||
            !table.status || !table.objects) {
            init(TRUE, NULL);
            SetLastError(87);
            goto done;
        }
        installed_pump = table;
        pump_init = init;
    }
    ok = TlsSetValue(pump_slot, (void *)(pump_depth() + 1));
    if (ok) ++pump_refs;
    else if (!pump_refs) { pump_init = NULL; init(TRUE, NULL); }
done:
    __atomic_store_n(&pump_lock, 0, __ATOMIC_RELEASE);
    return ok;
}

USER32_API BOOL UnregisterMessagePumpHook(void)
{
    UINT_PTR depth = pump_depth();
    if (!depth || !TlsSetValue(pump_slot, (void *)(depth - 1))) return FALSE;
    while (__atomic_exchange_n(&pump_lock, 1, __ATOMIC_ACQUIRE)) __asm__("pause");
    if (!--pump_refs) {
        SV_PUMP_INIT init = pump_init;
        pump_init = NULL;
        init(TRUE, NULL);
    }
    __atomic_store_n(&pump_lock, 0, __ATOMIC_RELEASE);
    return TRUE;
}

USER32_API BOOL GetMessageW(MSG *message, HWND hwnd, UINT first, UINT last)
{
    if (!message)
        return (BOOL)-1;
    /* 1 = a message was stored, 0 = WM_QUIT, -1 = the caller's MSG was not
     * writable (the kernel's only failure). */
    BOOL result;
    do {
        result = current_pump()->message(message, hwnd, first, last, 1, TRUE);
    } while (result > 0 && !sv_mouse_activate(message));
    SV_CBT_PROC hook = sv_thread_hook(SV_WH_GETMESSAGE);
    if (result >= 0 && hook) hook(0, 1 /* PM_REMOVE */, (LPARAM)message);
    return result;
}

USER32_API BOOL PeekMessageW(MSG *message, HWND hwnd, UINT first, UINT last,
                             UINT remove)
{
    if (!message)
        return FALSE;
    /* The kernel applies the HWND/message filters and only removes a matching
     * queued message when PM_REMOVE is set. */
    BOOL result;
    do {
        result = current_pump()->message(message, hwnd, first, last, remove, FALSE);
    } while (result && (remove & 1u) && !sv_mouse_activate(message));
    SV_CBT_PROC hook = sv_thread_hook(SV_WH_GETMESSAGE);
    if (result && hook) hook(0, remove & 1u, (LPARAM)message);
    return result;
}

USER32_API BOOL TranslateMessage(const MSG *message)
{
    return message && NtUserTranslateMessage(message) != 0;
}

__declspec(dllimport) UINT64 SvNtUserSetMinRect(HWND, HWND, const RECT *);

typedef struct {
    HWND listener, window;
    UINT message;
} SV_SHELL_LAYOUT;

static SV_SHELL_LAYOUT sv_pending_layout[128];

/* Query on the hook thread, where the pointer in HSHELL_GETMINRECT is
 * meaningful. The first notification can precede the shell's layout pass. */
static BOOL sv_query_min_rect(SV_SHELL_LAYOUT layout)
{
    struct {
        HWND hwnd;
        union { RECT rc; short legacy[4]; } bounds;
    } info = {0};
    info.hwnd = layout.window;
    SendMessageW(layout.listener, layout.message, 5 /* HSHELL_GETMINRECT */, (LPARAM)&info);
    RECT rc = info.bounds.rc;
    if (!rc.right && !rc.bottom) {
        /* Older shell handlers return four signed 16-bit coordinates. */
        const short *v = info.bounds.legacy;
        rc = (RECT){v[0], v[1], v[2], v[3]};
    }
    return info.hwnd == layout.window && rc.right > rc.left && rc.bottom > rc.top &&
           SvNtUserSetMinRect(layout.listener, layout.window, &rc);
}

static void sv_shell_layout(const MSG *msg)
{
    SV_SHELL_LAYOUT layout = {msg->hwnd, (HWND)msg->lParam, msg->message};
    UINT slot = LOWORD(msg->lParam);
    if (slot >= 128) return;
    sv_pending_layout[slot].listener = NULL;
    if (msg->wParam != 2 && !sv_query_min_rect(layout))
        sv_pending_layout[slot] = layout;
}

static void sv_shell_painted(HWND hwnd)
{
    for (UINT i = 0; i < 128; ++i) {
        SV_SHELL_LAYOUT layout = sv_pending_layout[i];
        if (!layout.listener || (layout.listener != hwnd && !IsChild(layout.listener, hwnd)))
            continue;
        sv_pending_layout[i].listener = NULL;
        if (!sv_query_min_rect(layout)) sv_pending_layout[i] = layout;
    }
}

USER32_API LRESULT DispatchMessageW(const MSG *message)
{
    if (!message)
        return 0;
    /* The kernel arms a kernel-to-user callback that runs the window procedure
     * and redirects this syscall's return to the procedure's LRESULT. Invalid targets or an exhausted callback stack return 0. */
    LRESULT result = (LRESULT)NtUserDispatchMessage(message);
    if ((message->lPrivate & 0x40000u) && message->message >= 0xc000)
        sv_shell_layout(message);
    else if (message->message == WM_PAINT)
        sv_shell_painted(message->hwnd);
    return result;
}

USER32_API BOOL PostMessageW(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    /* A posted message goes to the window owner thread's queue; hwnd == NULL is
     * the thread-message form, delivered to the posting thread's own queue. */
    return NtUserPostMessage(hwnd, message, wparam, lparam) != 0;
}

USER32_API LRESULT SendMessageW(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (!hwnd)
        return 0;
    SV_CBT_PROC hook = sv_thread_hook(SV_WH_CALLWNDPROC);
    if (hook && NtUserQueryWindow(hwnd, 0) == GetCurrentThreadId()) {
        struct { LPARAM lparam; WPARAM wparam; UINT message; HWND hwnd; } call =
            {lparam, wparam, message, hwnd};
        hook(0, 1, (LPARAM)&call);
    }
    /* NtUserMessageCall runs the target window procedure through the same
     * callback path and returns its result to this caller. Nested calls use an independent callback frame up to the kernel nesting limit. */
    SV_SEND_STATE *send_state=sv_send_state(TRUE);if(send_state)send_state->Depth++;
    LRESULT result=(LRESULT)NtUserMessageCall(hwnd,message,wparam,lparam,NULL,0,0);
    if(send_state&&send_state->Depth)send_state->Depth--;
    return result;
}

USER32_API BOOL InSendMessage(void)
{ SV_SEND_STATE *s=sv_send_state(FALSE);return s&&s->Depth!=0; }
USER32_API DWORD InSendMessageEx(void *reserved)
{ (void)reserved;SV_SEND_STATE *s=sv_send_state(FALSE);return s&&s->Depth?1u:0u; }

USER32_API void PostQuitMessage(int exit_code)
{
    /* WM_QUIT is a thread message: posted with hwnd == NULL, the kernel queues
     * it on the calling thread, which is what lets this work from inside a
     * window procedure without naming the thread. GetMessageW returns 0 for it. */
    NtUserPostMessage(NULL, WM_QUIT, (WPARAM)(INT_PTR)exit_code, 0);
}

USER32_API LRESULT CallWindowProcW(WNDPROC proc, HWND hwnd, UINT message,
                                   WPARAM wparam, LPARAM lparam)
{
    return proc ? proc(hwnd, message, wparam, lparam) : 0;
}

USER32_API BOOL ClientToScreen(HWND hwnd, POINT *point);
USER32_API LONG GetWindowLongW(HWND hwnd, int index);

__declspec(dllimport) UINT64 SvNtUserWindowIcon(HWND, WPARAM, HICON, BOOL);

USER32_API LRESULT DefWindowProcW(HWND hwnd, UINT message, WPARAM wparam,
                                  LPARAM lparam)
{
    if (message == 0x007f /* WM_GETICON */)
        return SvNtUserWindowIcon(hwnd, wparam, NULL, FALSE);
    if (message == 0x0080 /* WM_SETICON */ && wparam <= 1) {
        publish_class_icon((HICON)lparam);
        return SvNtUserWindowIcon(hwnd, wparam, (HICON)lparam, TRUE);
    }
    /* Wine's DefWindowProc forwards WM_MOUSEACTIVATE from a child to its
     * parent before applying the standard MA_ACTIVATE result. Ribbon hosts
     * use this path to activate their owning frame on the first click. */
    if (message == WM_MOUSEACTIVATE &&
        (GetWindowLongW(hwnd, -16 /* GWL_STYLE */) & WS_CHILD)) {
        HWND parent = GetParent(hwnd);
        if (parent) {
            LRESULT result = SendMessageW(parent, message, wparam, lparam);
            if (result) return result;
        }
    }
    if(message==WM_SYSCOMMAND&&((wparam&0xfff0)==0xf090||(wparam&0xfff0)==0xf100)&&sv_user_menu_command(hwnd,wparam,lparam))return 0;
    /* As in Wine's DefWindowProc, the default right-button release produces
     * a context-menu message in screen coordinates. Child windows forward
     * unhandled context menus to their parent. */
    if (message == WM_RBUTTONUP) {
        POINT pt = {(short)LOWORD(lparam), (short)HIWORD(lparam)};
        if (ClientToScreen(hwnd, &pt))
            SendMessageW(hwnd, 0x007b /* WM_CONTEXTMENU */, (WPARAM)hwnd,
                         (LPARAM)((WORD)pt.x | ((DWORD)(WORD)pt.y << 16)));
        return 0;
    }
    if (message == 0x007b /* WM_CONTEXTMENU */ &&
        (GetWindowLongW(hwnd, -16 /* GWL_STYLE */) & WS_CHILD)) {
        HWND parent = GetParent(hwnd);
        return parent ? SendMessageW(parent, message, (WPARAM)hwnd, lparam) : 0;
    }
    if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) &&
        wparam == 0x79 /* VK_F10 */ && GetKeyState(VK_SHIFT) < 0) {
        return SendMessageW(hwnd, 0x007b /* WM_CONTEXTMENU */, (WPARAM)hwnd, -1);
    }
    if (message == WM_CLOSE) { DestroyWindow(hwnd); return 0; }
    if (message == WM_SYSCOMMAND) {
        switch (wparam & 0xfff0) {
        case SC_CLOSE: return SendMessageW(hwnd, WM_CLOSE, 0, 0);
        case 0xf020: ShowWindow(hwnd, SW_MINIMIZE); return 0;
        case 0xf030: ShowWindow(hwnd, SW_SHOWMAXIMIZED); return 0;
        case 0xf120: ShowWindow(hwnd, SW_RESTORE); return 0;
        }
    }
    if (message == WM_ERASEBKGND) {
        HDC dc = (HDC)wparam;
        UINT_PTR brush_value = (UINT_PTR)GetClassLongPtrW(hwnd, GCLP_HBRBACKGROUND);
        HBRUSH brush = (HBRUSH)brush_value;
        BOOL temporary = FALSE;
        /* WNDCLASS permits COLOR_* + 1 as a system-color brush sentinel. */
        if (brush_value > 0 && brush_value <= 31) {
            brush = CreateSolidBrush(GetSysColor((int)brush_value - 1));
            temporary = TRUE;
        }
        RECT client;
        if (!brush || !GetClientRect(hwnd, &client)) {
            if (temporary) DeleteObject(brush);
            return 0;
        }
        HGDIOBJ old = SelectObject(dc, brush);
        BOOL filled = PatBlt(dc, 0, 0, client.right, client.bottom, PATCOPY);
        if (old) SelectObject(dc, old);
        if (temporary) DeleteObject(brush);
        return filled ? 1 : 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        if (BeginPaint(hwnd, &paint)) EndPaint(hwnd, &paint);
        return 0;
    }
    if (message == WM_SETTEXT) return NtUserSetWindowText(hwnd, (const WCHAR *)lparam);
    if (message == WM_GETTEXT) return NtUserGetWindowText(hwnd, (WCHAR *)lparam, (ULONG)wparam);
    if (message == WM_GETTEXTLENGTH) {
        WCHAR title[128];
        return NtUserGetWindowText(hwnd, title, 128);
    }
    return NtdllDefWindowProc_W(hwnd, message, wparam, lparam);
}

USER32_API LRESULT DefWindowProcA(HWND hwnd, UINT message, WPARAM wparam,
                                  LPARAM lparam)
{
    return NtdllDefWindowProc_A(hwnd, message, wparam, lparam);
}

USER32_API int MessageBoxW(HWND hwnd, const WCHAR *text, const WCHAR *caption,
                           UINT type)
{
    /*
     * MessageBox requires a user-mode dialog, controls and a modal loop.
     * The dialog manager is not implemented yet.
     *
     * 0 is the documented MessageBox failure result and is distinguishable from
     * every real button id (IDOK is 1), so a caller that checks for IDOK sees
     * that no dialog appeared instead of a fabricated answer.
     */
    (void)hwnd;
    (void)text;
    (void)caption;
    (void)type;
    return 0;
}

USER32_API int MessageBoxA(HWND hwnd, const char *text, const char *caption,
                           UINT type)
{
    WCHAR wt[512], wc[256];
    unsigned i=0;
    if(text){for(;i<511&&text[i];++i)wt[i]=(unsigned char)text[i];}wt[i]=0;
    i=0;
    if(caption){for(;i<255&&caption[i];++i)wc[i]=(unsigned char)caption[i];}wc[i]=0;
    return MessageBoxW(hwnd,text?wt:0,caption?wc:0,type);
}

USER32_API BOOL WaitMessage(void)
{
    return current_pump()->wait(0x4ff, 0);
}

USER32_API BOOL GetMessageA(MSG *message, HWND hwnd, UINT first, UINT last)
{
    BOOL status = GetMessageW(message, hwnd, first, last);
    if (status > 0 && (message->message == 0x102 || message->message == 0x106) &&
        message->wParam > 255) message->wParam = '?';
    return status;
}
USER32_API LRESULT DispatchMessageA(const MSG *message)
{ return DispatchMessageW(message); }
USER32_API LRESULT CallWindowProcA(WNDPROC proc, HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
{ return CallWindowProcW(proc, hwnd, message, wp, lp); }
