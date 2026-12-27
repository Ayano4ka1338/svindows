__declspec(dllimport) BOOL IsWindow(HWND);
typedef struct {
    HWND Child;
    int Offset, Border, Button, Limit;
    COLORREF Background;
    BOOL Forward, Horizontal, Layout;
} SV_PAGER;

static void pager_layout(HWND hwnd, SV_PAGER *p)
{
    if (!p->Child || p->Layout) return;
    RECT r;
    if (!GetClientRect(hwnd, &r)) return;
    p->Layout = TRUE;
    int width = r.right - 2 * p->Border, height = r.bottom - 2 * p->Border;
    if (width < 0) width = 0;
    if (height < 0) height = 0;
    struct { NMHDR hdr; DWORD flag; int width, height; } size = {
        {hwnd, (UINT_PTR)GetWindowLongPtrW(hwnd, -12), (UINT)-902},
        p->Horizontal ? 1u : 2u, width, height
    };
    SendMessageW(GetParent(hwnd), WM_NOTIFY, size.hdr.idFrom, (LPARAM)&size);
    if ((SV_PAGER *)GetWindowLongPtrW(hwnd, -21) != p) return;
    p->Limit = p->Horizontal ? size.width - width : size.height - height;
    if (p->Limit < 0) p->Limit = 0;
    if (p->Offset > p->Limit) p->Offset = p->Limit;
    int x = p->Border, y = p->Border;
    if (p->Horizontal) { x -= p->Offset; width += p->Limit; }
    else { y -= p->Offset; height += p->Limit; }
    SetWindowPos(p->Child, 0, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    if ((SV_PAGER *)GetWindowLongPtrW(hwnd, -21) == p) p->Layout = FALSE;
}

static LRESULT pager_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        SV_PAGER *p = SvComctlAlloc(sizeof(*p));
        if (!p) return FALSE;
        p->Horizontal = ((CREATESTRUCTW *)lp)->style & 1;
        p->Button = 12;
        p->Background = GetSysColor(15);
        SetWindowLongPtrW(hwnd, -21, (LONG_PTR)p);
        return TRUE;
    }
    SV_PAGER *p = (SV_PAGER *)GetWindowLongPtrW(hwnd, -21);
    if (!p) return DefWindowProcW(hwnd, msg, wp, lp);
    int old;
    switch (msg) {
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, -21, 0);
        SvComctlFree(p);
        break;
    case WM_COMMAND: case WM_NOTIFY:
        return SendMessageW(GetParent(hwnd), msg, wp, lp);
    case WM_MOUSEMOVE:
        if (p->Forward && p->Child) PostMessageW(p->Child, msg, wp, lp);
        break;
    case 0x1401: /* PGM_SETCHILD */
        p->Child = IsWindow((HWND)lp) ? (HWND)lp : 0;
        p->Offset = 0;
        pager_layout(hwnd, p);
        return 0;
    case WM_SIZE: case 0x1402: pager_layout(hwnd, p); return 0;
    case 0x1403: p->Forward = !!wp; return 0;
    case 0x1404:
        old = p->Background; p->Background = (COLORREF)lp;
        InvalidateRect(hwnd, 0, TRUE);
        return old;
    case 0x1405: return p->Background;
    case 0x1406:
        old = p->Border;
        if (lp >= 0 && lp <= 32767) p->Border = (int)lp;
        pager_layout(hwnd, p);
        return old;
    case 0x1407: return p->Border;
    case 0x1408:
        p->Offset = (int)lp < 0 ? 0 : (int)lp;
        pager_layout(hwnd, p);
        return 0;
    case 0x1409: return p->Offset;
    case 0x140a:
        old = p->Button;
        if (lp > 0 && lp <= 32767) p->Button = (int)lp;
        return old;
    case 0x140b: return p->Button;
    case 0x140c: return lp == 0 ? p->Offset > 0 : lp == 1 && p->Offset < p->Limit;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (dc) SvComctlFill(dc, &ps.rcPaint, p->Background);
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
