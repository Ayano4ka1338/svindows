/* USER client API and standard controls. The kernel owns HWNDs, geometry,
 * queues and composition; control state and window procedures live in user
 * mode. Common rendering is shared through GDI32 and UXTHEME. */

typedef unsigned char  UINT8;
typedef unsigned short UINT16;
typedef unsigned int   UINT32;
typedef unsigned long long UINT64;
typedef long long      INT64;

#include "User32.h"

/* oleacc.dll uses these while initializing its process wide accessibility
 * helpers. Registration is accepted by win32k; global hotkey delivery itself
 * remains a separate input feature. */
__declspec(dllimport) UINT64 NtUserRegisterHotKey(HWND window, int id,
                                                   UINT modifiers, UINT key);
__declspec(dllexport) BOOL RegisterHotKey(HWND window, int id,
                                          UINT modifiers, UINT key)
{
    return NtUserRegisterHotKey(window, id, modifiers, key) != 0;
}
__declspec(dllexport) BOOL UnregisterHotKey(HWND window, int id)
{
    (void)window;
    (void)id;
    return TRUE;
}

__declspec(dllexport) short VkKeyScanW(WCHAR ch)
{
    UINT vk = (UINT)ch;
    UINT shift = 0;
    if (ch >= L'a' && ch <= L'z') vk = (UINT)(ch - L'a' + L'A');
    else if (ch >= L'A' && ch <= L'Z') shift = 1;
    else if (ch >= L'0' && ch <= L'9') { }
    else {
        static const WCHAR plain[] = L" -=\\\\[];'`,./";
        static const WCHAR upper[] = L"_+|{}:\"~<>?";
        const WCHAR *p = plain;
        for (; *p && *p != ch; ++p) { }
        if (*p) vk = (UINT)(0xBD + (p - plain));
        else {
            p = upper;
            for (; *p && *p != ch; ++p) { }
            if (!*p) return (short)-1;
            shift = 1;
            vk = (UINT)(0xBD + (p - upper));
        }
    }
    return (short)(vk | (shift << 8));
}

__declspec(dllexport) DWORD OemKeyScan(DWORD ch)
{
    short key = VkKeyScanW((WCHAR)(ch & 0xffff));
    return key < 0 ? 0xffffffffu :
        ((DWORD)(BYTE)((unsigned short)key >> 8) << 16) |
        (DWORD)(BYTE)key;
}

__declspec(dllexport) WCHAR *CharPrevW(const WCHAR *start, const WCHAR *current)
{
    return (WCHAR *)(current > start ? current - 1 : start);
}

__declspec(dllexport) UINT MenuItemFromPoint(void *window, HMENU menu,
                                              POINT point)
{
    (void)window; (void)menu; (void)point;
    return (UINT)-1;
}

__declspec(dllexport) int GetKeyNameTextW(LONG parameter, WCHAR *buffer,
                                          int capacity)
{
    if (!buffer || capacity <= 0) return 0;
    UINT scan = ((UINT)parameter >> 16) & 0xff;
    WCHAR ch = scan >= 0x02 && scan <= 0x0b
        ? (WCHAR)(L'1' + ((scan - 0x02) % 10)) :
        scan >= 0x10 && scan <= 0x19
        ? (WCHAR)(L'Q' + (scan - 0x10)) : 0;
    if (!ch) { buffer[0] = 0; return 0; }
    buffer[0] = ch;
    if (capacity > 1) buffer[1] = 0;
    return 1;
}

__declspec(dllexport) UINT MapVirtualKeyW(UINT code, UINT type)
{
    if (type == 1 || type == 3) {
        if (code >= 'A' && code <= 'Z')
            return 0x1e + ((code - 'A') % 26);
        if (code >= '0' && code <= '9')
            return 0x0b + ((code - '0') % 10);
        if (code == 0x0d) return 0x1c;
        if (code == 0x1b) return 0x01;
        if (code == 0x20) return 0x39;
    } else if (type == 0 || type == 4) {
        if (code >= 0x1e && code <= 0x37)
            return (UINT)(L'A' + ((code - 0x1e) % 26));
        if (code >= 0x02 && code <= 0x0b)
            return (UINT)(L'1' + ((code - 0x02) % 10));
        if (code == 0x1c) return 0x0d;
        if (code == 0x01) return 0x1b;
        if (code == 0x39) return 0x20;
    }
    return 0;
}

__declspec(dllexport) DWORD CharLowerBuffW(WCHAR *text, DWORD length)
{
    if (!text) return 0;
    for (DWORD i = 0; i < length && text[i]; ++i)
        if (text[i] >= L'A' && text[i] <= L'Z')
            text[i] = (WCHAR)(text[i] + (L'a' - L'A'));
    return length;
}

#include "controls/Control.h"
_Static_assert(sizeof(CREATESTRUCTW) == 80, "CREATESTRUCTW x64");

/* The kernel fills these structures by fixed byte offsets: MSG must match
 * USER_MSG_LOCAL (48 bytes) and PAINTSTRUCT is what NtUserBeginPaint clears and
 * writes (72 bytes). Fail the build rather than silently mis-marshalling. */
_Static_assert(sizeof(MSG) == 48, "MSG must match the kernel's USER_MSG_LOCAL");
_Static_assert(sizeof(PAINTSTRUCT) == 72, "PAINTSTRUCT is 72 bytes on x64");
_Static_assert(sizeof(WNDCLASSEXW) == 80, "WNDCLASSEXW is 80 bytes on x64");

/* ------------------------------------------------------------------ */
/* Native services (user/w/ntdll/Ntdll.asm -> kernel/win32k)              */
/* ------------------------------------------------------------------ */

/* NtUserCreateWindowEx(exStyle, class, classVersion, name, style, x, y, cx, cy,
 * parent, menu, instance, param, ?, ?): the kernel reads a[0]..a[12] and builds
 * the CREATESTRUCTW a WM_NCCREATE/WM_CREATE handler receives. */
__declspec(dllimport) UINT64 NtUserCreateWindowEx(ULONG ex_style, UINT64 class_name,
                                                  UINT64 class_version, UINT64 name,
                                                  ULONG style, int x, int y, int cx,
                                                  int cy, HWND parent, HMENU menu,
                                                  HINSTANCE instance, void *param,
                                                  UINT64 reserved1, UINT64 reserved2,
                                                  UINT64 reserved3);
__declspec(dllimport) UINT64 NtUserDestroyWindow(HWND hwnd);
__declspec(dllimport) UINT64 NtUserSetWindowText(HWND hwnd, const WCHAR *text);
__declspec(dllimport) UINT64 NtUserGetWindowText(HWND hwnd, WCHAR *buffer, ULONG count);
__declspec(dllimport) UINT64 NtUserQueryWindow(HWND hwnd, UINT type);
__declspec(dllimport) DWORD GetCurrentThreadId(void);
__declspec(dllimport) DWORD GetCurrentProcessId(void);
__declspec(dllimport) UINT64 NtUserWindowFromPoint(int x, int y);
__declspec(dllimport) UINT64 NtUserRegisterClassExWOW(const void *wndclass,
                                                      const void *class_name,
                                                      const void *menu_name,
                                                      ULONG fnid, ULONG flags,
                                                      USHORT wow);
__declspec(dllimport) UINT64 NtUserUnregisterClass(HINSTANCE instance,
                                                   const WCHAR **class_name,
                                                   const void *menu_name);
__declspec(dllimport) UINT64 NtUserShowWindow(HWND hwnd, int command);
__declspec(dllimport) UINT64 NtUserSetWindowPos(HWND hwnd, HWND insert_after, int x,
                                                int y, int cx, int cy, ULONG flags);
__declspec(dllimport) UINT64 NtUserMoveWindow(HWND hwnd, int x, int y, int cx, int cy,
                                              BOOL repaint);
__declspec(dllimport) UINT64 NtUserGetWindowRect(HWND hwnd, RECT *rect);
__declspec(dllimport) UINT64 NtUserGetClientRect(HWND hwnd, RECT *rect);
__declspec(dllimport) UINT64 NtUserFindExistingCursorIcon(HINSTANCE instance,
                                                          const void *resource,
                                                          const void *param);
/* ntdll's default window procedure: the real DefWindowProc lives there
 * (user/w/ntdll/Rtl/Compat.inc) because the per-message default results are part
 * of the native surface, not of this DLL. */
__declspec(dllimport) LRESULT NtdllDefWindowProc_W(HWND hwnd, UINT message,
                                                   WPARAM wparam, LPARAM lparam);
__declspec(dllimport) LRESULT NtdllDefWindowProc_A(HWND hwnd, UINT message,
                                                   WPARAM wparam, LPARAM lparam);

/* ------------------------------------------------------------------ */
/* Window classes                                                      */
/* ------------------------------------------------------------------ */

/* A LARGE_STRING as NtUserCreateWindowEx/NtUserFindExistingCursorIcon receive
 * it: { ULONG Length; ULONG Flags; PVOID Buffer }. The kernel tests Length for
 * the string form and Buffer's low 16 bits for the atom form. */
typedef struct _SV_LARGE_STRING {
    ULONG        length;
    ULONG        flags;
    const WCHAR *buffer;
} SV_LARGE_STRING;

static int sv_wcslen(const WCHAR *text)
{
    int count = 0;
    if (!text)
        return 0;
    while (text[count])
        count++;
    return count;
}

__declspec(dllimport) UINT64 NtUserGetAncestor(HWND hwnd, UINT flags);

static void sv_user_record_window(HWND hwnd, const WCHAR *class_name,
                                  const WCHAR *window_name, DWORD style,
                                  DWORD ex_style, HWND parent, HMENU menu,
                                  HINSTANCE instance);

static void sv_user_record_class(const WNDCLASSEXW*, ATOM);
static HMENU sv_user_default_menu(const WCHAR*,HINSTANCE);
static void sv_user_attach_menu(HWND);
static void sv_user_forget_window(HWND);
static BOOL sv_user_menu_command(HWND,WPARAM,LPARAM);
USER32_API BOOL DrawMenuBar(HWND);

static void publish_class_icon(HICON icon);

USER32_API ATOM RegisterClassExW(const WNDCLASSEXW *wndclass)
{
    if (!wndclass || !wndclass->lpfnWndProc || !wndclass->lpszClassName)
        return 0;
    /* The kernel reads the class name from a captured UNICODE_STRING and falls
     * back to the WNDCLASSEXW's lpszClassName; it needs both to be valid. */
    struct { USHORT length, maximum_length; const WCHAR *buffer; } name;
    int chars = sv_wcslen(wndclass->lpszClassName);
    name.length = (USHORT)(chars * sizeof(WCHAR));
    name.maximum_length = (USHORT)((chars + 1) * sizeof(WCHAR));
    name.buffer = wndclass->lpszClassName;
    /* WOW-compiled classes do not exist in this build: fnId and flags are zero
     * and the caller's WNDCLASSEXW is the only source of the class data. */
    ATOM atom=(ATOM)NtUserRegisterClassExWOW(wndclass, &name, NULL, 0, 0, 0);
    if (atom) {
        sv_user_record_class(wndclass,atom);
        publish_class_icon(wndclass->hIcon);
        if (wndclass->hIconSm != wndclass->hIcon) publish_class_icon(wndclass->hIconSm);
    }
    return atom;
}

USER32_API ATOM RegisterClassW(const WNDCLASSW *wndclass)
{
    if (!wndclass)
        return 0;
    /* WNDCLASS is WNDCLASSEX without the cbSize and hIconSm fields; the kernel
     * only ever sees the extended form. */
    WNDCLASSEXW extended;
    UINT8 *raw = (UINT8 *)&extended;
    for (UINT i = 0; i < sizeof(extended); i++)
        raw[i] = 0;
    extended.cbSize = sizeof(WNDCLASSEXW);
    extended.style = wndclass->style;
    extended.lpfnWndProc = wndclass->lpfnWndProc;
    extended.cbClsExtra = wndclass->cbClsExtra;
    extended.cbWndExtra = wndclass->cbWndExtra;
    extended.hInstance = wndclass->hInstance;
    extended.hIcon = wndclass->hIcon;
    extended.hCursor = wndclass->hCursor;
    extended.hbrBackground = wndclass->hbrBackground;
    extended.lpszMenuName = wndclass->lpszMenuName;
    extended.lpszClassName = wndclass->lpszClassName;
    return RegisterClassExW(&extended);
}

USER32_API BOOL UnregisterClassW(const WCHAR *class_name, HINSTANCE instance)
{
    if (!class_name)
        return FALSE;
    /* NtUserUnregisterClass reads the name through a pointer to the name
     * pointer (a[1] is PUNICODE_STRING in win32k, a name pointer here). */
    const WCHAR *name = class_name;
    return NtUserUnregisterClass(instance, &name, NULL) != 0;
}

/* ------------------------------------------------------------------ */
/* Windows                                                             */
/* ------------------------------------------------------------------ */

static UINT_PTR sv_cbt_create_callback(void);
USER32_API HWND CreateWindowExW(DWORD ex_style, const WCHAR *class_name,
                                const WCHAR *window_name, DWORD style, int x, int y,
                                int width, int height, HWND parent, HMENU menu,
                                HINSTANCE instance, void *param)
{
    if (!class_name || !SvRegisterControl(class_name))
        return NULL;

    /* For visible overlapped windows with a default X, Y encodes the
     * initial ShowWindow command. Resolve it before publishing visibility
     * so a hidden helper never generates a temporary shell task. */
    BOOL default_x = x == CW_USEDEFAULT || x == 0x8000;
    BOOL default_width = width == CW_USEDEFAULT || width == 0x8000;
    int initial_show = -1;
    if (style & (WS_CHILD | WS_POPUP)) {
        if (default_x) x = y = 0;
        if (default_width) width = height = 0;
    } else {
        if (default_x) {
            if ((style & WS_VISIBLE) && y != CW_USEDEFAULT && y != 0x8000) {
                initial_show = y;
                style &= ~WS_VISIBLE;
            }
            x = y = CW_USEDEFAULT;
        }
        if (default_width) width = height = CW_USEDEFAULT;
    }

    if(!menu&&!(style&(WS_CHILD|WS_POPUP)))menu=sv_user_default_menu(class_name,instance);

    SV_LARGE_STRING named_class;
    UINT64 class_arg;
    if (IS_INTRESOURCE(class_name)) {
        /* Atom form: the kernel reads the atom straight out of the argument. */
        class_arg = (UINT64)(UINT_PTR)class_name;
    } else {
        int chars = sv_wcslen(class_name);
        named_class.length = (ULONG)(chars * sizeof(WCHAR));
        named_class.flags = 0;
        named_class.buffer = class_name;
        class_arg = (UINT64)(UINT_PTR)&named_class;
    }

    /* The kernel runs WM_NCCREATE and WM_CREATE through a kernel-to-user
     * callback before this call returns, and answers with the HWND (or NULL
     * when the class could not be resolved or the callback was refused). The
     * window manager also owns the frame from here on: it decides the client
     * rectangle and sends WM_SIZE when the window is created or resized. */
    HWND hwnd = (HWND)(UINT_PTR)NtUserCreateWindowEx(
        ex_style, class_arg, 0, (UINT64)(UINT_PTR)window_name, style,
        x, y, width, height, parent, menu, instance, param,
        sv_cbt_create_callback(), 0, 0);
    if (hwnd)
        sv_user_record_window(hwnd, class_name, window_name, style, ex_style,
                              parent, menu, instance);
    if(hwnd&&menu&&!(style&WS_CHILD))sv_user_attach_menu(hwnd);
    if (hwnd && initial_show > 0) ShowWindow(hwnd,initial_show);
    return hwnd;
}

USER32_API HWND CreateWindowW(const WCHAR *class_name, const WCHAR *window_name,
                              DWORD style, int x, int y, int width, int height,
                              HWND parent, HMENU menu, HINSTANCE instance,
                              void *param)
{
    return CreateWindowExW(0, class_name, window_name, style, x, y, width, height,
                           parent, menu, instance, param);
}

USER32_API BOOL ShowWindow(HWND hwnd, int command)
{
    return NtUserShowWindow(hwnd, command) != 0;
}

USER32_API BOOL DestroyWindow(HWND hwnd)
{
    if (!hwnd)
        return FALSE;
    /* win32k delivers both teardown messages and destroys descendants. */
    BOOL destroyed=NtUserDestroyWindow(hwnd)!=0;
    if(destroyed)sv_user_forget_window(hwnd);
    return destroyed;
}

USER32_API BOOL SetWindowPos(HWND hwnd, HWND insert_after, int x, int y, int width,
                             int height, UINT flags)
{
    if (!hwnd)
        return FALSE;
    struct {
        HWND hwnd, after;
        int x, y, width, height;
        UINT flags;
    } position = {hwnd, insert_after, x, y, width, height, flags};
    if (!(flags & 0x0400u) && NtUserQueryWindow(hwnd, 0) == GetCurrentThreadId())
        SendMessageW(hwnd, 0x0046 /* WM_WINDOWPOSCHANGING */, 0,
                     (LPARAM)&position);
    /* A window procedure can adjust the requested geometry before commit. */
    return NtUserSetWindowPos(hwnd, position.after, position.x, position.y,
                            position.width, position.height, position.flags) != 0;
}

USER32_API BOOL MoveWindow(HWND hwnd, int x, int y, int width, int height,
                           BOOL repaint)
{
    if (!hwnd)
        return FALSE;
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | (repaint ? 0 : SWP_NOREDRAW);
    return SetWindowPos(hwnd, NULL, x, y, width, height, flags);
}

USER32_API BOOL SetWindowTextW(HWND hwnd, const WCHAR *text)
{
    if (!hwnd)
        return FALSE;
    /* The title is kernel-side state the frame painter draws, so the empty
     * string that SetWindowText(NULL) would mean is passed through as such. */
    return SendMessageW(hwnd, WM_SETTEXT, 0, (LPARAM)(text ? text : L"")) != 0;
}

USER32_API int GetWindowTextW(HWND hwnd, WCHAR *buffer, int capacity)
{
    if (!hwnd || !buffer || capacity <= 0)
        return 0;
    /* Foreign processes cannot dispatch our window procedures. Windows reads
     * their cached caption without sending WM_GETTEXT into that process. */
    int copied = (DWORD)NtUserQueryWindow(hwnd,4)==GetCurrentProcessId()
        ? (int)SendMessageW(hwnd,WM_GETTEXT,(WPARAM)capacity,(LPARAM)buffer)
        : (int)NtUserGetWindowText(hwnd,buffer,(ULONG)capacity);
    /* Win32 guarantees a terminated buffer even when the title was truncated. */
    if (copied >= capacity)
        copied = capacity - 1;
    if (copied < 0)
        copied = 0;
    buffer[copied] = 0;
    return copied;
}

__declspec(dllimport) UINT64 SvNtUserGetDesktopWindow(void);

USER32_API HWND GetDesktopWindow(void)
{
    return (HWND)(UINT_PTR)SvNtUserGetDesktopWindow();
}

USER32_API HWND WindowFromPoint(POINT point)
{
    /* Screen coordinates, answered by the window manager's hit test. */
    return (HWND)(UINT_PTR)NtUserWindowFromPoint((int)point.x, (int)point.y);
}

/* ------------------------------------------------------------------ */
/* Geometry and metrics                                                */
/* ------------------------------------------------------------------ */

USER32_API BOOL GetClientRect(HWND hwnd, LPRECT rect)
{
    if (!rect)
        return FALSE;
    rect->left = 0;
    rect->top = 0;
    rect->right = 0;
    rect->bottom = 0;
    /* The window manager owns the frame, so it is the only component that knows
     * where the client area starts: this is its answer, in client coordinates. */
    return NtUserGetClientRect(hwnd, rect) != 0;
}

USER32_API BOOL GetWindowRect(HWND hwnd, LPRECT rect)
{
    if (!rect)
        return FALSE;
    rect->left = 0;
    rect->top = 0;
    rect->right = 0;
    rect->bottom = 0;
    /* Screen coordinates of the whole window, frame included. */
    return NtUserGetWindowRect(hwnd, rect) != 0;
}

/* win32k reads both queries from its shared SERVERINFO pages. The direct
 * user mapping still needs validation, so these calls use native services
 * rather than inventing fallback dimensions or colours in user32. */
__declspec(dllimport) UINT64 NtUserGetSystemMetrics(int index);
__declspec(dllimport) UINT64 NtUserGetSysColor(int index);
#define SV_SM_COUNT       0x61       /* GetSystemMetrics rejects >= 0x60 */
#define SV_SYSCOLOR_COUNT 31

__declspec(dllimport) UINT64 SvNtUserRedirection(UINT);
USER32_API int GetSystemMetrics(int index)
{
    if (index < 0 || index >= SV_SM_COUNT)
        return 0;
    return (int)NtUserGetSystemMetrics(index);
}

USER32_API DWORD GetSysColor(int index)
{
    if (index < 0 || index >= SV_SYSCOLOR_COUNT)
        return 0;
    return (DWORD)NtUserGetSysColor(index);
}


__declspec(dllimport) LONG RtlUnicodeToMultiByteN(char *, ULONG, ULONG *,
                                                  const WCHAR *, ULONG);

#include "User32Input.inc"
#include "User32Message.inc"
#include "User32Paint.inc"
#include "User32Compat.inc"
#include "User32Imm.inc"
#include "User32Tasks.inc"

static LRESULT sv_cbt_create(HWND hwnd, WNDPROC original, HWND insert_after,
                             CREATESTRUCTW *create)
{
    struct { CREATESTRUCTW *Create; HWND InsertAfter; } info = {create, insert_after};
    SV_CBT_PROC hook = sv_cbt_proc();
    if (hook) {
        sv_user_record_window(hwnd, IS_INTRESOURCE(create->lpszClass) ? NULL :
            create->lpszClass, create->lpszName, create->style, create->dwExStyle,
            create->hwndParent, create->hMenu, create->hInstance);
        if (hook(3, (WPARAM)hwnd, (LPARAM)&info)) {
            sv_user_forget_window(hwnd);
            return 0;
        }
    }
    WNDPROC proc = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    LRESULT result = (proc ? proc : original)(hwnd, WM_NCCREATE, 0, (LPARAM)create);
    if (!result) sv_user_forget_window(hwnd);
    return result;
}

static UINT_PTR sv_cbt_create_callback(void)
{
    return sv_cbt_proc() ? (UINT_PTR)sv_cbt_create : 0;
}


USER32_API int GetWindowTextLengthW(HWND hwnd)
{
    if((DWORD)NtUserQueryWindow(hwnd,4)!=GetCurrentProcessId()){
        WCHAR title[128];
        return (int)NtUserGetWindowText(hwnd,title,128);
    }
    return (int)SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0);
}
USER32_API HWND GetParent(HWND hwnd)
{
    HWND parent = (HWND)(UINT_PTR)NtUserGetAncestor(hwnd, 1);
    if (parent) return parent;
    /* A top-level popup has an owner and retains screen-relative geometry. */
    if ((GetWindowLongW(hwnd, -16 /* GWL_STYLE */) & (WS_CHILD | WS_POPUP)) == WS_POPUP)
        return GetWindow(hwnd, 4 /* GW_OWNER */);
    return NULL;
}

USER32_API BOOL IsChild(HWND parent, HWND child)
{
    if (!parent || !child || parent == child || !IsWindow(parent)) return FALSE;
    /* GA_PARENT follows parent links, excluding top-level owner links. */
    HWND current = (HWND)(UINT_PTR)NtUserGetAncestor(child, 1);
    for (UINT depth = 0; current && depth < 65536; ++depth) {
        if (current == parent) return TRUE;
        HWND next = (HWND)(UINT_PTR)NtUserGetAncestor(current, 1);
        if (next == current) break;
        current = next;
    }
    return FALSE;
}

__declspec(dllimport) UINT64 NtUserWindowRelation(HWND,UINT);
USER32_API HWND GetWindow(HWND hwnd,UINT command){return (HWND)(UINT_PTR)NtUserWindowRelation(hwnd,command);}

__declspec(dllimport) LONG RtlMultiByteToUnicodeN(WCHAR *, ULONG, ULONG *,
                                                  const char *, ULONG);
__declspec(dllimport) UINT RegisterWindowMessageW(const WCHAR *);

static const WCHAR *user_widen_name(const char *name, WCHAR buffer[256])
{
    if (IS_INTRESOURCE(name)) return (const WCHAR *)name;
    ULONG count = 0;
    while (count < 256 && name[count]) ++count;
    if (count == 256) {
        SetLastError(87);
        return NULL;
    }
    ULONG written = 0;
    if (RtlMultiByteToUnicodeN(buffer, 255 * sizeof(WCHAR), &written,
                               name, count) < 0)
        return NULL;
    buffer[written / sizeof(WCHAR)] = 0;
    return buffer;
}

USER32_API UINT RegisterWindowMessageA(const char *name)
{
    WCHAR buffer[256];
    return IS_INTRESOURCE(name) ? 0 :
        RegisterWindowMessageW(user_widen_name(name, buffer));
}

USER32_API HCURSOR LoadCursorA(HINSTANCE instance, const char *name)
{
    WCHAR buffer[256];
    return LoadCursorW(instance, user_widen_name(name, buffer));
}

USER32_API HBITMAP LoadImageA(HINSTANCE instance, const char *name, UINT type,
                             int width, int height, UINT flags)
{
    WCHAR buffer[256];
    return LoadImageW(instance, user_widen_name(name, buffer), type, width, height,
                      flags);
}

USER32_API HBITMAP LoadBitmapA(HINSTANCE instance, const char *name)
{
    return LoadImageA(instance, name, 0, 0, 0, 0);
}

USER32_API LONG_PTR GetWindowLongPtrA(HWND hwnd, int index)
{
    return GetWindowLongPtrW(hwnd, index);
}

USER32_API LONG_PTR SetWindowLongPtrA(HWND hwnd, int index, LONG_PTR value)
{
    return SetWindowLongPtrW(hwnd, index, value);
}

USER32_API LONG GetWindowLongA(HWND hwnd, int index)
{
    return GetWindowLongW(hwnd, index);
}

USER32_API LONG_PTR GetClassLongPtrA(HWND hwnd, int index)
{
    return GetClassLongPtrW(hwnd, index);
}

USER32_API DWORD GetClassLongA(HWND hwnd, int index)
{
    return (DWORD)GetClassLongPtrA(hwnd, index);
}

USER32_API HANDLE GetPropA(HWND hwnd, const char *name)
{
    WCHAR buffer[256];
    const WCHAR *wide = user_widen_name(name, buffer);
    return wide ? GetPropW(hwnd, wide) : NULL;
}

USER32_API BOOL GetMonitorInfoA(HANDLE monitor, SV_MONITORINFO *info)
{
    return GetMonitorInfoW(monitor, info);
}

USER32_API LRESULT SendMessageA(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message != WM_SETTEXT && message != WM_GETTEXT)
        return SendMessageW(hwnd, message, wparam, lparam);
    if (!lparam) return SendMessageW(hwnd, message, wparam, 0);

    ULONG_PTR count = wparam;
    const char *text = (const char *)lparam;
    if (message == WM_SETTEXT) {
        count = 0;
        while (count < 0x7ffffffeu && text[count]) ++count;
        ++count;
    }
    if (!count || count > 0x7fffffffu) {
        SetLastError(87);
        return 0;
    }
    HANDLE heap = GetProcessHeap();
    WCHAR *wide = HeapAlloc(heap, 8, count * sizeof(WCHAR));
    if (!wide) {
        SetLastError(8);
        return 0;
    }
    LRESULT result = 0;
    if (message == WM_SETTEXT) {
        if (RtlMultiByteToUnicodeN(wide, count * sizeof(WCHAR), NULL, text,
                                   (ULONG)count) >= 0) {
            wide[count - 1] = 0;
            result = SendMessageW(hwnd, message, wparam, (LPARAM)wide);
        }
    } else {
        LRESULT chars = SendMessageW(hwnd, message, count, (LPARAM)wide);
        if (chars < 0) chars = 0;
        if ((ULONG_PTR)chars >= count) chars = count - 1;
        ULONG bytes = 0;
        char *out = (char *)lparam;
        if (RtlUnicodeToMultiByteN(out, (ULONG)count - 1, &bytes, wide,
                                   chars * sizeof(WCHAR)) >= 0) {
            out[bytes] = 0;
            result = bytes;
        }
    }
    HeapFree(heap, 0, wide);
    return result;
}

USER32_API BOOL SetWindowTextA(HWND hwnd, const char *text)
{
    return SendMessageA(hwnd, WM_SETTEXT, 0, (LPARAM)(text ? text : "")) != 0;
}

USER32_API BOOL PostMessageA(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if ((message == WM_SETTEXT || message == WM_GETTEXT) && lparam) {
        SetLastError(1159); /* ERROR_MESSAGE_SYNC_ONLY */
        return FALSE;
    }
    return PostMessageW(hwnd, message, wparam, lparam);
}

USER32_API BOOL PeekMessageA(MSG *message, HWND hwnd, UINT first, UINT last,
                            UINT flags)
{
    if (!PeekMessageW(message, hwnd, first, last, flags)) return FALSE;
    if (message->message == WM_CHAR || message->message == 0x0106 /* WM_SYSCHAR */) {
        WCHAR value = (WCHAR)message->wParam;
        char converted = '?';
        RtlUnicodeToMultiByteN(&converted, 1, NULL, &value, sizeof(value));
        message->wParam = (BYTE)converted;
    }
    return TRUE;
}

__declspec(dllimport) UINT64 NtUserNotifyWinEvent(DWORD event, HWND hwnd,
                                                 LONG object, LONG child);

USER32_API void NotifyWinEvent(DWORD event, HWND hwnd, LONG object, LONG child)
{
    NtUserNotifyWinEvent(event, hwnd, object, child);
}

USER32_API BOOL IsWindowUnicode(HWND hwnd)
{
    /* All classes in the current window manager use a Unicode window proc. */
    return IsWindow(hwnd);
}

USER32_API LRESULT SendMessageTimeoutA(HWND hwnd, UINT message, WPARAM wparam,
                                     LPARAM lparam, UINT flags, UINT timeout,
                                     ULONG_PTR *result)
{
    if (message != WM_SETTEXT && message != WM_GETTEXT)
        return SendMessageTimeoutW(hwnd, message, wparam, lparam, flags, timeout,
                                   result);
    if (!IsWindow(hwnd)) { SetLastError(1400); return 0; }
    if (GetWindowThreadProcessId(hwnd, NULL) != GetCurrentThreadId()) {
        SetLastError(timeout ? 50 : 1460);
        return 0;
    }
    LRESULT value = SendMessageA(hwnd, message, wparam, lparam);
    if (result) *result = (ULONG_PTR)value;
    return 1;
}

USER32_API BOOL EnumWindows(BOOL (*callback)(HWND, LONG_PTR), LONG_PTR data)
{
    return EnumDesktopWindows(NULL, callback, data);
}

typedef struct {
    DWORD Thread;
    BOOL Found;
    BOOL (*Callback)(HWND, LONG_PTR);
    LONG_PTR Data;
} SV_ENUM_THREAD_WINDOWS;

static BOOL enum_thread_window(HWND hwnd, LONG_PTR arg)
{
    SV_ENUM_THREAD_WINDOWS *enumeration = (SV_ENUM_THREAD_WINDOWS *)arg;
    if (GetWindowThreadProcessId(hwnd, NULL) != enumeration->Thread) return TRUE;
    enumeration->Found = TRUE;
    return enumeration->Callback(hwnd, enumeration->Data);
}

USER32_API BOOL EnumThreadWindows(DWORD thread, BOOL (*callback)(HWND, LONG_PTR),
                                  LONG_PTR data)
{
    if (!thread || !callback) { SetLastError(87); return FALSE; }
    SV_ENUM_THREAD_WINDOWS enumeration = {thread, FALSE, callback, data};
    return EnumWindows(enum_thread_window, (LONG_PTR)&enumeration) &&
           enumeration.Found;
}

USER32_API int GetClassNameA(HWND hwnd, char *name, int capacity)
{
    if (!name || capacity < 1) return 0;
    WCHAR buffer[256];
    int chars = GetClassNameW(hwnd, buffer, sizeof(buffer) / sizeof(buffer[0]));
    ULONG bytes = 0;
    if (chars <= 0 || RtlUnicodeToMultiByteN(name, capacity - 1, &bytes, buffer,
                                             chars * sizeof(WCHAR)) < 0)
        return 0;
    name[bytes] = 0;
    return (int)bytes;
}

USER32_API int GetWindowTextLengthA(HWND hwnd)
{
    return GetWindowTextLengthW(hwnd);
}

USER32_API HANDLE SetWindowsHookExA(int hook_id, void *procedure,
                                    HINSTANCE module, DWORD thread)
{
    return SetWindowsHookExW(hook_id, procedure, module, thread);
}

USER32_API BOOL AnimateWindow(HWND hwnd, DWORD duration, DWORD flags)
{
    const DWORD hide = 0x10000, activate = 0x20000;
    if (!IsWindow(hwnd)) { SetLastError(1400); return FALSE; }
    if ((flags & ~(0x1fu | hide | activate | 0xc0000u)) ||
        ((flags & hide) && (flags & activate))) {
        SetLastError(87);
        return FALSE;
    }
    BOOL hidden = (flags & hide) != 0;
    if (IsWindowVisible(hwnd) == !hidden) return FALSE;
    /* The compositor applies the final visibility state synchronously. */
    (void)duration;
    ShowWindow(hwnd, hidden ? SW_HIDE : (flags & activate) ? SW_SHOW : SW_SHOWNA);
    return IsWindowVisible(hwnd) == !hidden;
}

__declspec(dllimport) UINT64 SvNtUserDoubleClickTime(BOOL set, UINT milliseconds);

USER32_API UINT GetDoubleClickTime(void)
{
    return (UINT)SvNtUserDoubleClickTime(FALSE, 0);
}

USER32_API BOOL SetDoubleClickTime(UINT milliseconds)
{
    return SvNtUserDoubleClickTime(TRUE, milliseconds) != 0;
}

typedef struct {
    DWORD Size;
    RECT Window, Client;
    DWORD Style, ExStyle, Status;
    UINT BorderX, BorderY;
    WORD Atom, Version;
} SV_WINDOW_INFO;

USER32_API BOOL GetWindowInfo(HWND hwnd, SV_WINDOW_INFO *info)
{
    if (!info || info->Size != sizeof(*info)) { SetLastError(87); return FALSE; }
    SV_WINDOW_INFO value = {sizeof(value)};
    POINT origin = {0};
    if (!GetWindowRect(hwnd, &value.Window) || !GetClientRect(hwnd, &value.Client) ||
        !ClientToScreen(hwnd, &origin))
        return FALSE;
    OffsetRect(&value.Client, origin.x, origin.y);
    value.Style = GetWindowLongW(hwnd, GWL_STYLE);
    value.ExStyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
    value.Status = GetActiveWindow() == hwnd;
    LONG border_x = value.Window.right - value.Client.right;
    LONG border_y = value.Window.bottom - value.Client.bottom;
    value.BorderX = border_x > 0 ? border_x : 0;
    value.BorderY = border_y > 0 ? border_y : 0;
    value.Atom = (WORD)GetClassLongPtrW(hwnd, -32); /* GCW_ATOM */
    value.Version = 0x0601;
    *info = value;
    return TRUE;
}

typedef struct { DWORD Size; RECT Title; DWORD State[6]; } SV_TITLE_BAR_INFO;

USER32_API BOOL GetTitleBarInfo(HWND hwnd, SV_TITLE_BAR_INFO *info)
{
    if (!info || info->Size != sizeof(*info)) { SetLastError(87); return FALSE; }
    SV_WINDOW_INFO window = {sizeof(window)};
    if (!GetWindowInfo(hwnd, &window)) return FALSE;
    SV_TITLE_BAR_INFO value = {sizeof(value)};
    const DWORD invisible = 0x8000, unavailable = 1;
    if ((window.Style & WS_CAPTION) == WS_CAPTION) {
        value.Title = (RECT){window.Window.left + window.BorderX,
                            window.Window.top + window.BorderY,
                            window.Window.right - window.BorderX,
                            window.Client.top};
        if (!IsWindowVisible(hwnd)) value.State[0] = invisible;
        if (!(window.Style & WS_SYSMENU)) value.State[1] = invisible;
        if (!(window.Style & WS_MINIMIZEBOX)) value.State[2] = invisible;
        if (!(window.Style & WS_MAXIMIZEBOX)) value.State[3] = invisible;
        value.State[4] = invisible;
        if (!(window.Style & WS_SYSMENU)) value.State[5] = unavailable;
    } else {
        for (UINT i = 0; i < 6; ++i) value.State[i] = invisible;
    }
    *info = value;
    return TRUE;
}

USER32_API short VkKeyScanExW(WCHAR ch, HANDLE layout)
{
    /* The current session uses a US keyboard map. */
    if (layout && layout != GetKeyboardLayout(0)) return -1;
    if (ch >= 'a' && ch <= 'z') return (short)(ch - 'a' + 'A');
    if ((ch >= '0' && ch <= '9') || ch == ' ' || ch == '\t' || ch == '\r')
        return (short)ch;
    if (ch >= 'A' && ch <= 'Z') return (short)(0x100 | ch);
    static const char base[] = ";=,-./`[\\]'";
    static const char shifted[] = ":+<_>?~{|}\"";
    static const BYTE keys[] = {0xba, 0xbb, 0xbc, 0xbd, 0xbe, 0xbf,
                                0xc0, 0xdb, 0xdc, 0xdd, 0xde};
    static const char shifted_digits[] = ")!@#$%^&*(";
    for (UINT i = 0; i < sizeof(keys); ++i) {
        if (ch == (BYTE)base[i]) return keys[i];
        if (ch == (BYTE)shifted[i]) return (short)(0x100 | keys[i]);
    }
    for (UINT i = 0; i < 10; ++i)
        if (ch == (BYTE)shifted_digits[i]) return (short)(0x100 | ('0' + i));
    return -1;
}

typedef struct {
    UINT style;
    WNDPROC proc;
    int class_extra, window_extra;
    HINSTANCE instance;
    HICON icon;
    HCURSOR cursor;
    HBRUSH background;
    const char *menu, *name;
} SV_WNDCLASSA;

USER32_API BOOL GetClassInfoA(HINSTANCE instance, const char *name, SV_WNDCLASSA *out)
{
    WCHAR buffer[256];
    WNDCLASSW wide;
    if (!out) { SetLastError(87); return FALSE; }
    if (!GetClassInfoW(instance, user_widen_name(name, buffer), &wide)) return FALSE;
    if (!IS_INTRESOURCE(wide.lpszMenuName)) { SetLastError(50); return FALSE; }
    *out = (SV_WNDCLASSA){wide.style, wide.lpfnWndProc, wide.cbClsExtra,
        wide.cbWndExtra, wide.hInstance, wide.hIcon, wide.hCursor,
        wide.hbrBackground, (const char *)wide.lpszMenuName, name};
    return TRUE;
}

__declspec(dllimport) UINT64 SvNtUserComposition(HWND, UINT, UINT_PTR, DWORD);

USER32_API int SetWindowRgn(HWND hwnd, HRGN region, BOOL redraw)
{
    RECT bounds = {0};
    if (region && (GetRgnBox(region, &bounds) != 2 || bounds.left || bounds.top)) {
        SetLastError(50);
        return 0;
    }
    if (!SvNtUserComposition(hwnd, 4, bounds.right, bounds.bottom)) {
        SetLastError(IsWindow(hwnd) ? 50 : 1400);
        return 0;
    }
    if (region) DeleteObject(region);
    if (redraw) InvalidateRect(hwnd, NULL, TRUE);
    return 1;
}

USER32_API int GetWindowRgnBox(HWND hwnd, RECT *bounds)
{
    if (!bounds) return 0;
    UINT64 size = SvNtUserComposition(hwnd, 3, 0, 0);
    if (!size) return 0;
    *bounds = (RECT){0, 0, (LONG)size, (LONG)(size >> 32)};
    return 2;
}

USER32_API int GetWindowRgnEx(HWND hwnd, HRGN region, DWORD flags)
{
    RECT bounds;
    if (flags & ~1u) { SetLastError(87); return 0; }
    int type = GetWindowRgnBox(hwnd, &bounds);
    if (!type || !SetRectRgn(region, bounds.left, bounds.top, bounds.right, bounds.bottom))
        return 0;
    return type;
}

USER32_API int GetWindowRgn(HWND hwnd, HRGN region)
{
    return GetWindowRgnEx(hwnd, region, 0);
}

typedef struct {
    DWORD Attribute;
    void *Data;
    DWORD Size;
} SV_WINDOW_COMPOSITION_DATA;

USER32_API BOOL GetWindowCompositionInfo(HWND hwnd, DWORD *info)
{
    if (!SvNtUserComposition(hwnd, 0, (UINT_PTR)info, 0)) {
        SetLastError(IsWindow(hwnd) ? 87 : 1400);
        return FALSE;
    }
    return TRUE;
}

static BOOL window_composition_attribute(HWND hwnd, const SV_WINDOW_COMPOSITION_DATA *data,
                                         BOOL write)
{
    if (!IsWindow(hwnd)) { SetLastError(1400); return FALSE; }
    if (!data || !data->Data || data->Size < sizeof(DWORD)) {
        SetLastError(87);
        return FALSE;
    }
    if (!write && data->Attribute == 9) {
        if (data->Size < sizeof(RECT)) { SetLastError(87); return FALSE; }
        return GetWindowRect(hwnd, data->Data);
    }
    UINT64 result = SvNtUserComposition(hwnd, write ? 2 : 1, data->Attribute,
                                         write ? *(DWORD *)data->Data : 0);
    if (!result) { SetLastError(87); return FALSE; }
    if (!write) *(DWORD *)data->Data = (DWORD)result;
    return TRUE;
}

USER32_API BOOL SetWindowCompositionAttribute(HWND hwnd, const SV_WINDOW_COMPOSITION_DATA *data)
{ return window_composition_attribute(hwnd, data, TRUE); }

USER32_API BOOL GetWindowCompositionAttribute(HWND hwnd, SV_WINDOW_COMPOSITION_DATA *data)
{ return window_composition_attribute(hwnd, data, FALSE); }

/* GDI surfaces have no separate DX clip. The caller retains its GDI
 * clip unless an explicit region is returned. */
BOOL DwmGetDxRgn(HWND hwnd, DWORD flags, HRGN *out)
{
    if (!out || (flags & ~0x20u)) { SetLastError(87); return FALSE; }
    if (!IsWindow(hwnd)) { SetLastError(1400); return FALSE; }
    *out = NULL;
    return TRUE;
}

__declspec(dllimport) UINT64 SvNtUserLayeredAttributes(HWND, BOOL, UINT64);

USER32_API BOOL SetLayeredWindowAttributes(HWND hwnd, COLORREF key, BYTE alpha, DWORD flags)
{
    if (!IsWindow(hwnd)) { SetLastError(1400); return FALSE; }
    if (!(GetWindowLongW(hwnd, GWL_EXSTYLE) & 0x80000) || !flags || (flags & ~3u)) {
        SetLastError(87);
        return FALSE;
    }
    UINT64 attributes = key | ((UINT64)flags << 32) | ((UINT64)alpha << 40);
    return SvNtUserLayeredAttributes(hwnd, TRUE, attributes) != 0;
}

USER32_API BOOL GetLayeredWindowAttributes(HWND hwnd, COLORREF *key,
    BYTE *alpha, DWORD *flags)
{
    if (!IsWindow(hwnd)) {
        SetLastError(1400);
        return FALSE;
    }
    UINT64 attributes = SvNtUserLayeredAttributes(hwnd, FALSE, 0);
    if (!attributes) {
        SetLastError(87);
        return FALSE;
    }
    if (key) *key = (COLORREF)attributes;
    if (alpha) *alpha = (BYTE)(attributes >> 40);
    if (flags) *flags = (DWORD)(attributes >> 32) & 3u;
    return TRUE;
}

USER32_API BOOL UpdateLayeredWindow(HWND hwnd, HDC target, const POINT *position,
    const SIZE *size, HDC source, const POINT *origin, COLORREF key,
    const DWORD *blend, DWORD flags)
{
    (void)target;
    if (!IsWindow(hwnd)) { SetLastError(1400); return FALSE; }
    if (!(GetWindowLongW(hwnd, GWL_EXSTYLE) & 0x80000)) {
        SetLastError(87);
        return FALSE;
    }
    if (source && (flags == 0 || flags > 4 || ((flags & 2) && (!blend || (*blend & 0xfe00ffffu))) ||
                   SvNtUserLayeredAttributes(hwnd,FALSE,0))) {
        SetLastError(87);
        return FALSE;
    }
    if ((position || size) && !SetWindowPos(hwnd, NULL, position ? position->x : 0,
            position ? position->y : 0, size ? size->cx : 0, size ? size->cy : 0,
            SWP_NOACTIVATE | SWP_NOZORDER | (position ? 0 : SWP_NOMOVE) |
            (size ? 0 : SWP_NOSIZE)))
        return FALSE;
    if (!source) return TRUE;
    __declspec(dllimport) BOOL SvGdiUpdateLayer(HWND,HDC,int,int,DWORD,BOOL,COLORREF);
    return SvGdiUpdateLayer(hwnd,source,origin ? origin->x : 0,origin ? origin->y : 0,
                            (flags & 2) ? *blend : 0x00ff0000u,flags & 1,key);
}

typedef struct {
    DWORD Size;
    HDC Target;
    const POINT *Position;
    const SIZE *Dimensions;
    HDC Source;
    const POINT *Origin;
    COLORREF ColorKey;
    const DWORD *Blend;
    DWORD Flags;
    const RECT *Dirty;
} SV_UPDATELAYEREDWINDOWINFO;

USER32_API BOOL UpdateLayeredWindowIndirect(HWND hwnd,
    const SV_UPDATELAYEREDWINDOWINFO *info)
{
    if (!info || info->Size != sizeof(*info)) {
        SetLastError(87);
        return FALSE;
    }
    if (info->Dirty) {
        SetLastError(50);
        return FALSE;
    }
    DWORD flags = info->Flags;
    if ((flags & 8u) && info->Dimensions) { /* ULW_EX_NORESIZE */
        RECT rect;
        if (!GetWindowRect(hwnd, &rect)) return FALSE;
        if (rect.right - rect.left != info->Dimensions->cx ||
            rect.bottom - rect.top != info->Dimensions->cy) {
            SetLastError(87);
            return FALSE;
        }
    }
    return UpdateLayeredWindow(hwnd, info->Target, info->Position,
        info->Dimensions, info->Source, info->Origin, info->ColorKey,
        info->Blend, flags & ~8u);
}

USER32_API BOOL DrawFrameControl(HDC dc, RECT *rect, UINT type, UINT state)
{
    if (!dc || !rect || rect->left >= rect->right || rect->top >= rect->bottom)
        return FALSE;
    const UINT part = state & 0x1fu;
    if (!((type == 4 && (part == 0 || part == 4 || part == 0x10)) ||
          (type == 3 && part <= 3) || (type == 1 && part <= 4))) {
        SetLastError(50);
        return FALSE;
    }
    HBRUSH face = CreateSolidBrush(state & 0x200 ? 0x00c0c0c0 : 0x00e0e0e0);
    HBRUSH edge = CreateSolidBrush(0x00808080);
    HPEN pen = CreatePen(PS_SOLID, 1, state & 0x100 ? 0x00808080 : 0);
    if (!face || !edge || !pen) {
        if (face) DeleteObject(face);
        if (edge) DeleteObject(edge);
        if (pen) DeleteObject(pen);
        return FALSE;
    }
    BOOL painted = FillRect(dc, rect, face);
    HGDIOBJ previous = SelectObject(dc, pen);
    int middle_x = rect->left + (rect->right - rect->left) / 2;
    int middle_y = rect->top + (rect->bottom - rect->top) / 2;
    if (type == 4 && part == 4) {
        HGDIOBJ previous_brush = SelectObject(dc, face);
        painted = Ellipse(dc, rect->left, rect->top, rect->right, rect->bottom);
        if (state & 0x400) {
            HGDIOBJ radio_face = SelectObject(dc, GetStockObject(BLACK_BRUSH));
            Ellipse(dc, middle_x - 2, middle_y - 2, middle_x + 3, middle_y + 3);
            if (radio_face) SelectObject(dc, radio_face);
        }
        if (previous_brush) SelectObject(dc, previous_brush);
    } else {
        painted = FrameRect(dc, rect, edge) != 0 && painted;
        if (type == 4 && part == 0 && (state & 0x400)) {
            MoveToEx(dc, middle_x - 4, middle_y, NULL);
            LineTo(dc, middle_x - 1, middle_y + 3);
            LineTo(dc, middle_x + 4, middle_y - 3);
        } else if (type == 3) {
            static const int triangle[4][6] = {
                {-3, 2, 0, -2, 3, 2}, {-3, -2, 0, 2, 3, -2},
                {2, -3, -2, 0, 2, 3}, {-2, -3, 2, 0, -2, 3}
            };
            MoveToEx(dc, middle_x + triangle[part][0], middle_y + triangle[part][1], NULL);
            LineTo(dc, middle_x + triangle[part][2], middle_y + triangle[part][3]);
            LineTo(dc, middle_x + triangle[part][4], middle_y + triangle[part][5]);
        } else if (type == 1 && part == 0) {
            MoveToEx(dc, middle_x - 3, middle_y - 3, NULL);
            LineTo(dc, middle_x + 4, middle_y + 4);
            MoveToEx(dc, middle_x + 3, middle_y - 3, NULL);
            LineTo(dc, middle_x - 4, middle_y + 4);
        } else if (type == 1 && part == 1) {
            MoveToEx(dc, middle_x - 4, middle_y + 3, NULL);
            LineTo(dc, middle_x + 5, middle_y + 3);
        } else if (type == 1 && (part == 2 || part == 3)) {
            HGDIOBJ previous_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, middle_x - 4, middle_y - 3, middle_x + 5, middle_y + 4);
            if (previous_brush) SelectObject(dc, previous_brush);
        } else if (type == 1 && part == 4) {
            MoveToEx(dc, middle_x - 2, middle_y - 2, NULL);
            LineTo(dc, middle_x, middle_y - 4);
            LineTo(dc, middle_x + 3, middle_y - 2);
            LineTo(dc, middle_x, middle_y);
            SetPixel(dc, middle_x, middle_y + 3, 0);
        }
    }
    if (previous) SelectObject(dc, previous);
    DeleteObject(pen);
    DeleteObject(face);
    DeleteObject(edge);
    if (painted && (state & 0x2000)) {
        ++rect->left; ++rect->top; --rect->right; --rect->bottom;
    }
    return painted;
}

#include "User32Display.inc"

static WCHAR *ansi_resource(const char *text)
{
    if ((UINT_PTR)text <= 0xffff) return (WCHAR *)text;
    ULONG count = 1;
    while (text[count-1]) {
        if (count == 65535) { SetLastError(87); return NULL; }
        ++count;
    }
    WCHAR *wide = HeapAlloc(GetProcessHeap(),0,count * sizeof(WCHAR));
    if (!wide) { SetLastError(8); return NULL; }
    if (RtlMultiByteToUnicodeN(wide,count * sizeof(WCHAR),NULL,text,count) < 0) {
        HeapFree(GetProcessHeap(),0,wide);
        SetLastError(1113);
        return NULL;
    }
    return wide;
}

static void free_ansi_resource(WCHAR *text)
{
    if ((UINT_PTR)text > 0xffff) HeapFree(GetProcessHeap(),0,text);
}

USER32_API HICON LoadIconA(HINSTANCE instance, const char *name)
{
    WCHAR *wide = ansi_resource(name);
    HICON icon = wide ? LoadIconW(instance,wide) : NULL;
    free_ansi_resource(wide);
    return icon;
}

USER32_API ATOM RegisterClassA(const WNDCLASSW *cls)
{
    if (!cls) return 0;
    WNDCLASSW wide = *cls;
    WCHAR *name = ansi_resource((const char *)cls->lpszClassName);
    WCHAR *menu = ansi_resource((const char *)cls->lpszMenuName);
    wide.lpszClassName = name;
    wide.lpszMenuName = menu;
    ATOM atom = name && (menu || !cls->lpszMenuName) ? RegisterClassW(&wide) : 0;
    free_ansi_resource(menu);
    free_ansi_resource(name);
    return atom;
}

USER32_API HWND CreateWindowExA(DWORD ex, const char *cls, const char *caption,
    DWORD style, int x, int y, int width, int height, HWND parent, HMENU menu,
    HINSTANCE instance, void *param)
{
    WCHAR *name = ansi_resource(cls);
    WCHAR *title = ansi_resource(caption);
    HWND hwnd = NULL;
    if (name && (title || !caption))
        hwnd = CreateWindowExW(ex,name,title,style,x,y,width,height,parent,menu,instance,param);
    free_ansi_resource(title);
    free_ansi_resource(name);
    return hwnd;
}

USER32_API LONG SetWindowLongA(HWND hwnd, int index, LONG value)
{
    return SetWindowLongW(hwnd,index,value);
}
