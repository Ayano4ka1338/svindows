#include "Uxtheme.h"

/* Theme handles own only a class identity. Painting is shared by every
 * process using the standard controls; applications do not carry a theme or
 * renderer copy. No user callbacks or syscalls occur while the list is locked. */
__declspec(dllimport) HANDLE GetProcessHeap(void);
__declspec(dllimport) void *HeapAlloc(HANDLE heap, DWORD flags, ULONG_PTR size);
__declspec(dllimport) BOOL HeapFree(HANDLE heap, DWORD flags, void *pointer);
typedef struct THEME { struct THEME *next; int kind; } THEME;
static THEME *themes;
static unsigned theme_lock;
static void lock(void) { while (__atomic_exchange_n(&theme_lock, 1, __ATOMIC_ACQUIRE)) {} }
static void unlock(void) { __atomic_store_n(&theme_lock, 0, __ATOMIC_RELEASE); }
static int equal(const WCHAR *a, const WCHAR *b)
{
    if (!a) return 0;
    for (unsigned i = 0; ; ++i) {
        WCHAR ch = a[i];
        if (ch >= 'a' && ch <= 'z') ch = (WCHAR)(ch - 'a' + 'A');
        if (ch != b[i]) return 0;
        if (!ch) return 1;
    }
}
static int kind(HTHEME handle)
{
    int result = 0;
    lock();
    for (THEME *theme = themes; theme; theme = theme->next)
        if (theme == handle) { result = theme->kind; break; }
    unlock();
    return result;
}
UXTHEME_API HTHEME OpenThemeData(void *hwnd, const WCHAR *name)
{
    (void)hwnd;
    if (!name || !*name) return NULL;
    int id = equal(name, L"BUTTON") ? 1 : equal(name, L"EDIT") ? 2 :
             equal(name, L"STATIC") ? 3 : 4;
    THEME *theme = HeapAlloc(GetProcessHeap(), 0, sizeof(*theme));
    if (!theme) return NULL;
    theme->kind = id;
    lock(); theme->next = themes; themes = theme; unlock();
    return theme;
}
UXTHEME_API HRESULT CloseThemeData(HTHEME handle)
{
    lock();
    THEME **link = &themes;
    while (*link && *link != handle) link = &(*link)->next;
    if (!*link) { unlock(); return E_HANDLE; }
    THEME *theme = *link;
    *link = theme->next;
    unlock();
    HeapFree(GetProcessHeap(), 0, theme);
    return S_OK;
}
UXTHEME_API BOOL IsThemeActive(void) { return TRUE; }
UXTHEME_API BOOL IsAppThemed(void) { return TRUE; }

static void fill(HDC dc, int x, int y, int w, int h, COLORREF color, const RECT *clip)
{
    if (clip) {
        int right = x + w < clip->right ? x + w : clip->right;
        int bottom = y + h < clip->bottom ? y + h : clip->bottom;
        if (x < clip->left) x = clip->left;
        if (y < clip->top) y = clip->top;
        w = right - x; h = bottom - y;
    }
    if (w <= 0 || h <= 0) return;
    HBRUSH brush = CreateSolidBrush(color);
    if (!brush) return;
    HGDIOBJ old = SelectObject(dc, brush);
    PatBlt(dc, x, y, w, h, PATCOPY);
    SelectObject(dc, old); DeleteObject(brush);
}
static void border(HDC dc, const RECT *r, COLORREF color, const RECT *clip)
{
    fill(dc, r->left, r->top, r->right-r->left, 1, color, clip);
    fill(dc, r->left, r->bottom-1, r->right-r->left, 1, color, clip);
    fill(dc, r->left, r->top, 1, r->bottom-r->top, color, clip);
    fill(dc, r->right-1, r->top, 1, r->bottom-r->top, color, clip);
}
UXTHEME_API HRESULT DrawThemeBackground(HTHEME theme, HDC dc, int part, int state,
                                        const RECT *rect, const RECT *clip)
{
    int id = kind(theme);
    if (!id) return E_HANDLE;
    if (!dc || !rect || rect->right < rect->left || rect->bottom < rect->top)
        return E_INVALIDARG;
    if (id == 1 && part == BP_RADIOBUTTON) {
        int checked=state>=5, interaction=(state-1)%4+1;
        COLORREF edge=interaction==4?RGB(188,188,188):
                      interaction==2||interaction==3?RGB(0,120,215):RGB(112,112,112);
        COLORREF interior=RGB(255,255,255);
        fill(dc,rect->left,rect->top,rect->right-rect->left,
             rect->bottom-rect->top,RGB(240,240,240),clip);
        HBRUSH brush=CreateSolidBrush(interior);HPEN pen=CreatePen(0,1,edge);
        HGDIOBJ old_brush=brush?SelectObject(dc,brush):NULL;
        HGDIOBJ old_pen=pen?SelectObject(dc,pen):NULL;
        Ellipse(dc,rect->left,rect->top,rect->right,rect->bottom);
        if(pen){SelectObject(dc,old_pen);DeleteObject(pen);}
        if(brush){SelectObject(dc,old_brush);DeleteObject(brush);}
        if(checked){
            COLORREF dot=interaction==4?RGB(131,131,131):RGB(0,120,215);
            int cx=(rect->left+rect->right)/2,cy=(rect->top+rect->bottom)/2;
            HBRUSH dot_brush=CreateSolidBrush(dot);HPEN dot_pen=CreatePen(0,1,dot);
            HGDIOBJ old_dot_brush=dot_brush?SelectObject(dc,dot_brush):NULL;
            HGDIOBJ old_dot_pen=dot_pen?SelectObject(dc,dot_pen):NULL;
            Ellipse(dc,cx-3,cy-3,cx+3,cy+3);
            if(dot_pen){SelectObject(dc,old_dot_pen);DeleteObject(dot_pen);}
            if(dot_brush){SelectObject(dc,old_dot_brush);DeleteObject(dot_brush);}
        }
        return S_OK;
    }
    COLORREF bg = RGB(255,255,255), edge = RGB(122,122,122);
    if (id == 1 && part == BP_PUSHBUTTON) {
        bg = RGB(225,225,225); edge = RGB(173,173,173);
        if (state == PBS_HOT) { bg = RGB(229,241,251); edge = RGB(0,120,215); }
        if (state == PBS_PRESSED) { bg = RGB(204,228,247); edge = RGB(0,84,153); }
        if (state == PBS_DISABLED) { bg = RGB(204,204,204); edge = RGB(191,191,191); }
        if (state == PBS_DEFAULTED) edge = RGB(0,120,215);
    } else if (id == 1 && part == BP_CHECKBOX) {
        int interaction = (state - 1) % 4 + 1;
        int checked = state >= 5;
        edge = interaction == 1 ? RGB(112,112,112) : RGB(0,120,215);
        if (interaction == 4) edge = RGB(188,188,188);
        if (checked) bg = interaction == 4 ? RGB(188,188,188) : RGB(0,120,215);
    } else if (id == 2 && (part == EP_EDITTEXT || part == EP_EDITBORDER_NOSCROLL)) {
        if (state == ETS_DISABLED) { bg = RGB(240,240,240); edge = RGB(204,204,204); }
        if (state == ETS_FOCUSED) edge = RGB(0,120,215);
        if (state == ETS_HOT) edge = RGB(23,23,23);
    } else if (id == 4) {
        bg = state == 2 ? RGB(227,239,250) : RGB(240,243,248);
        edge = state == 2 ? RGB(120,170,220) : RGB(196,204,216);
    } else if (id != 3) return E_NOTIMPL;
    fill(dc, rect->left, rect->top, rect->right-rect->left,
         rect->bottom-rect->top, bg, clip);
    if (id != 3) border(dc, rect, edge, clip);
    if (id == 1 && part == BP_CHECKBOX && state >= 5) {
        int x = rect->left + 3, y = rect->top + (rect->bottom-rect->top)/2;
        for (int i = 0; i < 3; ++i) fill(dc, x+i, y+i, 1, 2, RGB(255,255,255), clip);
        for (int i = 0; i < 6; ++i) fill(dc, x+3+i, y+2-i, 1, 2, RGB(255,255,255), clip);
    }
    return S_OK;
}
UXTHEME_API HRESULT GetThemeBackgroundContentRect(HTHEME theme, HDC dc,
                 int part, int state, const RECT *rect, RECT *content)
{
    (void)dc; (void)part; (void)state;
    if (!kind(theme)) return E_HANDLE;
    if (!rect || !content) return E_INVALIDARG;
    *content = *rect;
    content->left += 2; content->top += 2;
    content->right -= 2; content->bottom -= 2;
    if (content->right < content->left) content->right = content->left;
    if (content->bottom < content->top) content->bottom = content->top;
    return S_OK;
}
UXTHEME_API HRESULT GetThemeColor(HTHEME theme, int part, int state,
                                  int property, COLORREF *color)
{
    (void)part;
    int id = kind(theme);
    if (!id) return E_HANDLE;
    if (!color || property != TMT_TEXTCOLOR) return E_INVALIDARG;
    *color = (id == 1 && state == PBS_DISABLED) || (id == 2 && state == ETS_DISABLED)
             ? RGB(131,131,131) : RGB(0,0,0);
    return S_OK;
}

UXTHEME_API HRESULT GetThemeInt(HTHEME theme, int part, int state,
                                int property, int *value)
{
    (void)part; (void)state; (void)property;
    if (!kind(theme)) return E_HANDLE;
    if (!value) return E_INVALIDARG;
    *value = 0;
    return S_OK;
}

UXTHEME_API HRESULT GetThemeMargins(HTHEME theme, HDC dc, int part, int state,
                                    int property, const RECT *rect,
                                    MARGINS *margins)
{
    (void)dc; (void)part; (void)state; (void)property; (void)rect;
    if (!kind(theme)) return E_HANDLE;
    if (!margins) return E_INVALIDARG;
    *margins = (MARGINS){2, 2, 2, 2};
    return S_OK;
}

UXTHEME_API HRESULT GetThemePartSize(HTHEME theme, HDC dc, int part,
                                     int state, RECT *rect, int mode,
                                     SIZE *size)
{
    (void)dc; (void)part; (void)state; (void)mode;
    if (!kind(theme)) return E_HANDLE;
    if (!size) return E_INVALIDARG;
    if (rect && rect->right > rect->left && rect->bottom > rect->top) {
        size->cx = rect->right - rect->left;
        size->cy = rect->bottom - rect->top;
    } else {
        size->cx = 24; size->cy = 24;
    }
    return S_OK;
}

UXTHEME_API HRESULT GetThemeTextExtent(HTHEME theme, HDC dc, int part,
                                       int state, const WCHAR *text,
                                       int count, DWORD flags,
                                       const RECT *bounds, RECT *extent)
{
    (void)part; (void)state; (void)flags;
    if (!kind(theme)) return E_HANDLE;
    if (!dc || !text || !extent) return E_INVALIDARG;
    if (count < 0) { count = 0; while (text[count]) ++count; }
    SIZE measured = {0, 0};
    if (!GetTextExtentPoint32W(dc, text, count, &measured)) return E_INVALIDARG;
    int x = bounds ? bounds->left : 0;
    int y = bounds ? bounds->top : 0;
    *extent = (RECT){x, y, x + measured.cx, y + measured.cy};
    return S_OK;
}

UXTHEME_API HRESULT DrawThemeTextEx(HTHEME theme, HDC dc, int part,
                                    int state, const WCHAR *text,
                                    int count, DWORD flags, const RECT *rect,
                                    const DTTOPTS *options)
{
    (void)part; (void)state;
    if (!kind(theme)) return E_HANDLE;
    if (!dc || !text || !rect) return E_INVALIDARG;
    int old_mode = SetBkMode(dc, 1);
    COLORREF old_color = (COLORREF)-1;
    if (options && options->size >= 12 && (options->flags & 1u))
        old_color = SetTextColor(dc, options->text_color);
    int drawn = DrawTextW(dc, text, count, (RECT *)rect, flags);
    if (old_color != (COLORREF)-1) SetTextColor(dc, old_color);
    SetBkMode(dc, old_mode);
    return drawn || !count ? S_OK : E_INVALIDARG;
}

UXTHEME_API HRESULT DrawThemeBackgroundEx(HTHEME theme, HDC dc, int part,
                                          int state, const RECT *rect,
                                          const DTBGOPTS *options)
{
    const RECT *clip = options && options->size >= sizeof(*options)
                     && (options->flags & 1u) ? &options->clip : NULL;
    return DrawThemeBackground(theme, dc, part, state, rect, clip);
}

UXTHEME_API HRESULT SetWindowTheme(void *window, const WCHAR *application,
                                    const WCHAR *classes)
{
    (void)window;
    /* Themes currently select their renderer through OpenThemeData's class
     * argument. Per-window renderer overrides need window-manager storage. */
    if (!application && !classes) return S_OK;
    return (HRESULT)0x80004001u; /* E_NOTIMPL */
}

typedef struct {
    HDC target, memory;
    HBITMAP bitmap;
    RECT rect;
    void *bits;
} PAINT_BUFFER;

UXTHEME_API HRESULT BufferedPaintInit(void)
{
    /* The backing surfaces are allocated by BeginBufferedPaint. */
    return S_OK;
}

UXTHEME_API HRESULT BufferedPaintUnInit(void)
{
    return S_OK;
}

__declspec(dllimport) BOOL SetViewportOrgEx(HDC, int, int, POINT *);

UXTHEME_API HANDLE BeginBufferedPaint(HDC target, const RECT *rect, int format,
                                       const void *params, HDC *out)
{
    if (!out) return NULL;
    *out = NULL;
    /* Native callers pass BP_PAINTPARAMS even when they request no special
     * options. The fields we do not model (exclude rectangle/blend mode) do
     * not affect our opaque fallback surface. */
    if (!target || !rect || format < 0 || format > 2) return NULL;
    long long width = (long long)rect->right - rect->left;
    long long height = (long long)rect->bottom - rect->top;
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        rect->left == (-2147483647 - 1) || rect->top == (-2147483647 - 1))
        return NULL;
    PAINT_BUFFER *buffer = HeapAlloc(GetProcessHeap(), 8, sizeof(*buffer));
    if (!buffer) return NULL;
    buffer->target = target;
    buffer->rect = *rect;
    buffer->memory = CreateCompatibleDC(target);
    if (buffer->memory) {
        if (format == 0) {
            buffer->bitmap = CreateCompatibleBitmap(target, (int)width, (int)height);
        } else {
            struct {
                DWORD size;
                LONG width, height;
                WORD planes, bits;
                DWORD rest[6];
            } info = {40, (LONG)width, format == 2 ? -(LONG)height : (LONG)height,
                      1, 32, {0}};
            buffer->bitmap = CreateDIBSection(target, &info, 0, &buffer->bits, NULL, 0);
        }
        if (buffer->bitmap) {
            SelectObject(buffer->memory, buffer->bitmap);
            if (SetViewportOrgEx(buffer->memory, -rect->left, -rect->top, NULL)) {
                *out = buffer->memory;
                return buffer;
            }
        }
        DeleteDC(buffer->memory);
    }
    if (buffer->bitmap) DeleteObject(buffer->bitmap);
    HeapFree(GetProcessHeap(), 0, buffer);
    return NULL;
}

UXTHEME_API HRESULT GetBufferedPaintBits(PAINT_BUFFER *buffer, void **bits, int *stride)
{
    if (!buffer || !bits || !stride) return (HRESULT)0x80070057u;
    *bits = buffer->bits;
    *stride = buffer->bits ? (buffer->rect.right - buffer->rect.left) : 0;
    return buffer->bits ? S_OK : (HRESULT)0x80004005u;
}

UXTHEME_API HRESULT EndBufferedPaint(PAINT_BUFFER *buffer, BOOL update)
{
    if (!buffer) return E_HANDLE;
    RECT rect = buffer->rect;
    BOOL ok = !update || BitBlt(buffer->target, rect.left, rect.top,
        rect.right - rect.left, rect.bottom - rect.top, buffer->memory,
        rect.left, rect.top, SRCCOPY);
    DeleteDC(buffer->memory);
    DeleteObject(buffer->bitmap);
    HeapFree(GetProcessHeap(), 0, buffer);
    return ok ? S_OK : (HRESULT)0x80004005u;
}
