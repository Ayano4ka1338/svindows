/* DDE initiation uses two 16-bit atoms in lParam. The hidden window
 * negotiates the service/topic pairs accepted by the shell. */
__declspec(dllimport) ATOM GlobalAddAtomW(const WCHAR *);
__declspec(dllimport) ATOM GlobalDeleteAtom(ATOM);
static HWND dde_window;
static const WCHAR *const dde_names[] = {L"Progman", L"Shell", L"Folders", L"AppProperties"};
static ATOM dde_atoms[4];

static void release_dde_atoms(void)
{
    for (unsigned i = 0; i < 4; ++i) {
        if (dde_atoms[i]) GlobalDeleteAtom(dde_atoms[i]);
        dde_atoms[i] = 0;
    }
}

static LRESULT shell_dde_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND client = (HWND)wp;
    switch (msg) {
    case 0x3e0: { /* WM_DDE_INITIATE */
        static const BYTE pairs[][2] = {{0,0},{3,0},{2,1},{3,1}};
        ATOM service = (ATOM)lp, topic = (ATOM)((UINT_PTR)lp >> 16);
        if (!IsWindow(client) || client == window) return 0;
        for (unsigned i = 0; i < 4; ++i) {
            unsigned s = pairs[i][0], t = pairs[i][1];
            if ((service && service != dde_atoms[s]) || (topic && topic != dde_atoms[t]))
                continue;
            ATOM a = GlobalAddAtomW(dde_names[s]), b = GlobalAddAtomW(dde_names[t]);
            if (a && b)
                SendMessageW(client, 0x3e4 /* WM_DDE_ACK */, (WPARAM)window,
                             (LPARAM)a | ((LPARAM)b << 16));
            else {
                if (a) GlobalDeleteAtom(a);
                if (b) GlobalDeleteAtom(b);
            }
            break;
        }
        return 0;
    }
    case 0x3e1: /* WM_DDE_TERMINATE */
        if (client != window && IsWindow(client)) PostMessageW(client, msg, (WPARAM)window, 0);
        return 0;
    case WM_DESTROY:
        dde_window = NULL;
        release_dde_atoms();
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

void ShellDDEInit(BOOL enable)
{
    if (!enable) {
        if (dde_window) DestroyWindow(dde_window);
        return;
    }
    if (dde_window) return;
    WNDCLASSEXW cls = {0};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = shell_dde_proc;
    cls.lpszClassName = L"SvShellDDE";
    cls.hInstance = GetModuleHandleW(L"shell32.dll");
    if (!RegisterClassExW(&cls)) return;
    for (unsigned i = 0; i < 4; ++i) {
        dde_atoms[i] = GlobalAddAtomW(dde_names[i]);
        if (!dde_atoms[i]) { release_dde_atoms(); return; }
    }
    dde_window = CreateWindowExW(0x80, cls.lpszClassName, NULL, WS_POPUP,
                                  0, 0, 1, 1, NULL, NULL, cls.hInstance, NULL);
    if (!dde_window) release_dde_atoms();
}
