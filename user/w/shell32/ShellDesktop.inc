/* Explorer owns the tray. Shell32 hosts the desktop window and its queue. */
typedef struct SHELL_DESKTOP_TRAY SHELL_DESKTOP_TRAY;
struct SHELL_DESKTOP_TRAY {
    const struct {
        HRESULT (*Query)(SHELL_DESKTOP_TRAY *, const SHELL_GUID *, void **);
        DWORD (*AddRef)(SHELL_DESKTOP_TRAY *);
        DWORD (*Release)(SHELL_DESKTOP_TRAY *);
        DWORD (*GetState)(SHELL_DESKTOP_TRAY *);
        HRESULT (*GetTrayWindow)(SHELL_DESKTOP_TRAY *, HWND *);
        HRESULT (*RegisterDesktopWindow)(SHELL_DESKTOP_TRAY *, HWND);
    } *Methods;
};

__declspec(dllimport) DWORD GetCurrentThreadId(void);
__declspec(dllimport) DWORD GetWindowThreadProcessId(HWND, DWORD *);
__declspec(dllimport) HWND GetShellWindow(void);
__declspec(dllimport) BOOL SetShellWindow(HWND);
__declspec(dllimport) HWND GetDesktopWindow(void);
__declspec(dllimport) LONG_PTR GetWindowLongPtrW(HWND, int);
__declspec(dllimport) LONG_PTR SetWindowLongPtrW(HWND, int, LONG_PTR);
__declspec(dllimport) BOOL FillRect(HDC, const RECT *, HBRUSH);
__declspec(dllimport) HBRUSH GetSysColorBrush(int);

__declspec(dllimport) HANDLE OpenEventW(DWORD, BOOL, const WCHAR *);
__declspec(dllimport) HANDLE OpenSCManagerW(const WCHAR *, const WCHAR *, DWORD);
__declspec(dllimport) HANDLE OpenServiceW(HANDLE, const WCHAR *, DWORD);
__declspec(dllimport) BOOL StartServiceW(HANDLE, DWORD, const WCHAR *const *);
__declspec(dllimport) BOOL CloseServiceHandle(HANDLE);

/* The shell owns the interactive desktop lifetime. Service startup is
 * asynchronous and optional on images without the composition runtime. */
static void start_desktop_manager(void)
{
    /* Direct session startup may have already activated the host in
     * another process. SCM handle tables are local to each caller. */
    HANDLE listener = OpenEventW(0x100000, FALSE, L"UxSmsListenerReady");
    if (listener) {
        CloseHandle(listener);
        return;
    }
    HANDLE manager = OpenSCManagerW(NULL, NULL, 1 /* SC_MANAGER_CONNECT */);
    if (!manager) return;
    HANDLE service = OpenServiceW(manager, L"UxSms", 0x10 /* SERVICE_START */);
    if (service) {
        StartServiceW(service, 0, NULL);
        CloseServiceHandle(service);
    }
    CloseServiceHandle(manager);
}

static HWND desktop_create_view(HWND parent);
static const WCHAR shell_desktop_class[] = L"Progman";

static LRESULT shell_desktop_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        if (dc) {
            FillRect(dc, &paint.rcPaint, GetSysColorBrush(1 /* COLOR_BACKGROUND */));
            EndPaint(window, &paint);
        }
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY:
        if (GetWindowLongPtrW(window, 0)) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

HANDLE SHCreateDesktop(SHELL_DESKTOP_TRAY *tray)
{
    if (!tray) {
        SetLastError(87);
        return NULL;
    }
    if (GetShellWindow()) {
        SetLastError(183);
        return NULL;
    }

    RECT screen;
    if (!GetWindowRect(GetDesktopWindow(), &screen)) return NULL;
    WNDCLASSEXW desktop;
    unsigned char *raw = (unsigned char *)&desktop;
    for (unsigned i = 0; i < sizeof(desktop); ++i) raw[i] = 0;
    desktop.cbSize = sizeof(desktop);
    desktop.lpfnWndProc = shell_desktop_proc;
    desktop.cbWndExtra = sizeof(LONG_PTR);
    desktop.hInstance = GetModuleHandleW(L"shell32.dll");
    desktop.lpszClassName = shell_desktop_class;
    if (!RegisterClassExW(&desktop)) return NULL;

    HWND window = CreateWindowExW(0x80 /* WS_EX_TOOLWINDOW */,
        shell_desktop_class, L"Program Manager", WS_POPUP | WS_CLIPCHILDREN,
        screen.left, screen.top, screen.right - screen.left, screen.bottom - screen.top,
        NULL, NULL, desktop.hInstance, NULL);
    if (!window) return NULL;
    if (!SetShellWindow(window)) {
        DestroyWindow(window);
        SetLastError(183);
        return NULL;
    }
    HRESULT status = tray->Methods->RegisterDesktopWindow(tray, window);
    if (status < 0 || !IsWindow(window)) {
        if (IsWindow(window)) DestroyWindow(window);
        SetLastError(31);
        return NULL;
    }
    if (!desktop_create_view(window)) {
        DestroyWindow(window);
        return NULL;
    }
    start_desktop_manager();
    ShowWindow(window, SW_SHOWNOACTIVATE);
    SetWindowPos(window, (HWND)1, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    InvalidateRect(window, NULL, FALSE);
    return window;
}

BOOL SHDesktopMessageLoop(HANDLE desktop)
{
    HWND window = (HWND)desktop;
    if (!window || window != GetShellWindow()) {
        SetLastError(87);
        return FALSE;
    }
    if (GetWindowThreadProcessId(window, NULL) != GetCurrentThreadId()) {
        SetLastError(5);
        return FALSE;
    }
    SetWindowLongPtrW(window, 0, 1);
    MSG message;
    int status;
    while ((status = GetMessageW(&message, NULL, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (IsWindow(window)) {
        SetWindowLongPtrW(window, 0, 0);
        DestroyWindow(window);
    }
    return status == 0;
}

__declspec(dllimport) DWORD GetCurrentProcessId(void);
__declspec(dllimport) BOOL ProcessIdToSessionId(DWORD, DWORD *);
__declspec(dllimport) LONG RegCreateKeyExW(HANDLE, const WCHAR *, DWORD, WCHAR *,
    DWORD, DWORD, void *, HANDLE *, DWORD *);

HRESULT SHCreateSessionKey(DWORD access, HANDLE *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!access) return (HRESULT)0x80070057u;
    DWORD session;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
        DWORD error = GetLastError();
        return error ? (HRESULT)(0x80070000u | (error & 0xffff)) : E_FAIL;
    }

    WCHAR path[260];
    copy_path(path, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SessionInfo\\");
    WCHAR *end = path;
    while (*end) ++end;
    *about_decimal(end, session) = 0;
    LONG status = RegCreateKeyExW((HANDLE)(UINT_PTR)0x80000001u, path, 0,
                                 NULL, 0, access, NULL, out, NULL);
    return status ? (HRESULT)(0x80070000u | ((DWORD)status & 0xffff)) : S_OK;
}

__declspec(dllimport) BOOL CheckTokenMembership(HANDLE, void *, BOOL *);

BOOL SHTestTokenMembership(HANDLE token, DWORD rid)
{
    struct {
        BYTE Revision, Count, Authority[6];
        DWORD Subauthority[2];
    } group = {1, 2, {0, 0, 0, 0, 0, 5}, {32, rid}};
    BOOL member = FALSE;
    return CheckTokenMembership(token, &group, &member) && member;
}

BOOL IsUserAnAdmin(void)
{ return SHTestTokenMembership(NULL, 544); }
