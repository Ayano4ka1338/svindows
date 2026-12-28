#include <Uxtheme.h>
#define SV_CLR_DEFAULT 0xff000000u
#define SV_CLR_NONE 0xffffffffu

/* REBARBANDINFOW has several versions. Access only fields covered by
 * cbSize and fMask, and own the text independently of the caller. */
__declspec(dllimport) HWND SetParent(HWND, HWND);
typedef struct {
    UINT Size, Mask, Style;
    COLORREF Foreground, Background;
    WCHAR *Text;
    UINT Length;
    int Image;
    HWND Child;
    UINT MinWidth, MinHeight, Width;
    HBITMAP Bitmap;
    UINT Id, Height, MaxHeight, Integral, Ideal;
    LPARAM Param;
    UINT Header;
    RECT Chevron;
    UINT ChevronState;
} SV_BAND_INFO;

typedef struct {
    SV_BAND_INFO Info;
    RECT Rect;
    int Row;
} SV_BAND;

typedef struct {
    SV_DSA *Bands;
    HWND Notify, Tooltip;
    HTHEME Theme;
    HANDLE Images;
    COLORREF Background, Foreground;
    int Height, Rows;
    BOOL Layout, Vertical, Unicode;
} SV_REBAR;

static BOOL band_fields(SV_BAND_INFO *dst, const SV_BAND_INFO *src, BOOL query)
{
    const SV_BAND_INFO *request = query ? dst : src;
    if (!request || request->Size < 8) return FALSE;
    UINT mask = request->Mask, size = request->Size;
#define HAS_FIELD(bit, field) ((mask & (bit)) && size >= __builtin_offsetof(SV_BAND_INFO, field) + sizeof(dst->field))
#define COPY_FIELD(bit, field) if (HAS_FIELD(bit, field)) dst->field = src->field
    if (HAS_FIELD(4, Length)) {
        if (query) {
            if (dst->Text && dst->Length) {
                UINT n = 0;
                while (src->Text && src->Text[n] && n + 1 < dst->Length) {
                    dst->Text[n] = src->Text[n];
                    ++n;
                }
                dst->Text[n] = 0;
            }
        } else if (!Str_SetPtrW(&dst->Text, src->Text)) return FALSE;
    }
    COPY_FIELD(1, Style);
    COPY_FIELD(2, Foreground);
    COPY_FIELD(2, Background);
    COPY_FIELD(8, Image);
    COPY_FIELD(16, Child);
    COPY_FIELD(32, MinWidth);
    COPY_FIELD(32, MinHeight);
    COPY_FIELD(32, Height);
    COPY_FIELD(32, MaxHeight);
    COPY_FIELD(32, Integral);
    COPY_FIELD(64, Width);
    COPY_FIELD(128, Bitmap);
    COPY_FIELD(256, Id);
    COPY_FIELD(512, Ideal);
    COPY_FIELD(1024, Param);
    COPY_FIELD(2048, Header);
    COPY_FIELD(4096, Chevron);
    COPY_FIELD(8192, ChevronState);
#undef COPY_FIELD
#undef HAS_FIELD
    return TRUE;
}

static int band_dimension(UINT value)
{
    return value > 32767 ? 0 : (int)value;
}

static void rebar_layout(HWND hwnd, SV_REBAR *bar)
{
    RECT client;
    if (bar->Layout || !GetClientRect(hwnd, &client)) return;
    bar->Layout = TRUE;
    int extent = bar->Vertical ? client.bottom : client.right;
    int start = 0, top = 0, rows = 0;
    while (start < bar->Bands->Count) {
        int end = start, used = 0, height = 0, last = -1;
        for (; end < bar->Bands->Count; ++end) {
            SV_BAND *band = DSA_GetItemPtr(bar->Bands, end);
            SV_BAND_INFO *info = &band->Info;
            if ((info->Style & 8) || (bar->Vertical && (info->Style & 16))) {
                band->Row = -1;
                band->Rect = (RECT){0};
                continue;
            }
            int minimum = band_dimension(info->MinWidth) + band_dimension(info->Header);
            int width = band_dimension(info->Width);
            if (width < minimum) width = minimum;
            if (last >= 0 && ((info->Style & 1) || used + minimum > extent)) break;
            if (width > extent - used && extent - used >= minimum) width = extent - used;
            int h = band_dimension(info->Height);
            if (h < band_dimension(info->MinHeight)) h = band_dimension(info->MinHeight);
            if (h > height) height = h;
            band->Row = rows;
            band->Rect = (RECT){used, top, used + width, top};
            used += width;
            last = end;
        }
        if (last < 0) break;
        if (!height) height = 24;
        for (int i = start; i < end; ++i) {
            SV_BAND *band = DSA_GetItemPtr(bar->Bands, i);
            if (band->Row < 0) continue;
            RECT r = band->Rect;
            if (i == last && used < extent && !(band->Info.Style & 2)) r.right = extent;
            r.bottom = top + height;
            band->Rect = bar->Vertical ? (RECT){r.top, r.left, r.bottom, r.right} : r;
        }
        ++rows;
        top += height;
        start = end;
    }
    int old = bar->Height;
    bar->Rows = rows;
    bar->Height = top;
    /* CCS_NORESIZE leaves both dimensions to the parent. Otherwise the
     * cross-axis extent follows the actual rows, even after WM_SIZE. */
    if (rows && !(GetWindowLongPtrW(hwnd, -16) & 4) &&
        top != (bar->Vertical ? client.right : client.bottom)) {
        SetWindowPos(hwnd, NULL, 0, 0, bar->Vertical ? top : extent,
                     bar->Vertical ? extent : top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if ((SV_REBAR *)GetWindowLongPtrW(hwnd, -21) != bar) return;
    }
    for (int i = 0; i < bar->Bands->Count; ++i) {
        SV_BAND *band = DSA_GetItemPtr(bar->Bands, i);
        HWND child = band->Info.Child;
        if (!child) continue;
        RECT r = band->Rect;
        if (bar->Vertical) r.top += band_dimension(band->Info.Header);
        else r.left += band_dimension(band->Info.Header);
        if (band->Row < 0) ShowWindow(child, SW_HIDE);
        else SetWindowPos(child, 0, r.left, r.top, r.right-r.left, r.bottom-r.top,
                          SWP_NOZORDER | SWP_NOACTIVATE | 0x40);
        if ((SV_REBAR *)GetWindowLongPtrW(hwnd, -21) != bar) return;
    }
    bar->Layout = FALSE;
    InvalidateRect(hwnd, 0, TRUE);
    if (old != top && bar->Notify) {
        NMHDR note = {hwnd, (UINT_PTR)GetWindowLongPtrW(hwnd, -12), (UINT)-831};
        SendMessageW(bar->Notify, WM_NOTIFY, note.idFrom, (LPARAM)&note);
    }
}

static void rebar_paint(HWND hwnd, SV_REBAR *bar, HDC dc, const RECT *clip)
{
    RECT client;
    GetClientRect(hwnd,&client);
    if (bar->Background == SV_CLR_DEFAULT) {
        if (!bar->Theme || DrawThemeBackground(bar->Theme,dc,6 /* RP_BACKGROUND */,0,&client,clip)<0)
            SvComctlFill(dc,clip,GetSysColor(15));
    } else if (bar->Background != SV_CLR_NONE) {
        SvComctlFill(dc,clip,bar->Background);
    } else {
        DrawThemeParentBackground(hwnd,dc,clip);
    }
    SetBkMode(dc,TRANSPARENT);
    SetTextColor(dc,bar->Foreground == SV_CLR_DEFAULT ? GetSysColor(18) : bar->Foreground);
    for (int i=0; i<bar->Bands->Count; ++i) {
        SV_BAND *b=DSA_GetItemPtr(bar->Bands,i);
        if (b->Row>=0 && b->Info.Text && !(b->Info.Style & 0x400))
            DrawTextW(dc,b->Info.Text,-1,&b->Rect,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
    }
}

static LRESULT rebar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        SV_REBAR *bar = SvComctlAlloc(sizeof(*bar));
        if (!bar) return FALSE;
        bar->Bands = DSA_Create(sizeof(SV_BAND), 4);
        if (!bar->Bands) { SvComctlFree(bar); return FALSE; }
        bar->Notify = ((CREATESTRUCTW *)lp)->hwndParent;
        bar->Vertical = !!(((CREATESTRUCTW *)lp)->style & 0x80);
        bar->Unicode = TRUE;
        bar->Background = bar->Foreground = SV_CLR_DEFAULT;
        bar->Theme = OpenThemeData(hwnd,L"REBAR");
        SetWindowLongPtrW(hwnd, -21, (LONG_PTR)bar);
        return TRUE;
    }
    SV_REBAR *bar = (SV_REBAR *)GetWindowLongPtrW(hwnd, -21);
    if (!bar) return DefWindowProcW(hwnd, msg, wp, lp);
    SV_BAND *band = DSA_GetItemPtr(bar->Bands, (int)wp);
    LRESULT old;
    switch (msg) {
    case 0x200b: /* CCM_SETWINDOWTHEME */
        return SetWindowTheme(hwnd,(const WCHAR *)lp,NULL);
    case 0x031a: /* WM_THEMECHANGED */
        if (bar->Theme) CloseThemeData(bar->Theme);
        bar->Theme = OpenThemeData(hwnd,L"REBAR");
        InvalidateRect(hwnd,NULL,TRUE);
        return 0;
    case WM_NCDESTROY:
        if (bar->Theme) CloseThemeData(bar->Theme);
        SetWindowLongPtrW(hwnd, -21, 0);
        for (int i = 0; i < bar->Bands->Count; ++i) {
            SV_BAND *entry = DSA_GetItemPtr(bar->Bands, i);
            SvComctlFree(entry->Info.Text);
        }
        DSA_Destroy(bar->Bands);
        SvComctlFree(bar);
        break;
    case WM_SIZE: rebar_layout(hwnd, bar); return 0;
    case WM_COMMAND: case WM_NOTIFY:
        return SendMessageW(bar->Notify, msg, wp, lp);
    case 0x403: case 0x404: {
        struct { UINT size, mask; HANDLE images; } *info = (void *)lp;
        if (!info || info->size < sizeof(*info)) return FALSE;
        if (info->mask & 1) {
            if (msg == 0x403) info->images = bar->Images;
            else bar->Images = info->images;
        }
        return TRUE;
    }
    case 0x40a: case 0x40b: { /* RB_INSERTBANDW / RB_SETBANDINFOW */
        if (msg == 0x40a) {
            SV_BAND entry = {0};
            int i = (int)wp == -1 ? bar->Bands->Count : (int)wp;
            if (i < 0 || i > bar->Bands->Count || !band_fields(&entry.Info, (void *)lp, FALSE))
                return FALSE;
            if (DSA_InsertItem(bar->Bands, i, &entry) < 0) {
                SvComctlFree(entry.Info.Text);
                return FALSE;
            }
            band = DSA_GetItemPtr(bar->Bands, i);
        } else if (!band || !band_fields(&band->Info, (void *)lp, FALSE)) return FALSE;
        HWND child = band->Info.Child;
        if (child && GetParent(child) != hwnd) SetParent(child, hwnd);
        if ((SV_REBAR *)GetWindowLongPtrW(hwnd, -21) == bar) rebar_layout(hwnd, bar);
        return TRUE;
    }
    case 0x402:
        if (!band) return FALSE;
        SvComctlFree(band->Info.Text);
        DSA_DeleteItem(bar->Bands, (int)wp);
        rebar_layout(hwnd, bar);
        return TRUE;
    case 0x407: old = (LRESULT)bar->Notify; bar->Notify = (HWND)wp; return old;
    case 0x409:
        if (!band || !lp) return FALSE;
        *(RECT *)lp = band->Rect;
        return TRUE;
    case 0x40c: return bar->Bands->Count;
    case 0x40d: return bar->Rows;
    case 0x40e:
        for (int i = 0; i < bar->Bands->Count; ++i) {
            SV_BAND *b = DSA_GetItemPtr(bar->Bands, i);
            if (b->Row == (int)wp) return bar->Vertical ? b->Rect.right-b->Rect.left :
                                                        b->Rect.bottom-b->Rect.top;
        }
        return 0;
    case 0x410:
        for (int i = 0; i < bar->Bands->Count; ++i) {
            SV_BAND *b = DSA_GetItemPtr(bar->Bands, i);
            if (b->Info.Id == (UINT)wp) return i;
        }
        return -1;
    case 0x411: return (LRESULT)bar->Tooltip;
    case 0x412: bar->Tooltip = (HWND)wp; return 0;
    case 0x413: old = bar->Background; bar->Background = (COLORREF)lp; InvalidateRect(hwnd,0,TRUE); return old;
    case 0x414: return bar->Background;
    case 0x415: old = bar->Foreground; bar->Foreground = (COLORREF)lp; return old;
    case 0x416: return bar->Foreground;
    case 0x417: { /* RB_SIZETORECT */
        RECT *r = (RECT *)lp;
        if (r && !(GetWindowLongPtrW(hwnd,-16) & 4))
            SetWindowPos(hwnd,NULL,0,0,r->right-r->left,r->bottom-r->top,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if ((SV_REBAR *)GetWindowLongPtrW(hwnd,-21) != bar) return FALSE;
        rebar_layout(hwnd,bar);
        return TRUE;
    }
    case 0x41b: return bar->Height;
    case 0x41c: return band && band_fields((void *)lp, &band->Info, TRUE);
    case 0x422: case 0x428:
        if (lp) *(RECT *)lp = (RECT){0};
        return 0;
    case 0x423:
        if (!band) return FALSE;
        if (lp) band->Info.Style &= ~8u;
        else band->Info.Style |= 8;
        rebar_layout(hwnd, bar);
        return TRUE;
    case 0x427: {
        if (!band || lp < 0 || lp >= bar->Bands->Count) return FALSE;
        SV_BAND copy;
        dsa_move((void *)&copy, (const void *)band, sizeof(copy));
        DSA_DeleteItem(bar->Bands, (int)wp);
        DSA_InsertItem(bar->Bands, (int)lp, &copy);
        rebar_layout(hwnd, bar);
        return TRUE;
    }
    case 0x2005: old = bar->Unicode; bar->Unicode = !!wp; return old;
    case 0x2006: return bar->Unicode;
    case 0x0318: { /* WM_PRINTCLIENT */
        RECT client;
        GetClientRect(hwnd,&client);
        if (wp) rebar_paint(hwnd,bar,(HDC)wp,&client);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (dc) rebar_paint(hwnd,bar,dc,&ps.rcPaint);
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
