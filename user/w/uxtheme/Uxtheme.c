#include "Uxtheme.h"
__declspec(dllimport) HANDLE GetModuleHandleW(const WCHAR *);
__declspec(dllimport) void *GetProcAddress(HANDLE, const char *);

/* Theme handles own only a class identity. Painting is shared by every
 * process using the standard controls; applications do not carry a theme or
 * renderer copy. No user callbacks or syscalls occur while the list is locked. */
__declspec(dllimport) HANDLE GetProcessHeap(void);
__declspec(dllimport) void *HeapAlloc(HANDLE heap, DWORD flags, ULONG_PTR size);
__declspec(dllimport) BOOL HeapFree(HANDLE heap, DWORD flags, void *pointer);
typedef struct THEME { struct THEME *next; void *window; int kind; } THEME;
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
/* StartPanelPriv part numbers differ from the public StartPanel class. */
static const SIZE panel_sizes[] = {
    [0] = {404,440}, /* enclosing panel */
    [1] = {154,75}, [20] = {404,320}, [6] = {250,370},
    [17] = {250,320}, [2] = {250,30}, [22] = {393,50},
    [18] = {250,40}, [9] = {154,295}, [14] = {154,40}, [10] = {154,320}
};

static const SIZE *panel_size(int part)
{
    if ((unsigned)part >= sizeof(panel_sizes)/sizeof(*panel_sizes) ||
        !panel_sizes[part].cx) return NULL;
    return &panel_sizes[part];
}

UXTHEME_API HTHEME OpenThemeData(void *hwnd, const WCHAR *name)
{
    WCHAR classes[256];
    if (hwnd) {
        HANDLE user = GetModuleHandleW(L"user32.dll");
        BOOL (*get)(void *,WCHAR *) = user ? GetProcAddress(user,"SvGetThemeClasses") : NULL;
        if (get && get(hwnd,classes)) name = classes;
    }
    if (!name || !*name) return NULL;
    const WCHAR *base = name;
    for (const WCHAR *p = name; *p; ++p)
        if (*p == ':' && p[1] == ':') base = p + 2;
    int id = equal(base,L"STARTPANELPRIV") ? 6 : equal(name, L"BUTTON") ? 1 : equal(name, L"EDIT") ? 2 :
             equal(name, L"STATIC") ? 3 :
             (equal(name,L"TASKBAND2") || equal(name,L"TASKBAND2COMPOSITED::TASKBAND2")) ? 5 : 4;
    THEME *theme = HeapAlloc(GetProcessHeap(), 0, sizeof(*theme));
    if (!theme) return NULL;
    theme->window = hwnd;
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
    } else if (id == 6) {
        bg = part == 6 || part == 17 ? RGB(255,255,255) : RGB(219,232,245);
        edge = RGB(147,171,193);
    } else if (id == 4 || id == 5) {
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
    /* Sizing margins describe fixed borders. Content padding also leaves
     * room around the glyph and must include those borders. */
    if (kind(theme)==5 && part==5 && property==3602 /* TMT_CONTENTMARGINS */)
        *margins = (MARGINS){10,10,2,2};
    else
        *margins = (MARGINS){2,2,2,2};
    return S_OK;
}

UXTHEME_API HRESULT GetThemePartSize(HTHEME theme, HDC dc, int part,
                                     int state, RECT *rect, int mode,
                                     SIZE *size)
{
    (void)dc; (void)part; (void)state; (void)mode;
    if (!kind(theme)) return E_HANDLE;
    if (!size) return E_INVALIDARG;
    if (kind(theme)==6 && panel_size(part) && mode != 2) {
        *size = *panel_size(part);
    } else if (kind(theme)==5 && (part==13 || part==14)) {
        *size = (SIZE){8,8};
    } else if (mode==2 && rect && rect->right > rect->left && rect->bottom > rect->top) {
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
    if (!window) return E_HANDLE;
    HANDLE user = GetModuleHandleW(L"user32.dll");
    BOOL (*set)(void *,const WCHAR *,const WCHAR *) =
        user ? GetProcAddress(user,"SvSetThemeNames") : NULL;
    return set && set(window,application,classes) ? S_OK : E_HANDLE;
}

typedef struct {
    HDC target, memory;
    int format;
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
    buffer->format = format;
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

UXTHEME_API HTHEME GetWindowTheme(void *window)
{
    if (!window) return NULL;
    lock();
    THEME *t = themes;
    while (t && t->window != window) t = t->next;
    unlock();
    return t;
}

__declspec(dllimport) unsigned long long SvNtUserRedirection(unsigned);
UXTHEME_API BOOL IsCompositionActive(void)
{ return SvNtUserRedirection(0) != 0; }

UXTHEME_API BOOL IsThemePartDefined(HTHEME theme, int part, int state)
{
    int id = kind(theme);
    if (!id || part < 0 || state < 0) return FALSE;
    if (!part) return TRUE;
    if (id == 1) return part == BP_PUSHBUTTON || part == BP_RADIOBUTTON || part == BP_CHECKBOX;
    if (id == 2) return part == EP_EDITTEXT || part == EP_EDITBORDER_NOSCROLL;
    if (id == 6) return panel_size(part) != NULL;
    return id == 3 || id == 4;
}

UXTHEME_API HRESULT GetThemeBackgroundExtent(HTHEME theme, HDC dc, int part, int state,
                                             const RECT *content, RECT *extent)
{
    (void)dc; (void)part; (void)state;
    if (!kind(theme)) return E_HANDLE;
    if (!content || !extent || content->left < -2147483646 || content->top < -2147483646 ||
        content->right > 2147483645 || content->bottom > 2147483645) return E_INVALIDARG;
    *extent = (RECT){content->left - 2, content->top - 2, content->right + 2, content->bottom + 2};
    return S_OK;
}

UXTHEME_API HRESULT GetThemeBackgroundRegion(HTHEME theme, HDC dc, int part, int state,
                                             const RECT *bounds, HRGN *out)
{
    (void)dc; (void)part; (void)state;
    if (!out || !bounds) return E_INVALIDARG;
    *out = NULL;
    if (!kind(theme)) return E_HANDLE;
    *out = CreateRectRgnIndirect(bounds);
    return *out ? S_OK : (HRESULT)0x8007000eu;
}

#define THEME_PROPERTY_ABSENT ((HRESULT)0x80070490u)
UXTHEME_API HRESULT GetThemeBool(HTHEME theme, int part, int state, int property, BOOL *out)
{
    (void)part; (void)state;
    if (!kind(theme)) return E_HANDLE;
    if (!out) return E_INVALIDARG;
    if (property == 2201 || property == 2203) { *out = FALSE; return S_OK; }
    return THEME_PROPERTY_ABSENT;
}

UXTHEME_API HRESULT GetThemeMetric(HTHEME theme, HDC dc, int part, int state,
                                    int property, int *out)
{
    (void)dc; (void)part; (void)state;
    int id = kind(theme);
    if (!id) return E_HANDLE;
    if (!out) return E_INVALIDARG;
    if (property != 2403) return THEME_PROPERTY_ABSENT; /* TMT_BORDERSIZE */
    *out = id == 3 ? 0 : 1;
    return S_OK;
}

UXTHEME_API HRESULT GetThemeRect(HTHEME theme, int part, int state, int property, RECT *out)
{
    (void)part; (void)state; (void)property;
    if (!kind(theme)) return E_HANDLE;
    if (!out) return E_INVALIDARG;
    if (kind(theme) == 6 && property == 5002) { /* TMT_DEFAULTPANESIZE */
        const SIZE *size = panel_size(part);
        if (size) {
            *out = (RECT){0,0,size->cx,size->cy};
            return S_OK;
        }
    }
    return THEME_PROPERTY_ABSENT;
}

UXTHEME_API HRESULT DrawThemeText(HTHEME theme, HDC dc, int part, int state,
                                  const WCHAR *text, int count, DWORD flags,
                                  DWORD flags2, const RECT *rect)
{
    DTTOPTS opts = {0};
    opts.size = sizeof(opts);
    opts.flags = 1;
    HRESULT hr = GetThemeColor(theme, part, state, TMT_TEXTCOLOR, &opts.text_color);
    if (hr < 0) return hr;
    if (flags2 & 1) opts.text_color = RGB(131,131,131);
    return DrawThemeTextEx(theme, dc, part, state, text, count, flags, rect, &opts);
}

UXTHEME_API HRESULT BufferedPaintClear(PAINT_BUFFER *buffer, const RECT *area)
{
    if (!buffer) return E_HANDLE;
    RECT r = buffer->rect;
    if (area) {
        if (area->left > r.left) r.left = area->left;
        if (area->top > r.top) r.top = area->top;
        if (area->right < r.right) r.right = area->right;
        if (area->bottom < r.bottom) r.bottom = area->bottom;
    }
    if (r.left >= r.right || r.top >= r.bottom) return S_OK;
    if (!buffer->bits)
        return PatBlt(buffer->memory, r.left, r.top, r.right - r.left,
                      r.bottom - r.top, 0x42 /* BLACKNESS */) ? S_OK : (HRESULT)0x80004005u;
    int stride = buffer->rect.right - buffer->rect.left;
    for (LONG y = r.top; y < r.bottom; ++y) {
        int row = buffer->format == 1 ? buffer->rect.bottom - y - 1 : y - buffer->rect.top;
        DWORD *pixels = (DWORD *)buffer->bits + row * stride;
        for (LONG x = r.left; x < r.right; ++x) pixels[x - buffer->rect.left] = 0;
    }
    return S_OK;
}

/* USER32 and COMCTL32 import UXTHEME themselves. Resolve calls into those
 * clients only after their DLLs have been initialized. */

__declspec(dllimport) int SaveDC(HDC);
__declspec(dllimport) BOOL RestoreDC(HDC, int);
__declspec(dllimport) int IntersectClipRect(HDC, int, int, int, int);

UXTHEME_API HRESULT DrawThemeIcon(HTHEME theme, HDC dc, int part, int state,
                                  const RECT *rect, HANDLE list, int index)
{
    (void)part; (void)state;
    if (!kind(theme)) return E_HANDLE;
    if (!rect || !dc || !list) return E_INVALIDARG;
    HANDLE module = GetModuleHandleW(L"comctl32.dll");
    BOOL (*draw)(HANDLE,int,HDC,int,int,UINT) = module ? GetProcAddress(module, "ImageList_Draw") : NULL;
    if (!draw) return E_NOTIMPL;
    return draw(list, index, dc, rect->left, rect->top, 1) ? S_OK : (HRESULT)0x80004005u;
}

UXTHEME_API HRESULT DrawThemeParentBackground(void *window, HDC dc, const RECT *rect)
{
    if (!window || !dc) return E_INVALIDARG;
    HANDLE user = GetModuleHandleW(L"user32.dll");
    if (!user) return E_NOTIMPL;
    void *(*parent_of)(void *) = GetProcAddress(user, "GetParent");
    int (*map)(void *,void *,POINT *,UINT) = GetProcAddress(user, "MapWindowPoints");
    long long (*send)(void *,UINT,ULONG_PTR,long long) = GetProcAddress(user, "SendMessageW");
    if (!parent_of || !map || !send) return E_NOTIMPL;
    void *parent = parent_of(window);
    if (!parent) return 1;
    POINT origin = {0,0};
    map(parent, window, &origin, 1);
    int saved = SaveDC(dc);
    if (!saved) return E_HANDLE;
    if (rect) IntersectClipRect(dc, rect->left, rect->top, rect->right, rect->bottom);
    if (!SetViewportOrgEx(dc, origin.x, origin.y, NULL)) { RestoreDC(dc, saved); return E_HANDLE; }
    send(parent, 0x14, (ULONG_PTR)dc, 0);
    send(parent, 0x318, (ULONG_PTR)dc, 4); /* WM_PRINTCLIENT, PRF_CLIENT */
    RestoreDC(dc, saved);
    return S_OK;
}

/* Win7 Explorer queries a window before walking its root/owner chain.
 * Svindows uses the window's live theme association for this predicate. */
BOOL UxThemeWindowActive(void *window)
{
    return window && IsThemeActive() && GetWindowTheme(window) != NULL;
}

__declspec(dllimport) ULONG_PTR SvNtUserSetNonClientTheme(void *, DWORD, DWORD);

UXTHEME_API HRESULT SetWindowThemeAttribute(void *window, int attribute,
                                           const void *value, DWORD size)
{
    typedef struct { DWORD flags, mask; } WTA_OPTIONS;
    if (attribute != 1 /* WTA_NONCLIENT */ || !value || size != sizeof(WTA_OPTIONS))
        return E_INVALIDARG;
    const WTA_OPTIONS *options = value;
    return SvNtUserSetNonClientTheme(window, options->flags, options->mask) ? S_OK : E_HANDLE;
}
