#include "SvDisplay.h"
__declspec(dllimport) UINT64 NtUserClassLong(HWND hwnd, int index, LONG_PTR value, UINT write);
/* Compatibility APIs used by the Windows 7 calculator. The kernel owns
 * actual windows; this client-side table keeps the small pieces of USER state
 * the current native window ABI does not expose yet. */
__declspec(dllimport) UINT64 NtUserSetWindowLongPtr(HWND hwnd, int index, LONG_PTR value);
#include "../../../kernel/include/abi/UserHandles.h"
#define SV_USER_WINDOWS SV_USER_WINDOW_SLOTS
#define SV_USER_PROPS 8
#define GWL_STYLE       (-16)
#define GWL_EXSTYLE     (-20)
#define GWL_ID          (-12)
#define GWLP_HINSTANCE  (-6)
#define GWLP_HWNDPARENT  (-8)
#define GWLP_USERDATA   (-21)
#define GWLP_WNDPROC     (-4)
#define SPI_GETICONTITLELOGFONT 0x001f
#define SPI_GETWORKAREA  0x0030
#define SPI_GETHIGHCONTRAST 0x0066
#define CF_TEXT          1
#define CF_UNICODETEXT   13
__declspec(dllimport) int SvGdiDrawTextW(HDC dc, const WCHAR *text,
                                          int count, LPRECT rect, UINT format);

typedef struct { int Min, Max, Position; UINT Page; BOOL Enabled; } SV_SCROLL_STATE;

typedef struct {
    HWND Window, Parent;
    WCHAR ClassName[96], Title[160];
    DWORD Style, ExStyle, Id;
    DWORD HelpId;
    HINSTANCE Instance;
    HMENU Menu, SystemMenu;
    LONG_PTR Longs[8], ExtraLongs[8];
    WORD ClassWords[8];
    void *InputContext;
    BOOL InputAssigned;
    WCHAR *ThemeNames;
    UINT ThemeClasses;
    void *PropertyStore;
    void (*ReleaseStore)(void *);
    BOOL Used;
    RECT NormalRect;
    int ShowCmd;
    SV_SCROLL_STATE Scroll[2];
    struct { const WCHAR *Name; HANDLE Value; } Props[SV_USER_PROPS];
} SV_USER_WINDOW_STATE;
static SV_USER_WINDOW_STATE g_sv_windows[SV_USER_WINDOWS];

__declspec(dllimport) HANDLE GetProcessHeap(void);
__declspec(dllimport) BOOL HeapFree(HANDLE heap, DWORD flags, void *ptr);

static HANDLE g_sv_clipboard[32];
static BOOL g_sv_clipboard_open, clipboard_changed;
static HWND clipboard_viewer;
__declspec(dllimport) UINT64 NtUserGetAtomName(ATOM atom, WCHAR *buffer, UINT capacity);

static SV_USER_WINDOW_STATE *sv_user_state(HWND hwnd)
{
    if (!hwnd) return 0;
    SV_USER_WINDOW_STATE *free_slot = 0;
    for (UINT i = 0; i < SV_USER_WINDOWS; i++) {
        if (g_sv_windows[i].Used && g_sv_windows[i].Window == hwnd)
            return &g_sv_windows[i];
        /* A reused native slot has a new handle generation. Descendants can
         * be destroyed by the kernel without a client DestroyWindow call. */
        if(g_sv_windows[i].Used&&(((UINT_PTR)g_sv_windows[i].Window^(UINT_PTR)hwnd)&0xffff)==0)
            sv_user_forget_window(g_sv_windows[i].Window);
        if (!g_sv_windows[i].Used && !free_slot)
            free_slot = &g_sv_windows[i];
    }
    /* WM_NCCREATE/WM_CREATE arrive before CreateWindowExW returns. Create the
     * per-HWND record on first API access so GWLP_USERDATA and properties set
     * from those callbacks survive the later creation bookkeeping. */
    if (free_slot) {
        *free_slot = (SV_USER_WINDOW_STATE){0};
        free_slot->Window = hwnd;
        free_slot->Used = TRUE;
    }
    return free_slot;
}

/* The store belongs to the HWND generation, including when a parent
 * destroys its children. Only the owning thread can attach an object. */
USER32_API void *SvUserWindowStore(HWND hwnd, void *candidate, void (*release)(void *))
{
    if (!hwnd || NtUserQueryWindow(hwnd, 0) != GetCurrentThreadId()) return NULL;
    SV_USER_WINDOW_STATE *state = sv_user_state(hwnd);
    if (!state) return NULL;
    if (!state->PropertyStore && candidate && release) {
        state->PropertyStore = candidate;
        state->ReleaseStore = release;
    }
    return state->PropertyStore;
}

static void sv_user_record_window(HWND hwnd, const WCHAR *class_name,
                                  const WCHAR *title, DWORD style,
                                  DWORD ex_style, HWND parent, HMENU menu,
                                  HINSTANCE instance)
{
    SV_USER_WINDOW_STATE *state = sv_user_state(hwnd);
    if (!state) {
        for (UINT i = 0; i < SV_USER_WINDOWS; i++)
            if (!g_sv_windows[i].Used) { state = &g_sv_windows[i]; break; }
    }
    if (!state) return;
    /* Preserve fields (notably user data) written during synchronous
     * WM_NCCREATE/WM_CREATE callbacks before this function is reached. */
    state->Window = hwnd; state->Parent = parent;
    state->Style = style; state->ExStyle = ex_style;
    state->Id = (DWORD)(UINT_PTR)menu; state->Menu = menu;
    state->Instance = instance;
    state->Scroll[0].Max = state->Scroll[1].Max = 100;
    state->Scroll[0].Enabled = state->Scroll[1].Enabled = TRUE;
    state->Used = TRUE; state->ShowCmd = (style & WS_VISIBLE) ? SW_SHOW : SW_HIDE;
    if (IS_INTRESOURCE(class_name)) {
        /* Registered classes use the station atom table. Native controls
         * often pass RegisterClassW's atom directly to CreateWindowExW. */
        ATOM atom = (ATOM)NtUserClassLong(hwnd, -32 /* GCW_ATOM */, 0, 0);
        if (atom)
            NtUserGetAtomName(atom, state->ClassName,
                              sizeof(state->ClassName) / sizeof(state->ClassName[0]));
    } else {
        for (UINT i = 0; class_name[i] && i + 1 < 96; ++i)
            state->ClassName[i] = class_name[i];
    }
    for (UINT i = 0; title && title[i] && i + 1 < 160; i++)
        state->Title[i] = title[i];
    (void)NtUserGetWindowRect(hwnd, &state->NormalRect);
}

static BOOL sv_user_wide_equal(const WCHAR *a, const WCHAR *b)
{
    if (IS_INTRESOURCE(a) || IS_INTRESOURCE(b)) return a == b;
    for (;;) {
        WCHAR x = *a++, y = *b++;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return FALSE;
        if (!x) return TRUE;
    }
}

static int sv_user_long_slot(int index)
{
    switch (index) {
    case GWL_STYLE: return 0;
    case GWL_EXSTYLE: return 1;
    case GWL_ID: return 2;
    case GWLP_HINSTANCE: return 3;
    case GWLP_HWNDPARENT: return 4;
    case GWLP_USERDATA: return 5;
    case GWLP_WNDPROC: return 6;
    default: return -1;
    }
}

__declspec(dllimport) UINT64 SvNtUserGetWindowStyle(HWND window);
USER32_API LONG_PTR GetWindowLongPtrW(HWND hwnd, int index)
{
    /* ShowWindow and window-manager actions can change these flags without
     * updating this process's creation-time metadata. Query the owning state. */
    if (index == GWL_STYLE) return (LONG_PTR)SvNtUserGetWindowStyle(hwnd);
    /* The WNDPROC lives in win32k's shared window object. Windows created
     * by COM callbacks can reach this getter before client bookkeeping has
     * recorded their HWND, so always read the authoritative slot. */
    if (index == GWLP_WNDPROC || index == GWL_EXSTYLE) {
        extern UINT64 NtUserGetWindowLongPtr(HWND, int);
        return (LONG_PTR)NtUserGetWindowLongPtr(hwnd, index);
    }
    SV_USER_WINDOW_STATE *s = sv_user_state(hwnd);
    if(s && index>=0 && index<64 && !(index&7)) return s->ExtraLongs[index/8];
    int slot = sv_user_long_slot(index);
    if (!s || slot < 0) return 0;
    LONG_PTR result;
    switch (index) {
    case GWL_STYLE: result = s->Style; break;
    case GWL_EXSTYLE: result = s->ExStyle; break;
    case GWL_ID: result = s->Id; break;
    case GWLP_HINSTANCE: result = (LONG_PTR)s->Instance; break;
    case GWLP_HWNDPARENT: result = (LONG_PTR)s->Parent; break;
    default: result = s->Longs[slot]; break;
    }
    return result;
}

USER32_API LONG_PTR SetWindowLongPtrW(HWND hwnd, int index, LONG_PTR value)
{
    SV_USER_WINDOW_STATE *s = sv_user_state(hwnd);
    if(s && index>=0 && index<64 && !(index&7)) {LONG_PTR old=s->ExtraLongs[index/8];s->ExtraLongs[index/8]=value;return old;}
    int slot = sv_user_long_slot(index);
    if (!s || slot < 0) return 0;
    if (index == GWL_STYLE || index == GWL_EXSTYLE) {
        /* Wine sends mutable style data before the update and the applied
         * styles after it. Same-thread callbacks can change or destroy HWND. */
        struct { DWORD Old, New; } style = {
            (DWORD)GetWindowLongPtrW(hwnd, index), (DWORD)value
        };
        BOOL notify = NtUserQueryWindow(hwnd, 0) == GetCurrentThreadId();
        if (notify) {
            SendMessageW(hwnd, WM_STYLECHANGING, (WPARAM)(LONG_PTR)index, (LPARAM)&style);
            if (NtUserQueryWindow(hwnd, 0) != GetCurrentThreadId()) return 0;
        }
        LONG_PTR old = (LONG_PTR)NtUserSetWindowLongPtr(hwnd, index, style.New);
        style.Old = (DWORD)old;
        style.New = (DWORD)GetWindowLongPtrW(hwnd, index);
        if (index == GWL_STYLE) s->Style = style.New;
        else s->ExStyle = style.New;
        if (notify) {
            SendMessageW(hwnd, WM_STYLECHANGED, (WPARAM)(LONG_PTR)index, (LPARAM)&style);
        }
        return old;
    }
    LONG_PTR old = index == GWLP_WNDPROC ?
        (LONG_PTR)NtUserSetWindowLongPtr(hwnd, index, value) :
        GetWindowLongPtrW(hwnd, index);
    switch (index) {
    case GWL_ID: s->Id = (DWORD)value; break;
    case GWLP_HINSTANCE: s->Instance = (HINSTANCE)value; break;
    case GWLP_HWNDPARENT: s->Parent = (HWND)value; break;
    default: s->Longs[slot] = value; break;
    }
    return old;
}

USER32_API LONG GetWindowLongW(HWND hwnd, int index)
{ return (LONG)GetWindowLongPtrW(hwnd, index); }
USER32_API LONG SetWindowLongW(HWND hwnd, int index, LONG value)
{ return (LONG)SetWindowLongPtrW(hwnd, index, value); }

USER32_API BOOL IsWindow(HWND window);
USER32_API BOOL EnableWindow(HWND hwnd, BOOL enable)
{
    if (!IsWindow(hwnd)) return FALSE;
    DWORD style = (DWORD)SvNtUserGetWindowStyle(hwnd);
    BOOL disabled = (style & WS_DISABLED) != 0;
    if (disabled == !enable) return disabled;
    if (!enable) SendMessageW(hwnd, 0x001f /* WM_CANCELMODE */, 0, 0);
    SetWindowLongPtrW(hwnd, GWL_STYLE, enable ? style & ~WS_DISABLED : style | WS_DISABLED);
    SendMessageW(hwnd, WM_ENABLE, enable != 0, 0);
    return disabled;
}
USER32_API BOOL IsWindowEnabled(HWND hwnd)
{
    return IsWindow(hwnd) && !(SvNtUserGetWindowStyle(hwnd) & WS_DISABLED);
}
USER32_API BOOL SetWindowContextHelpId(HWND hwnd,DWORD help_id)
{ SV_USER_WINDOW_STATE *s=sv_user_state(hwnd);if(!s)return FALSE;s->HelpId=help_id;return TRUE; }
USER32_API DWORD GetWindowContextHelpId(HWND hwnd)
{ SV_USER_WINDOW_STATE *s=sv_user_state(hwnd);return s?s->HelpId:0; }
USER32_API BOOL ShowOwnedPopups(HWND owner,BOOL show)
{
    if(!owner||!NtUserGetWindowRect(owner,0)){SetLastError(1400);return FALSE;}
    for(UINT i=0;i<SV_USER_WINDOWS;i++){
        SV_USER_WINDOW_STATE *s=&g_sv_windows[i];
        if(s->Used&&s->Parent==owner&&(s->Style&WS_POPUP))
            ShowWindow(s->Window,show?SW_SHOW:SW_HIDE);
    }
    return TRUE;
}

#include "User32Characters.inc"

USER32_API const char *CharNextA(const char *text)
{
    if (!text || !*text) return (char *)text;
    unsigned char c = (unsigned char)*text;
    if (((c >= 0x81 && c <= 0x9f) || (c >= 0xe0 && c <= 0xfc)) && text[1])
        return text + 2;
    return text + 1;
}

USER32_API BOOL OpenClipboard(HWND owner)
{ (void)owner; if (g_sv_clipboard_open) return FALSE; g_sv_clipboard_open = TRUE; return TRUE; }
USER32_API BOOL CloseClipboard(void)
{
    if (!g_sv_clipboard_open) return FALSE;
    g_sv_clipboard_open = FALSE;
    if (clipboard_changed) {
        clipboard_changed = FALSE;
        if (clipboard_viewer) SendMessageW(clipboard_viewer, 0x308, 0, 0);
    }
    return TRUE;
}
USER32_API HWND GetClipboardViewer(void)
{
    if (clipboard_viewer && !IsWindow(clipboard_viewer)) clipboard_viewer = NULL;
    return clipboard_viewer;
}
USER32_API HWND SetClipboardViewer(HWND window)
{
    if (!IsWindow(window)) { SetLastError(1400); return NULL; }
    HWND previous = GetClipboardViewer();
    if (previous == window) { SetLastError(87); return NULL; }
    clipboard_viewer = window;
    SendMessageW(window, 0x308, 0, 0);
    SetLastError(0);
    return previous;
}
USER32_API BOOL ChangeClipboardChain(HWND remove, HWND next)
{
    if (!remove || remove == next) { SetLastError(87); return FALSE; }
    if (clipboard_viewer == remove) { clipboard_viewer = next; return TRUE; }
    HWND first = GetClipboardViewer();
    if (!first) return FALSE;
    SendMessageW(first, 0x30d, (WPARAM)remove, (LPARAM)next);
    return TRUE;
}
USER32_API BOOL EmptyClipboard(void)
{ if (!g_sv_clipboard_open) return FALSE; clipboard_changed = TRUE; for (UINT i=0;i<32;i++) g_sv_clipboard[i]=0; return TRUE; }
USER32_API BOOL IsClipboardFormatAvailable(UINT format)
{ return format < 32 && g_sv_clipboard[format] != 0; }
USER32_API int CountClipboardFormats(void)
{ int count=0;for(UINT i=0;i<32;i++)if(g_sv_clipboard[i])count++;return count; }
USER32_API HANDLE GetClipboardData(UINT format)
{ return g_sv_clipboard_open && format < 32 ? g_sv_clipboard[format] : 0; }
USER32_API HANDLE SetClipboardData(UINT format, HANDLE data)
{ if (!g_sv_clipboard_open || format >= 32 || !data) return 0; g_sv_clipboard[format]=data; clipboard_changed = TRUE; return data; }

static BOOL power_remove(HWND window, HANDLE cookie);
#include "User32Menus.inc"
#include "User32Scroll.inc"

USER32_API BOOL BringWindowToTop(HWND hwnd)
{
    if (!SetWindowPos(hwnd, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE))
        return FALSE;
    SetActiveWindow(hwnd);
    return TRUE;
}

USER32_API BOOL SetForegroundWindow(HWND hwnd)
{
    __declspec(dllimport) UINT64 SvNtUserSetForegroundWindow(HWND);
    return SvNtUserSetForegroundWindow(hwnd) != 0;
}
USER32_API HWND GetAncestor(HWND hwnd, UINT flags)
{
    HWND parent = (HWND)(UINT_PTR)NtUserGetAncestor(hwnd, flags);
    if (parent || flags != 1 /* GA_PARENT */ || !IsWindow(hwnd))
        return parent;
    HWND desktop = GetDesktopWindow();
    return hwnd == desktop ? NULL : desktop;
}
#include "User32WindowBatch.inc"
#include "User32Power.inc"

USER32_API DWORD GetMessageExtraInfo(void) { return 0; }
#include "User32Accelerators.inc"
USER32_API BOOL IsDialogMessageW(HWND dialog, MSG *message)
{ (void)dialog;(void)message; return FALSE; }

USER32_API int GetClassNameW(HWND hwnd, WCHAR *buffer, int capacity)
{
    if (!buffer || capacity <= 0 || !IsWindow(hwnd)) return 0;
    SV_USER_WINDOW_STATE *s=sv_user_state(hwnd);
    if (!s || !s->ClassName[0]) {
        /* Creation callbacks can query the class before the HWND is recorded. */
        ATOM atom = (ATOM)NtUserClassLong(hwnd, -32 /* GCW_ATOM */, 0, 0);
        return atom ? (int)NtUserGetAtomName(atom, buffer, (UINT)capacity) : 0;
    }
    int n=0; while(s->ClassName[n] && n+1<capacity){buffer[n]=s->ClassName[n];n++;}
    buffer[n]=0; return n;
}
typedef struct { USHORT length, maximum; const WCHAR *buffer; } SV_FIND_NAME;
__declspec(dllimport) UINT64 NtUserFindWindowEx(HWND,HWND,const SV_FIND_NAME *,
                                                const SV_FIND_NAME *,DWORD);
USER32_API HWND FindWindowExW(HWND parent, HWND after, const WCHAR *class_name,
                               const WCHAR *title)
{
    SV_FIND_NAME cls = {0,0,class_name}, text = {0,0,title};
    if (class_name && !IS_INTRESOURCE(class_name)) {
        int n = sv_wcslen(class_name);
        if (n > 32766) return NULL;
        cls.length = n*2;
        cls.maximum = cls.length+2;
    }
    if (title) {
        int n = sv_wcslen(title);
        if (n > 32766) return NULL;
        text.length = n*2;
        text.maximum = text.length+2;
    }
    return (HWND)(UINT_PTR)NtUserFindWindowEx(parent,after,class_name ? &cls : NULL,
                                              title ? &text : NULL,0);
}
USER32_API HWND FindWindowW(const WCHAR *class_name, const WCHAR *title)
{ return FindWindowExW(NULL,NULL,class_name,title); }

USER32_API HWND GetTopWindow(HWND parent)
{
    return GetWindow(parent,5); /* GW_CHILD */
}
__declspec(dllimport) UINT64 SvNtUserSetParent(HWND, HWND, HWND *);

USER32_API HWND SetParent(HWND child, HWND parent)
{
    HWND previous;
    DWORD error = (DWORD)SvNtUserSetParent(child, parent, &previous);
    if (error) {
        SetLastError(error);
        return NULL;
    }
    SV_USER_WINDOW_STATE *state = sv_user_state(child);
    if (state) state->Parent = parent;
    return previous;
}
static HWND g_sv_locked_window;
USER32_API BOOL LockWindowUpdate(HWND window)
{
    if(!window){g_sv_locked_window=0;return TRUE;}
    if(g_sv_locked_window&&g_sv_locked_window!=window)return FALSE;
    g_sv_locked_window=window;return TRUE;
}
USER32_API LRESULT DefFrameProcW(HWND frame,HWND client,UINT message,WPARAM wp,LPARAM lp)
{
    (void)client;return DefWindowProcW(frame,message,wp,lp);
}
USER32_API LRESULT DefMDIChildProcW(HWND child,UINT message,WPARAM wp,LPARAM lp)
{
    return DefWindowProcW(child,message,wp,lp);
}
USER32_API BOOL TranslateMDISysAccel(HWND client,MSG *message)
{
    (void)client;(void)message;return FALSE;
}
USER32_API BOOL InvertRect(HDC dc,const RECT *rect)
{
    return dc&&rect&&PatBlt(dc,rect->left,rect->top,rect->right-rect->left,
                            rect->bottom-rect->top,0x005a0049u);
}
/* Keep both strings owned by the HWND. An empty class list suppresses
 * theming, whereas a NULL list restores the caller's class choice. */
USER32_API BOOL SvSetThemeNames(HWND hwnd, const WCHAR *app, const WCHAR *classes)
{
    if (!IsWindow(hwnd)) return FALSE;
    SV_USER_WINDOW_STATE *s = sv_user_state(hwnd);
    if (!s) return FALSE;
    UINT a = app ? sv_wcslen(app) + 1 : 0;
    UINT c = classes ? sv_wcslen(classes) + 1 : 0;
    if (a > 256 || c > 256) return FALSE;
    WCHAR *names = NULL;
    if (a || c) {
        names = HeapAlloc(GetProcessHeap(), 0, (a+c)*sizeof(WCHAR));
        if (!names) return FALSE;
        for (UINT i=0; i<a; ++i) names[i]=app[i];
        for (UINT i=0; i<c; ++i) names[a+i]=classes[i];
    }
    WCHAR *old = s->ThemeNames;
    s->ThemeNames = names;
    s->ThemeClasses = c ? a+1 : 0;
    if (old) HeapFree(GetProcessHeap(),0,old);
    SendMessageW(hwnd,0x031a /* WM_THEMECHANGED */,0,0);
    return TRUE;
}

USER32_API BOOL SvGetThemeClasses(HWND hwnd, WCHAR *classes)
{
    if (!classes || !IsWindow(hwnd)) return FALSE;
    SV_USER_WINDOW_STATE *s = sv_user_state(hwnd);
    if (!s || !s->ThemeClasses) return FALSE;
    const WCHAR *src = s->ThemeNames + s->ThemeClasses - 1;
    while ((*classes++ = *src++)) {}
    return TRUE;
}

USER32_API BOOL SetPropW(HWND hwnd, const WCHAR *name, HANDLE value)
{
    SV_USER_WINDOW_STATE *state = sv_user_state(hwnd);
    if (!state || !name) return FALSE;
    UINT slot = SV_USER_PROPS;
    for (UINT i = 0; i < SV_USER_PROPS; ++i) {
        if (!state->Props[i].Name) {
            if (slot == SV_USER_PROPS) slot = i;
        } else if (sv_user_wide_equal(state->Props[i].Name, name)) {
            state->Props[i].Value = value;
            return TRUE;
        }
    }
    if (slot == SV_USER_PROPS) return FALSE;
    if (!IS_INTRESOURCE(name)) {
        UINT length = 0;
        while (name[length]) ++length;
        WCHAR *copy = HeapAlloc(GetProcessHeap(), 0,
                                ((ULONG_PTR)length + 1) * sizeof(*copy));
        if (!copy) return FALSE;
        for (UINT i = 0; i <= length; ++i) copy[i] = name[i];
        name = copy;
    }
    state->Props[slot].Name = name;
    state->Props[slot].Value = value;
    return TRUE;
}
USER32_API HANDLE GetPropW(HWND hwnd,const WCHAR *name)
{
    SV_USER_WINDOW_STATE *s=sv_user_state(hwnd);if(!s||!name)return 0;
    for(UINT i=0;i<SV_USER_PROPS;i++)if(s->Props[i].Name&&sv_user_wide_equal(s->Props[i].Name,name))return s->Props[i].Value;
    return 0;
}
USER32_API HANDLE RemovePropW(HWND hwnd,const WCHAR *name)
{
    SV_USER_WINDOW_STATE *state = sv_user_state(hwnd);
    if (!state || !name) return 0;
    for (UINT i = 0; i < SV_USER_PROPS; ++i) {
        const WCHAR *stored = state->Props[i].Name;
        if (!stored || !sv_user_wide_equal(stored, name)) continue;
        HANDLE value = state->Props[i].Value;
        state->Props[i].Name = 0;
        state->Props[i].Value = 0;
        if (!IS_INTRESOURCE(stored)) HeapFree(GetProcessHeap(), 0, (void *)stored);
        return value;
    }
    return 0;
}
USER32_API WORD GetClassWord(HWND hwnd, int index)
{ SV_USER_WINDOW_STATE *s=sv_user_state(hwnd); return s&&index>=0&&index<8?s->ClassWords[index]:0; }
USER32_API WORD SetClassWord(HWND hwnd, int index, WORD value)
{ SV_USER_WINDOW_STATE *s=sv_user_state(hwnd); if(!s||index<0||index>=8)return 0; WORD old=s->ClassWords[index];s->ClassWords[index]=value;return old; }
USER32_API LONG_PTR GetClassLongPtrW(HWND hwnd, int index)
{ return (LONG_PTR)NtUserClassLong(hwnd,index,0,0); }
USER32_API LONG_PTR SetClassLongPtrW(HWND hwnd, int index, LONG_PTR value)
{
    if (index == -14 || index == -34) publish_class_icon((HICON)value);
    return (LONG_PTR)NtUserClassLong(hwnd,index,value,1);
}
USER32_API LONG GetClassLongW(HWND hwnd, int index)
{ return (LONG)GetClassLongPtrW(hwnd,index); }
USER32_API LONG SetClassLongW(HWND hwnd, int index, LONG value)
{ return (LONG)SetClassLongPtrW(hwnd,index,value); }

typedef struct { UINT Length, Flags, ShowCmd; POINT MinPosition, MaxPosition; RECT NormalPosition; } SV_WINDOWPLACEMENT;
USER32_API BOOL GetWindowPlacement(HWND hwnd, SV_WINDOWPLACEMENT *placement)
{
    if (!IsWindow(hwnd) || !placement || placement->Length != sizeof(*placement)) return FALSE;
    SV_USER_WINDOW_STATE *s = sv_user_state(hwnd);
    DWORD style = (DWORD)SvNtUserGetWindowStyle(hwnd);
    placement->Flags = 0;
    placement->MinPosition = (POINT){-1, -1};
    placement->MaxPosition = (POINT){-1, -1};
    placement->ShowCmd = (style & 0x20000000u) ? SW_SHOWMINIMIZED :
                         (style & 0x01000000u) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    if (placement->ShowCmd == SW_SHOWNORMAL || !s)
        return GetWindowRect(hwnd, &placement->NormalPosition);
    placement->NormalPosition = s->NormalRect;
    return TRUE;
}
USER32_API BOOL SetWindowPlacement(HWND hwnd, const SV_WINDOWPLACEMENT *placement)
{
    SV_USER_WINDOW_STATE *s=sv_user_state(hwnd); if(!s||!placement||placement->Length<sizeof(*placement))return FALSE;
    s->NormalRect=placement->NormalPosition;s->ShowCmd=(int)placement->ShowCmd;
    return SetWindowPos(hwnd,0,s->NormalRect.left,s->NormalRect.top,
       s->NormalRect.right-s->NormalRect.left,s->NormalRect.bottom-s->NormalRect.top,0);
}
USER32_API BOOL GetProcessDefaultLayout(DWORD *layout)
{ if(!layout)return FALSE;*layout=0;return TRUE; }

USER32_API BOOL IsRectEmpty(const RECT *rect)
{
    return !rect || rect->left >= rect->right || rect->top >= rect->bottom;
}

USER32_API BOOL UnionRect(LPRECT dst, const RECT *a, const RECT *b)
{
    if (!dst || !a || !b) return FALSE;
    RECT result = {0, 0, 0, 0};
    BOOL empty_a = IsRectEmpty(a), empty_b = IsRectEmpty(b);
    if (!empty_a && !empty_b) {
        result.left = a->left < b->left ? a->left : b->left;
        result.top = a->top < b->top ? a->top : b->top;
        result.right = a->right > b->right ? a->right : b->right;
        result.bottom = a->bottom > b->bottom ? a->bottom : b->bottom;
    } else if (!empty_a) result = *a;
    else if (!empty_b) result = *b;
    *dst = result;
    return !empty_a || !empty_b;
}

USER32_API BOOL SetRect(LPRECT rect, int left, int top, int right, int bottom)
{
    if (!rect) return FALSE;
    *rect = (RECT){left, top, right, bottom};
    return TRUE;
}

USER32_API BOOL OffsetRect(LPRECT rect, int dx, int dy)
{ if(!rect)return FALSE;rect->left+=dx;rect->right+=dx;rect->top+=dy;rect->bottom+=dy;return TRUE; }
USER32_API BOOL CopyRect(LPRECT dst, const RECT *src)
{ if(!dst||!src)return FALSE;*dst=*src;return TRUE; }
USER32_API BOOL EqualRect(const RECT *a, const RECT *b)
{ return a&&b&&a->left==b->left&&a->top==b->top&&a->right==b->right&&a->bottom==b->bottom; }
USER32_API BOOL IntersectRect(LPRECT dst, const RECT *a, const RECT *b)
{
    if(!dst||!a||!b)return FALSE;dst->left=a->left>b->left?a->left:b->left;
    dst->top=a->top>b->top?a->top:b->top;dst->right=a->right<b->right?a->right:b->right;
    dst->bottom=a->bottom<b->bottom?a->bottom:b->bottom;
    if(dst->right<=dst->left||dst->bottom<=dst->top){*dst=(RECT){0};return FALSE;}return TRUE;
}
USER32_API BOOL InflateRect(LPRECT rect, int dx, int dy)
{ if(!rect)return FALSE;rect->left-=dx;rect->right+=dx;rect->top-=dy;rect->bottom+=dy;return TRUE; }
USER32_API BOOL SetRectEmpty(LPRECT rect)
{ if(!rect)return FALSE;*rect=(RECT){0,0,0,0};return TRUE; }

/* Bounds of the remainder, following Wine user32's SubtractRect. */
USER32_API BOOL SubtractRect(LPRECT destination, const RECT *source,
                            const RECT *removed)
{
    if (!destination) return FALSE;
    if (IsRectEmpty(source)) {
        SetRectEmpty(destination);
        return FALSE;
    }

    RECT result = *source;
    RECT overlap;
    if (IntersectRect(&overlap, source, removed)) {
        if (EqualRect(&overlap, source)) {
            SetRectEmpty(destination);
            return FALSE;
        }
        if (overlap.top == source->top && overlap.bottom == source->bottom) {
            if (overlap.left == source->left) result.left = overlap.right;
            if (overlap.right == source->right) result.right = overlap.left;
        } else if (overlap.left == source->left && overlap.right == source->right) {
            if (overlap.top == source->top) result.top = overlap.bottom;
            if (overlap.bottom == source->bottom) result.bottom = overlap.top;
        }
    }
    *destination = result;
    return TRUE;
}
USER32_API BOOL PtInRect(const RECT *rect, POINT point)
{ return rect&&!IsRectEmpty(rect)&&point.x>=rect->left&&point.x<rect->right&&point.y>=rect->top&&point.y<rect->bottom; }
USER32_API DWORD GetTabbedTextExtentW(HDC dc,const WCHAR *text,int count,
                                      int tab_count,const int *tabs)
{
    if(!dc||!text||count<0||tab_count<0||(tab_count&&!tabs))return 0;
    TEXTMETRICW metrics={0};GetTextMetricsW(dc,&metrics);
    int default_tab=metrics.tmAveCharWidth*8;if(default_tab<1)default_tab=8;
    int x=0,max_x=0,lines=1,start=0,index=0;
    for(int i=0;i<=count;i++){
        WCHAR c=i<count?text[i]:0;
        if(c!='\t'&&c!='\n'&&c!='\r'&&c!=0)continue;
        if(i>start){SIZE extent={0,0};GetTextExtentPoint32W(dc,text+start,i-start,&extent);x+=extent.cx;}
        if(c=='\t'){
            int next=0;while(index<tab_count&&tabs[index]<=x)index++;
            if(index<tab_count)next=tabs[index++];
            if(next<=x)next=((x/default_tab)+1)*default_tab;
            x=next;start=i+1;
        }else if(c=='\n'||c==0){if(x>max_x)max_x=x;x=0;lines++;start=i+1;index=0;}
        else start=i+1;
    }
    if(max_x>65535)max_x=65535;int height=metrics.tmHeight*lines;
    if(height>65535)height=65535;
    return (DWORD)((WORD)max_x)|((DWORD)(WORD)height<<16);
}
USER32_API DWORD GetTabbedTextExtentA(HDC dc,const char *text,int count,
                                      int tab_count,const int *tabs)
{
    if(!text)return 0;if(count<0){count=0;while(text[count])count++;}
    if(count>1023)return 0;WCHAR wide[1024];
    for(int i=0;i<count;i++)wide[i]=(unsigned char)text[i];
    return GetTabbedTextExtentW(dc,wide,count,tab_count,tabs);
}
USER32_API DWORD TabbedTextOutW(HDC dc,int x,int y,const WCHAR *text,int count,
                                int tab_count,const int *tabs,int tab_origin)
{
    if(!dc||!text||count<0||tab_count<0||(tab_count&&!tabs))return 0;
    TEXTMETRICW metrics={0};GetTextMetricsW(dc,&metrics);
    int start=0,at=x,max_width=0,lines=1,tab_index=0;
    for(int i=0;i<=count;i++){
        WCHAR c=i<count?text[i]:0;
        if(c!='\t'&&c!='\n'&&c!='\r'&&c!=0)continue;
        if(i>start){SIZE extent={0,0};GetTextExtentPoint32W(dc,text+start,i-start,&extent);TextOutW(dc,at,y,text+start,i-start);at+=extent.cx;}
        if(c=='\t'){
            int relative=at-tab_origin,next=0;
            while(tab_index<tab_count&&tabs[tab_index]<=relative)tab_index++;
            if(tab_index<tab_count)next=tab_origin+tabs[tab_index++];
            if(next<=at)next=tab_origin+((relative/(metrics.tmAveCharWidth*8+1))+1)*(metrics.tmAveCharWidth*8+1);
            at=next;start=i+1;
        }else if(c=='\n'||c==0){if(at-x>max_width)max_width=at-x;at=x;y+=metrics.tmHeight;lines++;start=i+1;tab_index=0;}
        else start=i+1;
    }
    return (DWORD)(WORD)max_width|((DWORD)(WORD)(lines*metrics.tmHeight)<<16);
}
typedef BOOL (*SV_GRAYSTRINGPROC)(HDC,LPARAM,int);
USER32_API BOOL GrayStringW(HDC dc,HBRUSH brush,SV_GRAYSTRINGPROC draw,
                            LPARAM data,int count,int x,int y,int width,int height)
{
    (void)brush;(void)x;(void)y;(void)width;(void)height;
    return draw?draw(dc,data,count):FALSE;
}
__declspec(dllimport) UINT64 NtUserMapWindowPoints(HWND,HWND,POINT*,UINT);
USER32_API int MapWindowPoints(HWND from, HWND to, POINT *points, UINT count)
{ return (int)NtUserMapWindowPoints(from,to,points,count); }

__declspec(dllimport) UINT64 SvNtUserGetCursorPos(POINT *point);
__declspec(dllimport) UINT64 SvNtUserChildWindowFromPoint(HWND parent, LONG x, LONG y);

USER32_API BOOL GetCursorPos(POINT *point)
{
    return SvNtUserGetCursorPos(point) != 0;
}

USER32_API BOOL ScreenToClient(HWND hwnd, POINT *point)
{
    RECT client;
    if (!point || !GetClientRect(hwnd, &client)) return FALSE;
    MapWindowPoints(0, hwnd, point, 1);
    return TRUE;
}

USER32_API BOOL ClientToScreen(HWND hwnd, POINT *point)
{
    RECT client;
    if (!point || !GetClientRect(hwnd, &client)) return FALSE;
    MapWindowPoints(hwnd, 0, point, 1);
    return TRUE;
}

USER32_API HWND ChildWindowFromPoint(HWND parent, POINT point)
{
    return (HWND)(UINT_PTR)SvNtUserChildWindowFromPoint(parent, point.x, point.y);
}

__declspec(dllimport) UINT64 SvNtUserChildWindowFromPointEx(HWND parent,
                                                          LONG x, LONG y, UINT flags);
USER32_API HWND ChildWindowFromPointEx(HWND parent, POINT point, UINT flags)
{
    return (HWND)(UINT_PTR)SvNtUserChildWindowFromPointEx(parent, point.x, point.y, flags);
}

USER32_API HWND RealChildWindowFromPoint(HWND parent, POINT point)
{
    return ChildWindowFromPointEx(parent,point,1|4); /* CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT */
}
USER32_API BOOL GetComboBoxInfo(HWND hwnd,void *info)
{
    return info && SendMessageW(hwnd,0x164,0,(LPARAM)info)!=0;
}
USER32_API UINT RealGetWindowClassW(HWND hwnd,WCHAR *name,UINT capacity)
{
    return GetClassNameW(hwnd,name,(int)capacity);
}
/* Svindows currently uses a single unscaled desktop coordinate space. */
USER32_API BOOL GetPhysicalCursorPos(POINT *point) { return GetCursorPos(point); }
USER32_API HWND WindowFromPhysicalPoint(POINT point) { return WindowFromPoint(point); }
USER32_API BOOL LogicalToPhysicalPoint(HWND hwnd,POINT *point)
{
    RECT r;
    return point && GetWindowRect(hwnd,&r) && point->x>=r.left && point->x<=r.right &&
           point->y>=r.top && point->y<=r.bottom;
}
USER32_API BOOL PhysicalToLogicalPoint(HWND hwnd,POINT *point)
{
    return LogicalToPhysicalPoint(hwnd,point);
}

__declspec(dllimport) UINT64 SvNtUserAppBar(DWORD, void *);
USER32_API UINT_PTR SvUserAppBar(DWORD message, void *data)
{
    return SvNtUserAppBar(message, data);
}

typedef struct { DWORD Size; RECT Monitor, Work; DWORD Flags; } SV_MONITORINFO;
USER32_API HANDLE MonitorFromWindow(HWND hwnd, DWORD flags)
{ (void)flags;return sv_user_state(hwnd)?(HANDLE)1:0; }
USER32_API HANDLE MonitorFromRect(const RECT *rect, DWORD flags)
{ (void)rect;(void)flags;return (HANDLE)1; }
static const WCHAR display_name[] = L"\\\\.\\DISPLAY1";

static BOOL primary_display(const WCHAR *name)
{
    for (UINT i = 0; i < sizeof(display_name)/sizeof(WCHAR); i++) {
        WCHAR c = name[i];
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (c != display_name[i]) return FALSE;
    }
    return TRUE;
}

static void display_copy(WCHAR *dst, const WCHAR *src)
{
    while ((*dst++ = *src++)) {}
}

/* The framebuffer exposes one adapter and one attached monitor. Respect
 * older DISPLAY_DEVICEW sizes by returning only complete fields. */
USER32_API BOOL EnumDisplayDevicesW(const WCHAR *name, DWORD index,
                                   SV_DISPLAY_DEVICEW *out, DWORD flags)
{
    if (!out || out->cb < sizeof(DWORD) || index || (name && !primary_display(name)))
        return FALSE;
#define HAS_FIELD(field) (out->cb >= __builtin_offsetof(SV_DISPLAY_DEVICEW, field) + sizeof(out->field))
    if (HAS_FIELD(DeviceName))
        display_copy(out->DeviceName, name ? L"\\\\.\\DISPLAY1\\Monitor0" : display_name);
    if (HAS_FIELD(DeviceString))
        display_copy(out->DeviceString, name ? L"" SV_MONITOR_DESCRIPTION : L"" SV_FRAMEBUFFER_DESCRIPTION);
    if (HAS_FIELD(StateFlags))
        out->StateFlags = name ? 3u : 5u;
    if (HAS_FIELD(DeviceID)) {
        const WCHAR *id = name ? L"MONITOR\\Default_Monitor\\" SV_MONITOR_CLASS_ID "\\0000" : L"ROOT\\DISPLAY";
        display_copy(out->DeviceID, (flags & 1) ? (name ? SV_MONITOR_INTERFACE : SV_DISPLAY_INTERFACE) : id);
    }
    if (HAS_FIELD(DeviceKey))
        display_copy(out->DeviceKey, name ? L"" SV_MONITOR_KEY : L"" SV_VIDEO_KEY);
#undef HAS_FIELD
    return TRUE;
}

USER32_API BOOL EnumDisplaySettingsExW(const WCHAR *name, DWORD index,
                                      SV_DEVMODEW *mode, DWORD flags)
{
    (void)flags;
    if (!mode || mode->dmSize < __builtin_offsetof(SV_DEVMODEW, trailing) ||
        (name && *name && !primary_display(name)) ||
        (index && index != (DWORD)-1 && index != (DWORD)-2))
        return FALSE;
    int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
    if (width <= 0 || height <= 0) return FALSE;
    WORD size = mode->dmSize < sizeof(*mode) ? mode->dmSize : sizeof(*mode);
    for (UINT i = 0; i < size; i++) ((volatile BYTE *)mode)[i] = 0;
    mode->dmSize = size;
    mode->dmSpecVersion = 0x401;
    display_copy(mode->dmDeviceName, display_name);
    /* DM_POSITION | DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT */
    mode->dmFields = 0x001c0020;
    mode->dmBitsPerPel = 32;
    mode->dmPelsWidth = width;
    mode->dmPelsHeight = height;
    mode->dmDisplayFrequency = 60;
    mode->dmFields |= 0x00400000u;
    return TRUE;
}

USER32_API BOOL EnumDisplaySettingsW(const WCHAR *name, DWORD index, SV_DEVMODEW *mode)
{
    return EnumDisplaySettingsExW(name, index, mode, 0);
}

USER32_API BOOL GetMonitorInfoW(HANDLE monitor, SV_MONITORINFO *info)
{
    if(!monitor||!info||info->Size<sizeof(*info))return FALSE;
    info->Monitor = (RECT){0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (info->Size >= sizeof(*info) + 32 * sizeof(WCHAR))
        display_copy((WCHAR *)(info + 1), display_name);
    info->Flags = 1;
    return SvNtUserAppBar((DWORD)-1, &info->Work) != 0;
}
typedef struct {
    UINT Size;
    int BorderWidth, ScrollWidth, ScrollHeight, CaptionWidth, CaptionHeight;
    LOGFONTW CaptionFont;
    int SmallCaptionWidth, SmallCaptionHeight;
    LOGFONTW SmallCaptionFont;
    int MenuWidth, MenuHeight;
    LOGFONTW MenuFont, StatusFont, MessageFont;
    int PaddedBorderWidth;
} SV_NONCLIENTMETRICS_W;

_Static_assert(sizeof(SV_NONCLIENTMETRICS_W) == 504, "NONCLIENTMETRICSW layout");

typedef struct {
    BYTE Fields[__builtin_offsetof(LOGFONTW, lfFaceName)];
    char FaceName[32];
} SV_METRICS_LOGFONT_A;

typedef struct {
    UINT Size;
    int BorderWidth, ScrollWidth, ScrollHeight, CaptionWidth, CaptionHeight;
    SV_METRICS_LOGFONT_A CaptionFont;
    int SmallCaptionWidth, SmallCaptionHeight;
    SV_METRICS_LOGFONT_A SmallCaptionFont;
    int MenuWidth, MenuHeight;
    SV_METRICS_LOGFONT_A MenuFont, StatusFont, MessageFont;
    int PaddedBorderWidth;
} SV_NONCLIENTMETRICS_A;

_Static_assert(sizeof(SV_NONCLIENTMETRICS_A) == 344, "NONCLIENTMETRICSA layout");

static void sv_metrics_font_to_ansi(SV_METRICS_LOGFONT_A *out, const LOGFONTW *font)
{
    for (UINT i = 0; i < sizeof(out->Fields); ++i)
        out->Fields[i] = ((const BYTE *)font)[i];

    ULONG bytes = 0;
    RtlUnicodeToMultiByteN(out->FaceName, sizeof(out->FaceName) - 1, &bytes,
                           font->lfFaceName, sizeof(font->lfFaceName));
    out->FaceName[bytes] = '\0';
}

static LOGFONTW sv_default_ui_font(void)
{
    return (LOGFONTW){.lfHeight = -12, .lfWeight = 400, .lfCharSet = 1,
                      .lfFaceName = L"Segoe UI"};
}

static BOOL sv_get_nonclient_metrics(SV_NONCLIENTMETRICS_W *output)
{
    if (!output) return FALSE;
    UINT size = output->Size;
    if (size != sizeof(*output) && size != sizeof(*output) - sizeof(int))
        return FALSE;

    LOGFONTW font = sv_default_ui_font();
    SV_NONCLIENTMETRICS_W metrics = {
        .Size = size,
        .BorderWidth = GetSystemMetrics(5),    /* SM_CXBORDER */
        .ScrollWidth = GetSystemMetrics(2),    /* SM_CXVSCROLL */
        .ScrollHeight = GetSystemMetrics(3),   /* SM_CYHSCROLL */
        .CaptionWidth = GetSystemMetrics(30),  /* SM_CXSIZE */
        .CaptionHeight = GetSystemMetrics(31), /* SM_CYSIZE */
        .SmallCaptionWidth = GetSystemMetrics(52),
        .SmallCaptionHeight = GetSystemMetrics(53),
        .MenuWidth = GetSystemMetrics(54),
        .MenuHeight = GetSystemMetrics(55),
        .CaptionFont = font,
        .SmallCaptionFont = font,
        .MenuFont = font,
        .StatusFont = font,
        .MessageFont = font,
    };
    metrics.CaptionFont.lfWeight = 600;
    for (UINT i = 0; i < size; ++i)
        ((BYTE *)output)[i] = ((const BYTE *)&metrics)[i];
    return TRUE;
}

USER32_API BOOL SystemParametersInfoW(UINT action, UINT parameter,
                                      void *data, UINT update)
{
    (void)parameter;(void)update;
    if (action == SPI_GETICONTITLELOGFONT) {
        if (!data || parameter < sizeof(LOGFONTW)) return FALSE;
        *(LOGFONTW *)data = sv_default_ui_font();
        return TRUE;
    }
    if (action == 0x0029) return sv_get_nonclient_metrics(data); /* SPI_GETNONCLIENTMETRICS */
    if (action == SPI_GETHIGHCONTRAST) {
        /* HIGHCONTRASTA and HIGHCONTRASTW share the same ABI. Like Wine,
         * report disabled high contrast with no scheme name. */
        struct { UINT Size; DWORD Flags; void *DefaultScheme; } *info = data;
        if (!info || info->Size != sizeof(*info)) return FALSE;
        info->Flags = 0;
        info->DefaultScheme = NULL;
        return TRUE;
    }
    if (action == SPI_GETWORKAREA && data) return SvNtUserAppBar((DWORD)-1, data) != 0;
    return FALSE;
}
USER32_API BOOL SystemParametersInfoA(UINT action, UINT parameter,
                                      void *data, UINT update)
{
    if (action == SPI_GETICONTITLELOGFONT) {
        if (!data || parameter < sizeof(SV_METRICS_LOGFONT_A)) return FALSE;
        LOGFONTW font = sv_default_ui_font();
        sv_metrics_font_to_ansi(data, &font);
        return TRUE;
    }
    if (action != 0x0029 /* SPI_GETNONCLIENTMETRICS */)
        return SystemParametersInfoW(action, parameter, data, update);

    SV_NONCLIENTMETRICS_A *out = data;
    if (!out || (out->Size != sizeof(*out) &&
                 out->Size != __builtin_offsetof(SV_NONCLIENTMETRICS_A, PaddedBorderWidth)))
        return FALSE;

    /* As in Wine's USER32, obtain the Unicode metrics first and convert
     * the five LOGFONTs to match the caller's ANSI structure layout. */
    SV_NONCLIENTMETRICS_W wide = {.Size = sizeof(wide)};
    if (!SystemParametersInfoW(action, sizeof(wide), &wide, update))
        return FALSE;

    out->BorderWidth = wide.BorderWidth;
    out->ScrollWidth = wide.ScrollWidth;
    out->ScrollHeight = wide.ScrollHeight;
    out->CaptionWidth = wide.CaptionWidth;
    out->CaptionHeight = wide.CaptionHeight;
    out->SmallCaptionWidth = wide.SmallCaptionWidth;
    out->SmallCaptionHeight = wide.SmallCaptionHeight;
    out->MenuWidth = wide.MenuWidth;
    out->MenuHeight = wide.MenuHeight;
    if (out->Size == sizeof(*out))
        out->PaddedBorderWidth = wide.PaddedBorderWidth;
    sv_metrics_font_to_ansi(&out->CaptionFont, &wide.CaptionFont);
    sv_metrics_font_to_ansi(&out->SmallCaptionFont, &wide.SmallCaptionFont);
    sv_metrics_font_to_ansi(&out->MenuFont, &wide.MenuFont);
    sv_metrics_font_to_ansi(&out->StatusFont, &wide.StatusFont);
    sv_metrics_font_to_ansi(&out->MessageFont, &wide.MessageFont);
    return TRUE;
}
USER32_API BOOL AdjustWindowRectEx(LPRECT rect,DWORD style,BOOL has_menu,DWORD ex_style)
{
    if(!rect)return FALSE;
    int border=(style&WS_THICKFRAME)?4:((style&WS_BORDER)?1:0);
    if(ex_style&(WS_EX_CLIENTEDGE|0x00000100u))border+=2;
    rect->left-=border;rect->right+=border;rect->top-=border;rect->bottom+=border;
    if(style&WS_CAPTION)rect->top-=23;
    if(has_menu)rect->top-=19;
    return TRUE;
}

USER32_API BOOL AdjustWindowRect(LPRECT rect, DWORD style, BOOL has_menu)
{
    return AdjustWindowRectEx(rect, style, has_menu, 0);
}
__declspec(dllimport) UINT64 SvNtUserGetMessageTime(void);

USER32_API LONG GetMessageTime(void)
{
    return (LONG)SvNtUserGetMessageTime();
}
USER32_API LPARAM PackDDElParam(UINT message,UINT_PTR low,UINT_PTR high)
{
    (void)message;return (LPARAM)(((UINT64)(UINT16)high<<16)|(UINT16)low);
}
USER32_API BOOL UnpackDDElParam(UINT message,LPARAM packed,UINT_PTR *low,UINT_PTR *high)
{
    (void)message;UINT64 value=(UINT64)packed;
    if(low)*low=(UINT16)value;if(high)*high=(UINT16)(value>>16);return TRUE;
}
USER32_API BOOL FreeDDElParam(UINT message,LPARAM packed)
{ (void)message;(void)packed;return TRUE; }
USER32_API LPARAM ReuseDDElParam(LPARAM packed,UINT old_message,UINT new_message,
                                 UINT_PTR low,UINT_PTR high)
{
    (void)old_message;FreeDDElParam(old_message,packed);
    return PackDDElParam(new_message,low,high);
}

USER32_API BOOL EnumDisplayMonitors(HDC dc, const RECT *clip,
        BOOL (*callback)(HANDLE,HDC,RECT*,LONG_PTR), LONG_PTR data)
{
    RECT monitor = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (clip && !IntersectRect(&monitor, &monitor, clip)) return TRUE;
    return !callback||callback((HANDLE)1,dc,&monitor,data);
}
USER32_API BOOL EnumDesktopWindows(HANDLE desktop,
        BOOL (*callback)(HWND,LONG_PTR), LONG_PTR data)
{
    __declspec(dllimport) UINT64 SvNtUserEnumDesktopWindows(HANDLE, HWND *, UINT);
    if (!callback) { SetLastError(87); return FALSE; }
    HANDLE heap = GetProcessHeap();
    HWND *windows = HeapAlloc(heap, 0, SV_USER_WINDOWS * sizeof(*windows));
    if (!windows) { SetLastError(8); return FALSE; }
    UINT64 count = SvNtUserEnumDesktopWindows(desktop, windows, SV_USER_WINDOWS);
    BOOL result = count != (UINT64)-1;
    for (UINT i = 0; result && i < count; ++i)
        result = callback(windows[i], data);
    HeapFree(heap, 0, windows);
    if (count == (UINT64)-1) SetLastError(6);
    return result;
}
USER32_API BOOL EnumChildWindows(HWND parent,
        BOOL (*callback)(HWND,LONG_PTR), LONG_PTR data)
{
    for(UINT i=0;i<SV_USER_WINDOWS;i++)if(g_sv_windows[i].Used&&g_sv_windows[i].Parent==parent)
        if(callback&&!callback(g_sv_windows[i].Window,data))return FALSE;return TRUE;
}
USER32_API HWND GetDlgItem(HWND dialog, int id)
{
    for(UINT i=0;i<SV_USER_WINDOWS;i++)if(g_sv_windows[i].Used&&g_sv_windows[i].Parent==dialog&&g_sv_windows[i].Id==(DWORD)id)return g_sv_windows[i].Window;return 0;
}
USER32_API HWND GetNextDlgGroupItem(HWND dialog,HWND control,BOOL previous)
{
    WORD starts[SV_USER_WINDOWS];
    UINT groups = 0, current = 0;
    for (UINT i = 0; i < SV_USER_WINDOWS; ++i) {
        SV_USER_WINDOW_STATE *child = &g_sv_windows[i];
        if (!child->Used || child->Parent != dialog) continue;
        if (!groups || (child->Style & WS_GROUP)) starts[groups++] = (WORD)i;
        if (child->Window == control) current = groups - 1;
    }
    if (!groups) return NULL;
    if (control) current = (current + (previous ? groups - 1 : 1)) % groups;
    return g_sv_windows[starts[current]].Window;
}
USER32_API LRESULT SendDlgItemMessageW(HWND dialog, int id, UINT message,
                                       WPARAM wparam, LPARAM lparam)
{ HWND child=GetDlgItem(dialog,id);return child?SendMessageW(child,message,wparam,lparam):0; }
USER32_API LRESULT SendDlgItemMessageA(HWND dialog,int id,UINT message,
                                       WPARAM wparam,LPARAM lparam)
{ return SendDlgItemMessageW(dialog,id,message,wparam,lparam); }
USER32_API UINT GetDlgItemTextW(HWND dialog, int id, WCHAR *text, int capacity)
{
    if (!text || capacity <= 0) return 0;
    text[0] = 0;
    return (UINT)GetWindowTextW(GetDlgItem(dialog, id), text, capacity);
}

USER32_API BOOL SetDlgItemTextW(HWND dialog, int id, const WCHAR *text)
{
    return SetWindowTextW(GetDlgItem(dialog, id), text);
}

USER32_API int GetDlgCtrlID(HWND control)
{
    return (int)GetWindowLongPtrW(control, GWL_ID);
}

USER32_API BOOL IsDlgButtonChecked(HWND dialog, int id)
{ return (BOOL)SendDlgItemMessageW(dialog,id,0x00f0,0,0); }
USER32_API BOOL CheckDlgButton(HWND dialog, int id, UINT check)
{
    HWND button = GetDlgItem(dialog, id);
    if (!button || check > 2) return FALSE;
    SendMessageW(button, BM_SETCHECK, check, 0);
    return TRUE;
}

USER32_API BOOL SetDlgItemInt(HWND dialog, int id, UINT value, BOOL signed_value)
{
    WCHAR text[16];UINT n=value,i=0;if(signed_value&&(int)value<0)n=(UINT)-(int)value;
    do{text[i++]=(WCHAR)('0'+n%10);n/=10;}while(n&&i<14);
    if(signed_value&&(int)value<0)text[i++]='-';text[i]=0;
    for(UINT a=0;a<i/2;a++){WCHAR t=text[a];text[a]=text[i-1-a];text[i-1-a]=t;}
    return SetDlgItemTextW(dialog, id, text);
}
USER32_API UINT GetDlgItemInt(HWND dialog, int id, BOOL *translated,
                              BOOL signed_value)
{
    WCHAR text[32];int n=(int)GetDlgItemTextW(dialog,id,text,32);
    UINT value=0;int i=0,neg=0;if(n&&text[0]=='-'){neg=1;i++;}
    for(;i<n&&text[i]>='0'&&text[i]<='9';i++)value=value*10+(text[i]-'0');
    if(translated)*translated=n>0&&i==n;if(neg&&signed_value)value=(UINT)-(int)value;return value;
}
USER32_API BOOL CheckRadioButton(HWND dialog, int first, int last, int check)
{
    for(int id=first;id<=last;id++)(void)SendDlgItemMessageW(dialog,id,0x00f1,id==check,0);return TRUE;
}
USER32_API HWND GetNextDlgTabItem(HWND dialog, HWND current, BOOL previous)
{
    SV_USER_WINDOW_STATE *cur=sv_user_state(current);DWORD id=cur?cur->Id:0;
    HWND best=0;DWORD best_id=0xffffffffu;
    for(UINT i=0;i<SV_USER_WINDOWS;i++){SV_USER_WINDOW_STATE*s=&g_sv_windows[i];
        if(!s->Used||s->Parent!=dialog||!(s->Style&WS_TABSTOP))continue;
        if((!previous&&s->Id>id&&s->Id<best_id)||(previous&&s->Id<id&&s->Id>best_id)){best=s->Window;best_id=s->Id;}}
    return best;
}
#include "User32Dialogs.inc"

__declspec(dllimport) HINSTANCE GetModuleHandleW(const WCHAR *name);

USER32_API HWND SvUserCreateWorkerWindowW(WNDPROC proc, HWND parent, DWORD exstyle,
    DWORD style, HMENU menu, LONG_PTR extra)
{
    WNDCLASSEXW worker = {0};
    worker.cbSize = sizeof(worker);
    worker.lpfnWndProc = DefWindowProcW;
    worker.cbWndExtra = sizeof(LONG_PTR);
    worker.hInstance = GetModuleHandleW(NULL);
    worker.lpszClassName = L"SvWorkerW";
    if (!RegisterClassExW(&worker)) return NULL;
    HWND window = CreateWindowExW(exstyle, worker.lpszClassName, NULL, style,
                                   0, 0, 0, 0, parent, menu, worker.hInstance, NULL);
    if (window) {
        SetWindowLongPtrW(window, 0, extra);
        if (proc) SetWindowLongPtrW(window, GWLP_WNDPROC, (LONG_PTR)proc);
    }
    return window;
}

USER32_API BOOL UnregisterClassA(const char *class_name, HINSTANCE instance)
{
    WCHAR wide[128];UINT i=0;if(!class_name)return FALSE;
    while(class_name[i]&&i+1<128){wide[i]=(unsigned char)class_name[i];i++;}wide[i]=0;
    return UnregisterClassW(wide,instance);
}
__declspec(dllimport) UINT64 SvNtUserCreateIconHandle(HINSTANCE instance,
    UINT_PTR resource, BOOL shared);
__declspec(dllimport) UINT64 SvNtUserDestroyIcon(HICON icon);

#include "User32Icons.inc"

USER32_API HBITMAP LoadImageW(HINSTANCE instance,const WCHAR *name,UINT type,
                              int width,int height,UINT flags)
{
    if (type == 1) { /* IMAGE_ICON */
        BOOL shared = !instance || (flags & 0x8000) != 0;
        if (width < 0 || height < 0) return NULL;
        HICON icon = load_icon_resource(instance,name,shared);
        if (icon && !shared) {
            for (UINT i=0; i<256; ++i) if (g_user_icons[i].Handle==icon) {
                g_user_icons[i].Width=width;
                g_user_icons[i].Height=height;
                break;
            }
        }
        return icon;
    }
    if(type!=0)return 0; /* IMAGE_BITMAP */
    HANDLE resource=FindResourceW(instance,name,(const WCHAR*)(UINT_PTR)2);
    if(!resource)return 0;
    DWORD size=SizeofResource(instance,resource);
    const unsigned char *data=LockResource(LoadResource(instance,resource));
    if(!data||size<40)return 0;
    DWORD header=*(const DWORD*)data;
    int sw=*(const LONG*)(data+4),sh=*(const LONG*)(data+8);
    WORD bpp=*(const WORD*)(data+14);
    DWORD compression=*(const DWORD*)(data+16),colors=*(const DWORD*)(data+32);
    if(header<40||header>size||sw<=0||!sh||sh==(-2147483647-1)||compression||
        (bpp!=1&&bpp!=4&&bpp!=8&&bpp!=24&&bpp!=32))return 0;
    int rows=sh<0?-sh:sh;
    if(sw>4096||rows>4096)return 0;
    if(bpp<=8&&!colors)colors=1u<<bpp;
    if(bpp>8)colors=0;
    if(colors>256||header+colors*4>size)return 0;
    DWORD start=header+colors*4,stride=((sw*bpp+31)/32)*4;
    if((UINT64)stride*rows>size-start)return 0;
    int dw=width>0?width:sw,dh=height>0?height:rows;
    struct { DWORD Size;LONG Width,Height;WORD Planes,Bits;DWORD Compression,Bytes;LONG X,Y;DWORD Used,Important; } info={40,dw,-dh,1,32,0,0,0,0,0,0};
    void *pixels=0;HBITMAP bitmap=CreateDIBSection(0,&info,0,&pixels,0,0);
    if(!bitmap)return 0;
    for(int y=0;y<dh;y++){
        int sy=(int)((UINT64)y*rows/dh);if(sh>0)sy=rows-1-sy;
        const unsigned char *line=data+start+(UINT64)sy*stride;
        for(int x=0;x<dw;x++){
            int sx=(int)((UINT64)x*sw/dw);DWORD pixel;
            if(bpp<=8){UINT index=bpp==8?line[sx]:bpp==4?(line[sx/2]>>(sx%2?0:4))&15:(line[sx/8]>>(7-sx%8))&1;
                pixel=index<colors?*(const DWORD*)(data+header+index*4):0;
            }else {const unsigned char *v=line+sx*(bpp/8);pixel=v[0]|((DWORD)v[1]<<8)|((DWORD)v[2]<<16);}
            /* LR_CREATEDIBSECTION retains the alpha channel of 32-bit resources. */
            DWORD alpha = (bpp == 32 && (flags & 0x2000)) ? (DWORD)line[sx*4+3] << 24 : 0xff000000u;
            ((DWORD*)pixels)[(UINT64)y*dw+x]=pixel|alpha;
        }
    }
    return bitmap;
}
USER32_API HBITMAP LoadBitmapW(HINSTANCE instance,const WCHAR *name)
{ return LoadImageW(instance,name,0,0,0,0); }

USER32_API HANDLE CopyImage(HANDLE source, UINT type, int width, int height,
                            UINT flags)
{
    const UINT create_dib = 0x2000, return_original = 4, delete_original = 8;
    if (!source || width < 0 || height < 0 ||
        (flags & ~(create_dib | return_original | delete_original))) {
        SetLastError(87);
        return NULL;
    }
    if (type == 1 && !(flags & create_dib)) {
        HICON copy = copy_icon_handle(source, width, height, flags & return_original);
        if (copy && copy != source && (flags & delete_original)) DestroyIcon(source);
        return copy;
    }
    if (type != 0) {
        SetLastError(50);
        return NULL;
    }
    BITMAP original;
    if (GetObjectW(source, sizeof(original), &original) != sizeof(original))
        return NULL;
    if (!width) width = original.bmWidth;
    if (!height) height = original.bmHeight;
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192)
        return NULL;
    if ((flags & return_original) && width == original.bmWidth &&
        height == original.bmHeight && (!(flags & create_dib) || original.bmBits))
        return source;

    HDC input = CreateCompatibleDC(NULL), output = CreateCompatibleDC(NULL);
    HBITMAP copy = NULL;
    if (input && output) {
        if (flags & create_dib) {
            struct { DWORD Size; LONG Width, Height; WORD Planes, Bits;
                DWORD Compression, Bytes; LONG X, Y; DWORD Used, Important;
            } info = {40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0};
            void *pixels;
            copy = CreateDIBSection(output, &info, 0, &pixels, NULL, 0);
        } else {
            copy = CreateCompatibleBitmap(output, width, height);
        }
        if (copy) {
            SelectObject(input, source);
            SelectObject(output, copy);
            if (!StretchBlt(output, 0, 0, width, height, input, 0, 0,
                            original.bmWidth, original.bmHeight, SRCCOPY)) {
                DeleteDC(output);
                output = NULL;
                DeleteObject(copy);
                copy = NULL;
            }
        }
    }
    if (input) DeleteDC(input);
    if (output) DeleteDC(output);
    if (copy && (flags & delete_original)) DeleteObject(source);
    return copy;
}

USER32_API BOOL MessageBeep(UINT type) { (void)type; return TRUE; }
USER32_API BOOL FillRect(HDC dc,const RECT *rect,HBRUSH brush)
{
    if(!dc||!rect||!brush||rect->right<rect->left||rect->bottom<rect->top)return FALSE;
    HGDIOBJ old=SelectObject(dc,brush);
    /* FillRect is a brush operation. Rectangle also strokes with the selected
     * pen, which adds an unrelated outline to every filled area. */
    BOOL ok=PatBlt(dc,rect->left,rect->top,rect->right-rect->left,
                   rect->bottom-rect->top,PATCOPY);
    if(old)SelectObject(dc,old);return ok;
}
USER32_API int FrameRect(HDC dc,const RECT *rect,HBRUSH brush)
{
    if(!dc||!rect||!brush||rect->right<=rect->left||rect->bottom<=rect->top)return 0;
    HGDIOBJ old=SelectObject(dc,brush);
    BOOL ok=PatBlt(dc,rect->left,rect->top,rect->right-rect->left,1,PATCOPY) &&
        PatBlt(dc,rect->left,rect->bottom-1,rect->right-rect->left,1,PATCOPY) &&
        PatBlt(dc,rect->left,rect->top+1,1,rect->bottom-rect->top-2,PATCOPY) &&
        PatBlt(dc,rect->right-1,rect->top+1,1,rect->bottom-rect->top-2,PATCOPY);
    if(old)SelectObject(dc,old);return ok?1:0;
}
USER32_API int DrawTextW(HDC dc,const WCHAR *text,int count,LPRECT rect,UINT format)
{ return SvGdiDrawTextW(dc,text,count,rect,format); }


typedef struct {
    UINT Size;
    int TabLength, LeftMargin, RightMargin;
    UINT LengthDrawn;
} SV_DRAWTEXTPARAMS;

__declspec(dllimport) int SvGdiDrawTextExW(HDC dc, const WCHAR *text, int count,
    LPRECT rect, UINT format, UINT *processed);

USER32_API int DrawTextExW(HDC dc, WCHAR *text, int count, LPRECT rect, UINT format,
    SV_DRAWTEXTPARAMS *params)
{
    if (!params) return DrawTextW(dc, text, count, rect, format);
    if (!rect || params->Size != sizeof(*params)) return 0;
    params->LengthDrawn = 0;
    RECT layout = *rect;
    INT64 right_margin = 0;
    if (params->LeftMargin || params->RightMargin) {
        TEXTMETRICW metrics;
        if (!GetTextMetricsW(dc, &metrics)) return 0;
        INT64 left = layout.left + (INT64)params->LeftMargin * metrics.tmAveCharWidth;
        right_margin = (INT64)params->RightMargin * metrics.tmAveCharWidth;
        INT64 right = layout.right - right_margin;
        if (left < -2147483648LL || left > 2147483647LL ||
            right < -2147483648LL || right > 2147483647LL) return 0;
        layout.left = (LONG)left;
        layout.right = (LONG)right;
    }
    int height = SvGdiDrawTextExW(dc, text, count, &layout, format,
                                  &params->LengthDrawn);
    if (height && (format & DT_CALCRECT)) {
        INT64 right = layout.right + right_margin;
        if (right < -2147483648LL || right > 2147483647LL) return 0;
        rect->right = (LONG)right;
        rect->bottom = layout.bottom;
    }
    return height;
}

USER32_API BOOL WinHelpW(HWND owner, const WCHAR *file, UINT command, ULONG_PTR data)
{
    (void)owner;
    (void)file;
    (void)command;
    (void)data;
    /* There is no WinHelp viewer to service the request. */
    extern void SetLastError(DWORD);
    SetLastError(50); /* ERROR_NOT_SUPPORTED */
    return FALSE;
}

USER32_API BOOL DrawAnimatedRects(HWND window, int animation,
    const RECT *from, const RECT *to)
{
    (void)window;
    (void)animation;
    (void)from;
    (void)to;
    SetLastError(50); /* ERROR_NOT_SUPPORTED: animated window transitions. */
    return FALSE;
}

USER32_API HWND GetLastActivePopup(HWND owner)
{
    RECT rect;
    if (!GetWindowRect(owner, &rect)) return 0;
    HWND active = GetForegroundWindow();
    SV_USER_WINDOW_STATE *state = sv_user_state(active);
    for (UINT depth = 0; state && depth < SV_USER_WINDOWS; depth++) {
        if (state->Window == owner) return active;
        if ((state->Style & WS_CHILD) || !state->Parent) break;
        state = sv_user_state(state->Parent);
    }
    return owner;
}

/* All native display metrics are currently 96 DPI. Awareness is process-local
 * state; no coordinate virtualization is necessary at this display scale. */
static BOOL g_process_dpi_aware;
USER32_API BOOL SetProcessDPIAware(void)
{
    g_process_dpi_aware=TRUE;
    return TRUE;
}
USER32_API BOOL IsProcessDPIAware(void)
{ return g_process_dpi_aware; }

__declspec(dllimport) UINT64 SvNtUserQueryWindowState(HWND window);
USER32_API BOOL IsWindowInDestroy(HWND window)
{ return (SvNtUserQueryWindowState(window)&16)!=0; }

USER32_API BOOL IsWindow(HWND window)
{ return (SvNtUserQueryWindowState(window)&1)!=0; }
USER32_API BOOL IsHungAppWindow(HWND window)
{
    if (!IsWindow(window)) { SetLastError(1400); return FALSE; }
    /* No hang monitor is active; valid windows are not marked hung. */
    SetLastError(0);
    return FALSE;
}
USER32_API BOOL IsWindowVisible(HWND window)
{ return (SvNtUserQueryWindowState(window)&2)!=0; }
USER32_API BOOL IsZoomed(HWND window)
{ return (SvNtUserQueryWindowState(window)&8)!=0; }
USER32_API DWORD GetWindowThreadProcessId(HWND window, DWORD *process)
{
    DWORD thread=(DWORD)NtUserQueryWindow(window,0);
    if (!thread) { SetLastError(1400); return 0; }
    if (process) *process=(DWORD)NtUserQueryWindow(window,4);
    return thread;
}
/* GUITHREADINFO has two DWORDs, six HWNDs and a RECT on x64.  The
 * current input model exposes foreground and focus, but has no caret or
 * menu state to report. */
typedef struct {
    DWORD cbSize, flags;
    HWND hwndActive, hwndFocus, hwndCapture, hwndMenuOwner, hwndMoveSize, hwndCaret;
    RECT rcCaret;
} SV_GUITHREADINFO;
USER32_API BOOL GetGUIThreadInfo(DWORD thread, SV_GUITHREADINFO *info)
{
    if (!info || info->cbSize != sizeof(*info)) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return FALSE;
    }
    if (thread && thread != GetCurrentThreadId()) {
        SetLastError(50); /* Other threads' input state is not exposed yet. */
        return FALSE;
    }
    info->flags = 0;
    info->hwndActive = GetActiveWindow();
    info->hwndFocus = GetFocus();
    info->hwndCapture = GetCapture();
    info->hwndMenuOwner = NULL;
    info->hwndMoveSize = NULL;
    info->hwndCaret = NULL;
    info->rcCaret.left = info->rcCaret.top = 0;
    info->rcCaret.right = info->rcCaret.bottom = 0;
    SetLastError(0);
    return TRUE;
}
USER32_API LRESULT SendMessageTimeoutW(HWND window, UINT message,
    WPARAM wparam, LPARAM lparam, UINT flags, UINT timeout,
    ULONG_PTR *result)
{
    (void)flags;
    if (!IsWindow(window)) { SetLastError(1400); return 0; }
    DWORD owner = GetWindowThreadProcessId(window, NULL);
    if (!owner || owner != GetCurrentThreadId()) {
        SetLastError(timeout ? 50 : 1460); /* ERROR_NOT_SUPPORTED / TIMEOUT */
        return 0;
    }
    LRESULT value = SendMessageW(window, message, wparam, lparam);
    if (result) *result = (ULONG_PTR)value;
    SetLastError(0);
    return 1;
}
USER32_API BOOL ChangeWindowMessageFilterEx(HWND window, UINT message,
    DWORD action, void *change_filter)
{
    (void)message;
    if (!IsWindow(window)) { SetLastError(1400); return FALSE; }
    if (action > 2) { SetLastError(87); return FALSE; }
    if (change_filter) {
        struct { DWORD cbSize, ExtStatus; } *change = change_filter;
        if (change->cbSize != sizeof(*change)) {
            SetLastError(87);
            return FALSE;
        }
        change->ExtStatus = 0; /* MSGFLTINFO_NONE: no UIPI filter is active */
    }
    if (action == 2) {
        SetLastError(50); /* no enforcement layer exists for disallow */
        return FALSE;
    }
    SetLastError(0);
    return TRUE;
}
__declspec(dllimport) DWORD Kernel32GetGuiResources(HANDLE process,
                                                      DWORD flags);
USER32_API DWORD GetGuiResources(HANDLE process, DWORD flags)
{
    return Kernel32GetGuiResources(process, flags);
}
USER32_API int InternalGetWindowText(HWND window, WCHAR *text, int capacity)
{
    if (!text || capacity<=0) return 0;
    return (int)NtUserGetWindowText(window,text,(ULONG)capacity);
}

USER32_API DWORD GetDialogBaseUnits(void)
{
    /* The desktop currently uses the fixed 8x16 system raster font.  Windows
     * dialog units are based on the average character width and font height. */
    return (DWORD)8 | ((DWORD)16 << 16);
}
USER32_API BOOL MapDialogRect(HWND dialog,LPRECT rect)
{
    if(!rect)return FALSE;
    DWORD base=GetDialogBaseUnits();int x=(int)(base&0xffff),y=(int)(base>>16);
    (void)dialog;
    rect->left=rect->left*x/4;rect->right=rect->right*x/4;
    rect->top=rect->top*y/8;rect->bottom=rect->bottom*y/8;
    return TRUE;
}

__declspec(dllimport) UINT64 NtUserGetThreadDesktop(DWORD thread_id);
__declspec(dllimport) UINT64 NtUserSetThreadDesktop(void *desktop);
USER32_API BOOL SetThreadDesktop(void *desktop)
{
    if (NtUserSetThreadDesktop(desktop)) return TRUE;
    SetLastError(6); /* ERROR_INVALID_HANDLE */
    return FALSE;
}

USER32_API void *GetThreadDesktop(DWORD thread_id)
{
    if (!thread_id) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return NULL;
    }
    UINT64 desktop = NtUserGetThreadDesktop(thread_id);
    if (!desktop)
        SetLastError(1400); /* ERROR_INVALID_HANDLE */
    return (void *)(UINT_PTR)desktop;
}

__declspec(dllimport) UINT64 NtUserPostThreadMessage(DWORD, UINT, WPARAM, LPARAM);
USER32_API BOOL PostThreadMessageW(DWORD thread_id, UINT message,
                                   WPARAM wparam, LPARAM lparam)
{
    if (!thread_id) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return FALSE;
    }
    if (NtUserPostThreadMessage(thread_id, message, wparam, lparam))
        return TRUE;
    SetLastError(1444); /* ERROR_INVALID_THREAD_ID */
    return FALSE;
}

__declspec(dllimport) UINT64 NtUserGetClassInfoEx(HINSTANCE, const void *, WNDCLASSEXW *, void *, UINT);
USER32_API BOOL GetClassInfoExW(HINSTANCE instance, const WCHAR *name, WNDCLASSEXW *out)
{
    if (!name || !out || out->cbSize!=sizeof(*out)) { SetLastError(87); return FALSE; }
    struct { USHORT Length,MaximumLength; const WCHAR *Buffer; } string;
    string.Length=string.MaximumLength=0; string.Buffer=name;
    if (!IS_INTRESOURCE(name)) {
        UINT n=0; while (name[n] && n<32767) n++;
        if (n>=32767) { SetLastError(87); return FALSE; }
        string.Length=(USHORT)(n*sizeof(WCHAR));
        string.MaximumLength=string.Length;
        if (!SvRegisterControl(name)) return FALSE;
    }
    if (NtUserGetClassInfoEx(instance,&string,out,0,0)) return TRUE;
    SetLastError(1411); return FALSE;
}
USER32_API BOOL GetClassInfoW(HINSTANCE instance, const WCHAR *name, WNDCLASSW *out)
{
    if (!out) { SetLastError(87); return FALSE; }
    WNDCLASSEXW value; value.cbSize=sizeof(value);
    if (!GetClassInfoExW(instance,name,&value)) return FALSE;
    out->style=value.style; out->lpfnWndProc=value.lpfnWndProc;
    out->cbClsExtra=value.cbClsExtra; out->cbWndExtra=value.cbWndExtra;
    out->hInstance=value.hInstance; out->hIcon=value.hIcon; out->hCursor=value.hCursor;
    out->hbrBackground=value.hbrBackground;
    out->lpszMenuName=value.lpszMenuName; out->lpszClassName=value.lpszClassName;
    return TRUE;
}

__declspec(dllimport) UINT64 SvNtUserGetQueueStatus(UINT flags);
USER32_API DWORD GetQueueStatus(UINT flags)
{
    return current_pump()->status(flags);
}

static DWORD pump_status(UINT flags)
{
    if (flags & ~0x1fffu) { SetLastError(87); return 0; }
    return (DWORD)SvNtUserGetQueueStatus(flags);
}

__declspec(dllimport) int MultiByteToWideChar(UINT, DWORD, const char *, int, WCHAR *, int);
__declspec(dllimport) int WideCharToMultiByte(UINT, DWORD, const WCHAR *, int, char *, int,
                                             const char *, BOOL *);

USER32_API BOOL PostThreadMessageA(DWORD id, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == 0x102 || message == 0x103 || message == 0x106 || message == 0x107 ||
        message == 0x286) {
        WCHAR ch;
        char byte = (char)wp;
        if (!MultiByteToWideChar(0, 0, &byte, 1, &ch, 1)) return FALSE;
        wp = (wp & ~(WPARAM)0xffff) | ch;
    }
    return PostThreadMessageW(id, message, wp, lp);
}

USER32_API char *CharUpperA(char *text)
{
    BOOL single = (UINT_PTR)text <= 0xffff;
    char ch = (char)(UINT_PTR)text;
    char *data = single ? &ch : text;
    int length = 1;
    if (!single) while (data[length - 1]) ++length;
    WCHAR *wide = HeapAlloc(GetProcessHeap(), 0, (UINT_PTR)length * sizeof(WCHAR));
    if (!wide) return NULL;
    int n = MultiByteToWideChar(0, 0, data, length, wide, length);
    if (n && CharUpperBuffW(wide, n))
        WideCharToMultiByte(0, 0, wide, n, data, length, NULL, NULL);
    HeapFree(GetProcessHeap(), 0, wide);
    return single ? (char *)(UINT_PTR)(BYTE)ch : text;
}
