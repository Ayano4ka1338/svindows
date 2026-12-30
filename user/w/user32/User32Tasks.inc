/* Window actions and queue waits used by desktop management clients. */
__declspec(dllimport) HANDLE OpenProcess(DWORD access, BOOL inherit, DWORD pid);
__declspec(dllimport) BOOL TerminateProcess(HANDLE process, UINT code);
__declspec(dllimport) BOOL CloseHandle(HANDLE handle);
__declspec(dllimport) DWORD GetLastError(void);
__declspec(dllimport) DWORD WaitForMultipleObjects(DWORD count,
    const HANDLE *handles, BOOL all, DWORD timeout);
__declspec(dllimport) DWORD WaitForMultipleObjectsEx(DWORD count,
    const HANDLE *handles, BOOL all, DWORD timeout, BOOL alertable);
__declspec(dllimport) void Sleep(DWORD milliseconds);
__declspec(dllimport) UINT64 NtUserCallOneParam(UINT64 value, UINT64 routine);
__declspec(dllimport) UINT64 NtUserGetProcessWindowStation(void);
__declspec(dllimport) UINT64 NtUserOpenDesktop(const WCHAR *, DWORD, BOOL, DWORD);
__declspec(dllimport) UINT64 NtUserGetCaretBlinkTime(void);
__declspec(dllimport) UINT64 SvNtUserSetShellHookWindow(HWND, BOOL);
__declspec(dllimport) UINT64 SvNtUserFlashTaskbar(HWND);
__declspec(dllimport) UINT64 SvNtUserLastInputTime(void);
__declspec(dllimport) UINT64 NtUserCloseDesktop(HANDLE);
__declspec(dllimport) UINT64 NtUserGetObjectInformation(HANDLE, int, void *, DWORD, DWORD *);

USER32_API BOOL DwmStartRedirection(DWORD flags)
{
    if (flags & ~1u) { SetLastError(87); return FALSE; }
    if (SvNtUserRedirection(1)) return TRUE;
    SetLastError(5);
    return FALSE;
}
USER32_API BOOL DwmStopRedirection(void)
{
    if (SvNtUserRedirection(2)) return TRUE;
    SetLastError(5);
    return FALSE;
}

__declspec(dllimport) UINT64 SvNtUserSessionPort(HANDLE, HANDLE, DWORD);
__declspec(dllimport) HANDLE CreateEventW(void *,BOOL,BOOL,const WCHAR *);
__declspec(dllimport) HANDLE OpenSCManagerW(const WCHAR *,const WCHAR *,DWORD);
__declspec(dllimport) HANDLE OpenServiceW(HANDLE,const WCHAR *,DWORD);
__declspec(dllimport) BOOL StartServiceW(HANDLE,DWORD,const WCHAR *const *);
__declspec(dllimport) BOOL CloseServiceHandle(HANDLE);

/* A directly launched compositor connects to the service immediately after
 * registering. Synchronize on the listener, not on completion of that LPC
 * handshake. A disabled service must not prevent custom session owners. */
static void ensure_session_listener(void)
{
    HANDLE ready = CreateEventW(NULL,TRUE,FALSE,L"UxSmsListenerReady");
    if (!ready) return;
    if (WaitForMultipleObjects(1,&ready,FALSE,0) == 258) {
        HANDLE manager = OpenSCManagerW(NULL,NULL,1);
        if (manager) {
            HANDLE service = OpenServiceW(manager,L"UxSms",0x10);
            if (service) {
                if (StartServiceW(service,0,NULL) || GetLastError() == 1056)
                    WaitForMultipleObjects(1,&ready,FALSE,5000);
                CloseServiceHandle(service);
            }
            CloseServiceHandle(manager);
        }
    }
    CloseHandle(ready);
}

USER32_API BOOL RegisterSessionPort(HANDLE port, HANDLE event)
{
    if (!SvNtUserSessionPort(port, event, TRUE)) return FALSE;
    ensure_session_listener();
    return TRUE;
}
USER32_API BOOL UnregisterSessionPort(void)
{ return SvNtUserSessionPort(NULL, NULL, FALSE) != 0; }

USER32_API HANDLE GetProcessWindowStation(void)
{ return (HANDLE)(UINT_PTR)NtUserGetProcessWindowStation(); }
USER32_API HANDLE OpenDesktopW(const WCHAR *name, DWORD flags, BOOL inherit, DWORD access)
{ return (HANDLE)(UINT_PTR)NtUserOpenDesktop(name, flags, inherit, access); }
USER32_API HANDLE OpenInputDesktop(DWORD flags, BOOL inherit, DWORD access)
{
    /* WinSta0 has one desktop, which always receives input. */
    return OpenDesktopW(L"Default", flags, inherit, access);
}
__declspec(dllimport) UINT64 SvNtUserCheckThreadDesktop(DWORD);
USER32_API BOOL CheckDesktopByThreadId(DWORD tid)
{ return SvNtUserCheckThreadDesktop(tid) != 0; }

USER32_API HANDLE OpenThreadDesktop(DWORD tid, DWORD flags, BOOL inherit, DWORD access)
{
    if (!CheckDesktopByThreadId(tid)) return NULL;
    return OpenDesktopW(L"Default", flags, inherit, access);
}

USER32_API BOOL CloseDesktop(HANDLE desktop)
{ return NtUserCloseDesktop(desktop) != 0; }

USER32_API UINT GetCaretBlinkTime(void)
{
    return (UINT)NtUserGetCaretBlinkTime();
}

USER32_API BOOL RegisterShellHookWindow(HWND window)
{
    return SvNtUserSetShellHookWindow(window, TRUE) != 0;
}

USER32_API BOOL DeregisterShellHookWindow(HWND window)
{
    return SvNtUserSetShellHookWindow(window, FALSE) != 0;
}

typedef struct {
    UINT Size;
    HWND Window;
    DWORD Flags;
    UINT Count;
    DWORD Timeout;
} SV_FLASHWINFO;

typedef struct {
    UINT Size;
    DWORD Time;
} SV_LASTINPUTINFO;

USER32_API BOOL GetLastInputInfo(SV_LASTINPUTINFO *info)
{
    if (!info || info->Size != sizeof(*info)) {
        SetLastError(87);
        return FALSE;
    }
    info->Time = (DWORD)SvNtUserLastInputTime();
    return TRUE;
}

USER32_API BOOL FlashWindowEx(const SV_FLASHWINFO *info)
{
    if (!info || info->Size != sizeof(*info) || (info->Flags & ~0x0fu)) {
        SetLastError(87);
        return FALSE;
    }
    if (!IsWindow(info->Window)) {
        SetLastError(1400);
        return FALSE;
    }
    /* A taskbar notification requests attention from the shell. Caption
       drawing and timed repetitions are not handled by this API yet. */
    if (info->Flags & 2u) SvNtUserFlashTaskbar(info->Window);
    return GetForegroundWindow() == info->Window;
}
USER32_API BOOL GetUserObjectInformationW(HANDLE object, int index, void *info,
    DWORD bytes, DWORD *needed)
{ return NtUserGetObjectInformation(object, index, info, bytes, needed) != 0; }
USER32_API BOOL EnumDesktopsW(HANDLE station,
    BOOL (*callback)(WCHAR *, LONG_PTR), LONG_PTR data)
{
    WCHAR type[16];
    if (!callback) { SetLastError(87); return FALSE; }
    if (!station) station = GetProcessWindowStation();
    if (!GetUserObjectInformationW(station, 3, type, sizeof(type), NULL) ||
        !sv_user_wide_equal(type, L"WindowStation")) {
        SetLastError(6); return FALSE;
    }
    WCHAR name[] = L"Default";
    return callback(name, data);
}

USER32_API BOOL EndTask(HWND window, BOOL shutdown, BOOL force)
{
    (void)shutdown; /* Reserved by the Win32 contract. */
    DWORD pid;
    if (!GetWindowThreadProcessId(window, &pid)) return FALSE;
    if (!force) return PostMessageW(window, WM_CLOSE, 0, 0);
    HANDLE process = OpenProcess(1, FALSE, pid); /* PROCESS_TERMINATE */
    if (!process) return FALSE;
    BOOL result = TerminateProcess(process, 0);
    DWORD error = GetLastError();
    CloseHandle(process);
    SetLastError(error);
    return result;
}

USER32_API BOOL AllowSetForegroundWindow(DWORD pid)
{
    /* This single interactive session has no foreground lock. */
    if (pid == (DWORD)-1) return TRUE;
    HANDLE process = OpenProcess(0x1000, FALSE, pid);
    if (!process) return FALSE;
    CloseHandle(process);
    return TRUE;
}

USER32_API BOOL LockSetForegroundWindow(UINT command)
{
    if (command != 1 /* LSFW_LOCK */ && command != 2 /* LSFW_UNLOCK */) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return FALSE;
    }

    /* As in Wine, acknowledge requests while foreground locking is absent. */
    return TRUE;
}

USER32_API BOOL ShutdownBlockReasonCreate(HWND window, const WCHAR *reason)
{
    DWORD thread = GetWindowThreadProcessId(window, NULL);
    if (!thread) {
        SetLastError(1400); /* ERROR_INVALID_WINDOW_HANDLE */
        return FALSE;
    }
    if (thread != GetCurrentThreadId()) {
        SetLastError(5); /* ERROR_ACCESS_DENIED */
        return FALSE;
    }
    if (!reason) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return FALSE;
    }
    SetLastError(50); /* No session shutdown coordinator. */
    return FALSE;
}

USER32_API BOOL ExitWindowsEx(UINT flags, DWORD reason)
{
    (void)flags;
    (void)reason;
    SetLastError(50); /* No session shutdown coordinator. */
    return FALSE;
}

USER32_API BOOL LockWorkStation(void)
{
    SetLastError(50); /* No workstation lock service. */
    return FALSE;
}

USER32_API BOOL ShowWindowAsync(HWND window, int command)
{
    if (!IsWindow(window)) { SetLastError(1400); return FALSE; }
    if (GetWindowThreadProcessId(window, NULL) == GetCurrentThreadId()) {
        ShowWindow(window, command);
        return TRUE;
    }
    /* Restore/minimize/maximize are already routed to the owner queue. */
    UINT action = command == SW_RESTORE || command == SW_SHOW ? 0xf120 :
                  command == SW_MINIMIZE ? 0xf020 :
                  command == 3 /* SW_MAXIMIZE */ ? 0xf030 : 0;
    if (action) return PostMessageW(window, WM_SYSCOMMAND, action, 0);
    SetLastError(50);
    return FALSE;
}

USER32_API BOOL SendMessageCallbackW(HWND window, UINT message, WPARAM wparam,
                                    LPARAM lparam,
                                    void (*callback)(HWND, UINT, ULONG_PTR, LRESULT),
                                    ULONG_PTR data)
{
    DWORD thread = GetWindowThreadProcessId(window, NULL);
    if (!thread) {
        SetLastError(1400); /* ERROR_INVALID_WINDOW_HANDLE */
        return FALSE;
    }
    if (thread != GetCurrentThreadId()) {
        /* The owner queue has no mechanism to return a completion. */
        SetLastError(50); /* ERROR_NOT_SUPPORTED */
        return FALSE;
    }
    LRESULT result = SendMessageW(window, message, wparam, lparam);
    if (callback) callback(window, message, data, result);
    return TRUE;
}

USER32_API BOOL SendNotifyMessageW(HWND window, UINT message, WPARAM wparam,
                                  LPARAM lparam)
{
    return SendMessageCallbackW(window, message, wparam, lparam, NULL, 0);
}

USER32_API BOOL OpenIcon(HWND window)
{
    if (!IsWindow(window)) { SetLastError(1400); return FALSE; }
    return !IsIconic(window) || ShowWindowAsync(window, SW_RESTORE);
}

USER32_API void SwitchToThisWindow(HWND window, BOOL alt_tab)
{
    (void)alt_tab;
    if (!IsWindow(window)) { SetLastError(1400); return; }
    if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
    SetForegroundWindow(window);
}

__declspec(dllimport) UINT64 SvNtUserGetShellWindow(void);
USER32_API HWND GetShellWindow(void)
{ return (HWND)(UINT_PTR)SvNtUserGetShellWindow(); }
__declspec(dllimport) UINT64 SvNtUserSetShellWindow(HWND);
USER32_API BOOL SetShellWindow(HWND window)
{ return SvNtUserSetShellWindow(window) != 0; }
__declspec(dllimport) UINT64 SvNtUserWindowRelation(HWND, UINT_PTR, UINT);
USER32_API HWND GhostWindowFromHungWindow(HWND window)
{ return (HWND)SvNtUserWindowRelation(window, 0, 0); }
USER32_API HWND HungWindowFromGhostWindow(HWND window)
{ return (HWND)SvNtUserWindowRelation(window, 0, 1); }
USER32_API BOOL RegisterGhostWindow(HWND hung, HWND ghost)
{ return SvNtUserWindowRelation(hung, (UINT_PTR)ghost, 2) != 0; }
USER32_API BOOL RegisterFrostWindow(HWND window, HWND frost)
{ return SvNtUserWindowRelation(window, (UINT_PTR)frost, 3) != 0; }
USER32_API BOOL RegisterErrorReportingDialog(HWND window, DWORD flags)
{ return SvNtUserWindowRelation(window, flags, 4) != 0; }
USER32_API HICON InternalGetWindowIcon(HWND window, UINT type)
{ return (HICON)SvNtUserWindowIcon(window, type, NULL, FALSE); }

USER32_API HANDLE MonitorFromPoint(POINT point, DWORD flags)
{
    BOOL inside = point.x >= 0 && point.y >= 0 &&
        point.x < GetSystemMetrics(0) && point.y < GetSystemMetrics(1);
    return inside || (flags & 3) ? (HANDLE)1 : NULL;
}

USER32_API HBRUSH GetSysColorBrush(int index)
{
    static HBRUSH brushes[SV_SYSCOLOR_COUNT];
    if (index < 0 || index >= SV_SYSCOLOR_COUNT) return NULL;
    if (!brushes[index]) brushes[index] = CreateSolidBrush(GetSysColor(index));
    return brushes[index];
}

USER32_API BOOL DrawEdge(HDC dc,LPRECT rect,UINT edge,UINT flags)
{
    if(!dc||!rect||rect->left>=rect->right||rect->top>=rect->bottom)return FALSE;
    const UINT left=1,top=2,right=4,bottom=8,middle=0x800,adjust=0x2000;
    HBRUSH hi=GetSysColorBrush(COLOR_3DHIGHLIGHT),lo=GetSysColorBrush(COLOR_3DSHADOW);
    if(edge==0xA||edge==0x6){HBRUSH t=hi;hi=lo;lo=t;}
    if(flags&middle){RECT fill=*rect;if(!FillRect(dc,&fill,GetSysColorBrush(COLOR_3DFACE)))return FALSE;}
    int width=(flags&0x1000)?1:2;RECT r=*rect;
    if(flags&left){RECT q={r.left,r.top,r.left+width,r.bottom};if(!FillRect(dc,&q,hi))return FALSE;}
    if(flags&top){RECT q={r.left,r.top,r.right,r.top+width};if(!FillRect(dc,&q,hi))return FALSE;}
    if(flags&right){RECT q={r.right-width,r.top,r.right,r.bottom};if(!FillRect(dc,&q,lo))return FALSE;}
    if(flags&bottom){RECT q={r.left,r.bottom-width,r.right,r.bottom};if(!FillRect(dc,&q,lo))return FALSE;}
    if(flags&adjust){if(flags&left)rect->left+=width;if(flags&top)rect->top+=width;if(flags&right)rect->right-=width;if(flags&bottom)rect->bottom-=width;}
    return TRUE;
}

USER32_API DWORD MsgWaitForMultipleObjects(DWORD count, const HANDLE *handles,
    BOOL all, DWORD timeout, DWORD mask)
{
    if (count > 63 || (count && !handles)) {
        SetLastError(87); return (DWORD)-1;
    }
    HANDLE wait[64];
    for (DWORD i = 0; i < count; ++i) wait[i] = handles[i];
    if (mask) {
        HANDLE input = (HANDLE)(UINT_PTR)NtUserCallOneParam(mask, 0x32);
        if (!input) { SetLastError(8); return (DWORD)-1; }
        wait[count++] = input;
    }
    if (!count) { Sleep(timeout); return 258; }
    return WaitForMultipleObjects(count, wait, all, timeout);
}

USER32_API DWORD MsgWaitForMultipleObjectsEx(DWORD count, const HANDLE *handles,
    DWORD timeout, DWORD mask, DWORD flags)
{
    return current_pump()->objects(count, handles, timeout, mask, flags);
}

static DWORD pump_objects(DWORD count, const HANDLE *handles,
    DWORD timeout, DWORD mask, DWORD flags)
{
    if (count > 63 || (count && !handles) || (flags & ~7u)) {
        SetLastError(87); return (DWORD)-1;
    }
    HANDLE wait[64];
    for (DWORD i=0;i<count;i++) wait[i]=handles[i];
    BOOL has_input=(mask!=0);
    if (has_input) {
        HANDLE input=(HANDLE)(UINT_PTR)NtUserCallOneParam(mask,0x32);
        if (!input) { SetLastError(8); return (DWORD)-1; }
        wait[count++]=input;
    }
    DWORD result;
    if (!count) { Sleep(timeout); result=258; }
    else result=WaitForMultipleObjectsEx(count,wait,(flags&1)!=0,timeout,(flags&2)!=0);
    if (has_input && result==0x80+count-1) return 0xC0+count-1;
    return result;
}

USER32_API WORD TileWindows(HWND parent, UINT flags, const RECT *rect,
    UINT count, const HWND *windows)
{
    (void)parent; (void)flags; (void)rect; (void)count; (void)windows;
    SetLastError(50); return 0; /* Cross-process layout is not implemented. */
}
USER32_API WORD CascadeWindows(HWND parent, UINT flags, const RECT *rect,
    UINT count, const HWND *windows)
{
    return TileWindows(parent, flags, rect, count, windows);
}
