/* Single-anchor SysLink. Keep the markup as the window text and measure
 * just the visible label. Notification strings belong to the control. */
__declspec(dllimport) LONG_PTR GetWindowLongPtrW(HWND, int);
__declspec(dllimport) LONG_PTR SetWindowLongPtrW(HWND, int, LONG_PTR);

typedef struct {
    NMHDR Header;
    UINT Mask;
    int Index;
    UINT State, StateMask;
    WCHAR Id[48], Url[2084];
} SV_LINK_NOTIFY;

typedef struct {
    SV_LINK_NOTIFY Notify;
    WCHAR *Label;
    int Length;
    HFONT Font;
    BOOL Pressed, Anchor;
} SV_LINK;

static WCHAR link_lower(WCHAR c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static BOOL link_parse(SV_LINK *link, const WCHAR *text)
{
    if (!text) text = L"";
    WCHAR *label = 0;
    if (!Str_SetPtrW(&label, text)) return FALSE;
    link->Notify.Id[0] = link->Notify.Url[0] = 0;
    link->Anchor = FALSE;
    int n = 0;
    while (*text) {
        if (text[0] == '<' && link_lower(text[1]) == 'a' &&
            (text[2] == ' ' || text[2] == '>')) {
            link->Anchor = TRUE;
            text += 2;
            while (*text && *text != '>') {
                while (*text == ' ') ++text;
                const WCHAR *key = text;
                while (*text && *text != '=' && *text != '>') ++text;
                if (*text != '=') break;
                int len = (int)(text++ - key);
                WCHAR *out = 0;
                int capacity = 0;
                if (len == 2 && link_lower(key[0]) == 'i' && link_lower(key[1]) == 'd') {
                    out = link->Notify.Id;
                    capacity = 48;
                }
                if (len == 4 && link_lower(key[0]) == 'h' && link_lower(key[1]) == 'r' &&
                    link_lower(key[2]) == 'e' && link_lower(key[3]) == 'f') {
                    out = link->Notify.Url;
                    capacity = 2084;
                }
                WCHAR quote = *text;
                if (quote != '"' && quote != 39) continue;
                ++text;
                while (*text && *text != quote) {
                    if (capacity > 1) { *out++ = *text; --capacity; }
                    ++text;
                }
                if (out) *out = 0;
                if (*text) ++text;
            }
            if (*text) ++text;
        } else if (text[0] == '<' && text[1] == '/' && link_lower(text[2]) == 'a' &&
                   text[3] == '>') text += 4;
        else label[n++] = *text++;
    }
    label[n] = 0;
    SvComctlFree(link->Label);
    link->Label = label;
    link->Length = n;
    return TRUE;
}

static LRESULT link_notify(HWND hwnd, SV_LINK *link, UINT code)
{
    link->Notify.Header = (NMHDR){hwnd, (UINT_PTR)GetWindowLongPtrW(hwnd, -12), code};
    return SendMessageW(GetParent(hwnd), WM_NOTIFY, link->Notify.Header.idFrom,
                        (LPARAM)&link->Notify);
}

static LRESULT link_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        SV_LINK *link = SvComctlAlloc(sizeof(*link));
        if (!link || !link_parse(link, ((CREATESTRUCTW *)lp)->lpszName)) {
            SvComctlFree(link);
            return FALSE;
        }
        SetWindowLongPtrW(hwnd, -21, (LONG_PTR)link);
        return TRUE;
    }
    SV_LINK *link = (SV_LINK *)GetWindowLongPtrW(hwnd, -21);
    if (!link) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, -21, 0);
        SvComctlFree(link->Label);
        SvComctlFree(link);
        break;
    case WM_SETTEXT:
        if (!link_parse(link, (const WCHAR *)lp)) return FALSE;
        InvalidateRect(hwnd, 0, TRUE);
        break;
    case WM_SETFONT:
        link->Font = (HFONT)wp;
        if (lp) InvalidateRect(hwnd, 0, TRUE);
        return 0;
    case WM_GETFONT: return (LRESULT)link->Font;
    case 0x87: return 8 | (wp == 13 ? 4 : 0); /* WM_GETDLGCODE */
    case WM_LBUTTONDOWN:
        if (link->Anchor) { link->Pressed = TRUE; SetFocus(hwnd); SetCapture(hwnd); }
        return 0;
    case WM_LBUTTONUP:
        if (link->Pressed) {
            link->Pressed = FALSE;
            ReleaseCapture();
            RECT r;
            int x = (short)lp, y = (short)(lp >> 16);
            if (GetClientRect(hwnd, &r) && x >= 0 && y >= 0 && x < r.right && y < r.bottom)
                return link_notify(hwnd, link, (UINT)-2);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == 13 && link->Anchor) return link_notify(hwnd, link, (UINT)-4);
        break;
    case WM_PAINT:
    case 0x701: { /* LM_GETIDEALHEIGHT / LM_GETIDEALSIZE */
        PAINTSTRUCT paint;
        HDC dc = msg == WM_PAINT ? BeginPaint(hwnd, &paint) : GetDC(hwnd);
        SIZE size = {0};
        if (dc) {
            HGDIOBJ old = SelectObject(dc, link->Font ? link->Font : GetStockObject(DEFAULT_GUI_FONT));
            GetTextExtentPoint32W(dc, link->Label, link->Length, &size);
            if (msg == WM_PAINT) {
                RECT r;
                GetClientRect(hwnd, &r);
                SetBkMode(dc, 1);
                SetTextColor(dc, link->Anchor ? RGB(0, 102, 204) : RGB(0, 0, 0));
                DrawTextW(dc, link->Label, link->Length, &r, DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
            }
            if (old) SelectObject(dc, old);
        }
        if (msg == WM_PAINT) { EndPaint(hwnd, &paint); return 0; }
        if (dc) ReleaseDC(hwnd, dc);
        if (lp) *(SIZE *)lp = size;
        return size.cy;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static BOOL register_link(void)
{
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = link_proc;
    wc.lpszClassName = L"SysLink";
    return RegisterClassExW(&wc) != 0;
}
