/* A USER window for one console screen buffer. The client owns the console
 * session. The renderer waits for screen changes, input and client exit. */
#include <User32.h>
#include "../../../kernel/include/abi/ConsoleHost.h"

extern HANDLE GetStdHandle(DWORD);
extern HANDLE OpenProcess(DWORD, BOOL, DWORD);
extern BOOL TerminateProcess(HANDLE, DWORD);
extern void ExitProcess(DWORD);
extern long NtQueryInformationProcess(HANDLE, DWORD, void *, DWORD, DWORD *);
extern long NtConsoleControlSimple(HANDLE, DWORD, UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR *);
extern long RtlOemToUnicodeN(WCHAR *, DWORD, DWORD *, const char *, DWORD);
extern long RtlUnicodeToOemN(char *, DWORD, DWORD *, const WCHAR *, DWORD);
extern DWORD MsgWaitForMultipleObjectsEx(DWORD, const HANDLE *, DWORD, DWORD, DWORD);
extern UINT GetCaretBlinkTime(void);
extern UINT_PTR SetTimer(HWND, UINT_PTR, UINT, void *);
extern BOOL KillTimer(HWND, UINT_PTR);
extern BOOL AdjustWindowRect(RECT *, DWORD, BOOL);

enum { CW = 8, CH = 16 };
static HANDLE console, client;
static CON_HOST_FRAME frame;
static BOOL focused, cursor_on;

static void invalidate_cursor(HWND window)
{
    RECT r = {frame.x*CW, frame.y*CH, (frame.x+1)*CW, (frame.y+1)*CH};
    InvalidateRect(window, &r, FALSE);
}
static const DWORD colors[] = {
    0, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xc0c0c0,
    0x808080, 0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff, 0x00ffff, 0xffffff
};

static void paint(HDC dc)
{
    HGDIOBJ old = SelectObject(dc, GetStockObject(OEM_FIXED_FONT));
    for (int y = 0; y < CON_HOST_ROWS; ++y) {
        char bytes[CON_HOST_COLUMNS];
        WCHAR text[CON_HOST_COLUMNS];
        int widths[CON_HOST_COLUMNS];
        int first = y * CON_HOST_COLUMNS;
        for (int x = 0; x < CON_HOST_COLUMNS; ++x) {
            bytes[x] = frame.cells[first+x].ch;
            widths[x] = CW;
        }
        DWORD size;
        if (RtlOemToUnicodeN(text, sizeof(text), &size, bytes, sizeof(bytes)) < 0) continue;
        for (int x = 0; x < CON_HOST_COLUMNS;) {
            BYTE attr = frame.cells[first+x].attr;
            int end = x+1;
            while (end < CON_HOST_COLUMNS && frame.cells[first+end].attr == attr) ++end;
            RECT r = {x*CW, y*CH, end*CW, (y+1)*CH};
            SetTextColor(dc, colors[attr & 15]);
            SetBkColor(dc, colors[attr >> 4]);
            ExtTextOutW(dc, r.left, r.top, 6, &r, text+x, end-x, widths);
            x = end;
        }
    }
    if (focused && cursor_on && frame.cursor_height) {
        int height = (frame.cursor_height * CH + 99) / 100;
        BYTE attr = frame.cells[frame.y*CON_HOST_COLUMNS+frame.x].attr;
        HBRUSH brush = CreateSolidBrush(colors[attr >> 4] ^ 0xffffff);
        if (brush) {
            HGDIOBJ previous = SelectObject(dc, brush);
            PatBlt(dc, frame.x*CW, (frame.y+1)*CH-height, CW, height, PATCOPY);
            SelectObject(dc, previous);
            DeleteObject(brush);
        }
    }
    SelectObject(dc, old);
}

static LRESULT window_proc(HWND window, UINT msg, WPARAM w, LPARAM l)
{
    switch (msg) {
    case WM_SETFOCUS: {
        focused = cursor_on = TRUE;
        UINT period = GetCaretBlinkTime();
        if (period && period != 0xffffffff) SetTimer(window, 1, period, NULL);
        invalidate_cursor(window);
        return 0;
    }
    case WM_KILLFOCUS:
        focused = FALSE;
        KillTimer(window, 1);
        invalidate_cursor(window);
        return 0;
    case WM_TIMER:
        if (w == 1 && focused && frame.cursor_height) {
            cursor_on = !cursor_on;
            invalidate_cursor(window);
        }
        return 0;
    case WM_CHAR: {
        WCHAR ch = (WCHAR)w;
        char byte;
        DWORD n;
        if (RtlUnicodeToOemN(&byte, 1, &n, &ch, 2) >= 0 && n)
            NtConsoleControlSimple(console, CON_HOST_INPUT, (BYTE)byte, 0, 0, NULL);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        if (dc) paint(dc);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_CLOSE:
        TerminateProcess(client, 0xc000013a);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, msg, w, l);
}

void start(void)
{
    /* Open the process which created this host, never a PID specified
     * on a user-controlled command line. */
    UINT_PTR basic[6];
    if (NtQueryInformationProcess((HANDLE)-1, 0, basic, sizeof(basic), NULL) < 0)
        ExitProcess(1);
    client = OpenProcess(0x100001, 0, (DWORD)basic[5]);
    console = GetStdHandle((DWORD)-11);
    if (!client || !console) ExitProcess(1);
    WNDCLASSW cls = {0};
    cls.hInstance = GetModuleHandleW(NULL);
    cls.lpfnWndProc = window_proc;
    cls.lpszClassName = L"ConsoleWindowClass";
    cls.hCursor = LoadCursorW(NULL, (WCHAR *)32512);
    cls.hbrBackground = GetStockObject(BLACK_BRUSH);
    if (!RegisterClassW(&cls)) ExitProcess(2);
    DWORD style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = {0, 0, CW*CON_HOST_COLUMNS, CH*CON_HOST_ROWS};
    AdjustWindowRect(&r, style, FALSE);
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"Console", style,
        120, 100, r.right-r.left, r.bottom-r.top, NULL, NULL, cls.hInstance, NULL);
    if (!window) ExitProcess(3);
    UINT_PTR ready;
    if (NtConsoleControlSimple(console, CON_HOST_ATTACH, (UINT_PTR)window, 0, 0, &ready) < 0)
        ExitProcess(4);
    HANDLE handles[] = { client, (HANDLE)ready };
    ShowWindow(window, SW_SHOW);
    SetFocus(window);
    WCHAR title[260] = {0};
    for (;;) {
        DWORD result = MsgWaitForMultipleObjectsEx(2, handles, 0xffffffff, 0x04ff, 4);
        if (result == 0 || result == 0xffffffff) break;
        if (result == 1) {
            if (NtConsoleControlSimple(console, CON_HOST_SNAPSHOT, (UINT_PTR)&frame, 0, 0, NULL) < 0)
                break;
            cursor_on = TRUE;
            unsigned i = 0;
            while (title[i] && title[i] == frame.title[i]) ++i;
            if (title[i] != frame.title[i]) {
                do { title[i] = frame.title[i]; } while (title[i++]);
                SetWindowTextW(window, title);
            }
            InvalidateRect(window, NULL, FALSE);
        }
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) ExitProcess(0);
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    DestroyWindow(window);
    ExitProcess(0);
}
