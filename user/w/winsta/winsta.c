/* Svindows currently has one interactive session. A window property ties
 * the subscription to the HWND lifetime, including implicit destruction. */
typedef unsigned long DWORD;
typedef unsigned short WCHAR;
__declspec(dllimport) void SetLastError(DWORD);
__declspec(dllimport) DWORD GetCurrentProcessId(void);
__declspec(dllimport) DWORD GetWindowThreadProcessId(void *, DWORD *);
__declspec(dllimport) int SetPropW(void *, const WCHAR *, void *);
__declspec(dllimport) void *GetPropW(void *, const WCHAR *);
__declspec(dllimport) void *RemovePropW(void *, const WCHAR *);
static const WCHAR subscription[] = L"Svindows.WinStation.SessionNotification";

static int fail(DWORD error)
{
    SetLastError(error);
    return 0;
}

static int local_window(void *server, void *hwnd)
{
    DWORD pid = 0;
    if (server) return fail(6);
    if (!hwnd || !GetWindowThreadProcessId(hwnd, &pid)) return fail(1400);
    if (pid != GetCurrentProcessId()) return fail(5);
    return 1;
}

__declspec(dllexport) int WinStationRegisterConsoleNotification(void *server, void *hwnd,
                                                               DWORD scope)
{
    if (!local_window(server, hwnd)) return 0;
    if (scope > 1) return fail(87);
    if (GetPropW(hwnd, subscription)) return 1;
    return SetPropW(hwnd, subscription, scope ? (void *)2 : (void *)1);
}

__declspec(dllexport) int WinStationUnRegisterConsoleNotification(void *server, void *hwnd)
{
    if (!local_window(server, hwnd)) return 0;
    if (!RemovePropW(hwnd, subscription)) return fail(1168);
    return 1;
}

__declspec(dllexport) unsigned char WinStationSetInformationW(void *server, DWORD session,
    DWORD info, void *buffer, DWORD bytes)
{
    if (server) return fail(6);
    if (session != 0 && session != 0xffffffffu) return fail(7022);
    if (bytes && !buffer) return fail(87);
    /* WinStationNtSecurity requests the secure attention screen. There is
     * no secure logon desktop in the single-session server. */
    if (info == 13 && (session != 0xffffffffu || bytes)) return fail(87);
    return fail(50);
}
