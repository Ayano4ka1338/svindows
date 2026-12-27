__declspec(dllimport) UINT GetDoubleClickTime(void);
__declspec(dllimport) BOOL GetCursorPos(POINT *);
__declspec(dllimport) UINT_PTR SetTimer(HWND, UINT_PTR, UINT, void *);
__declspec(dllimport) BOOL KillTimer(HWND, UINT_PTR);

typedef struct {
    UINT Size, Flags;
    HWND Owner;
    UINT_PTR Id;
    RECT Bounds;
    HINSTANCE Instance;
    WCHAR *Text;
    LPARAM Param;
    void *Reserved;
} SV_TOOL;

typedef struct {
    SV_DSA *Tools;
    int Current, MaxWidth;
    UINT Delay[4];
    BOOL Active;
    WCHAR Caption[512];
} SV_TOOLTIP;

static int tip_find(SV_TOOLTIP *tip, const SV_TOOL *key)
{
    if (!key || key->Size < 56) return -1;
    for (int i = 0; i < tip->Tools->Count; ++i) {
        SV_TOOL *tool = DSA_GetItemPtr(tip->Tools, i);
        if (tool->Id == key->Id && tool->Owner == key->Owner) return i;
    }
    return -1;
}

static void tip_hide(HWND hwnd, SV_TOOLTIP *tip)
{
    KillTimer(hwnd, 1);
    KillTimer(hwnd, 2);
    tip->Current = -1;
    ShowWindow(hwnd, SW_HIDE);
}

static void tip_show(HWND hwnd, SV_TOOLTIP *tip)
{
    SV_TOOL *tool = DSA_GetItemPtr(tip->Tools, tip->Current);
    if (!tool || !tip->Active || !tool->Text) return;
    if ((UINT_PTR)tool->Text <= 65535) {
        if (!LoadStringW(tool->Instance, (UINT)(UINT_PTR)tool->Text, tip->Caption, 512)) return;
    } else {
        const WCHAR *text = tool->Text;
        struct {
            NMHDR hdr;
            WCHAR *text;
            WCHAR buffer[80];
            HINSTANCE instance;
            UINT flags;
            LPARAM param;
        } request = {0};
        if (text == (WCHAR *)-1) {
            request.hdr = (NMHDR){hwnd, tool->Id, (UINT)-530};
            request.text = request.buffer;
            request.param = tool->Param;
            SendMessageW(tool->Owner, WM_NOTIFY, tool->Id, (LPARAM)&request);
            if ((SV_TOOLTIP *)GetWindowLongPtrW(hwnd, -21) != tip) return;
            text = request.text;
            if ((UINT_PTR)text <= 65535 || text == (WCHAR *)-1) return;
        }
        int i = 0;
        while (i < 511 && text[i]) { tip->Caption[i] = text[i]; ++i; }
        tip->Caption[i] = 0;
    }
    if (!tip->Caption[0]) return;
    POINT pt = {0};
    GetCursorPos(&pt);
    HDC dc = GetDC(hwnd);
    if (!dc) return;
    int len = 0;
    while (tip->Caption[len]) ++len;
    SIZE size = {0};
    GetTextExtentPoint32W(dc, tip->Caption, len, &size);
    ReleaseDC(hwnd, dc);
    if (tip->MaxWidth > 0 && size.cx > tip->MaxWidth) size.cx = tip->MaxWidth;
    SetWindowPos(hwnd, 0, pt.x + 12, pt.y + 18, size.cx + 10, size.cy + 6, SWP_NOACTIVATE);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    InvalidateRect(hwnd, 0, TRUE);
    SetTimer(hwnd, 2, tip->Delay[2], 0);
}

static void tip_delay(SV_TOOLTIP *tip, UINT kind, int value)
{
    UINT base = GetDoubleClickTime();
    if (!kind && value > 0) base = value;
    if (kind > 3) return;
    if (!kind || value < 0) {
        if (!kind || kind == 1) tip->Delay[1] = base / 5;
        if (!kind || kind == 2) tip->Delay[2] = base * 10;
        if (!kind || kind == 3) tip->Delay[3] = base;
    } else tip->Delay[kind] = value;
}

static void tip_release(SV_TOOL *tool)
{
    if ((UINT_PTR)tool->Text > 65535 && tool->Text != (WCHAR *)-1)
        SvComctlFree(tool->Text);
}

static LRESULT tooltip_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        SV_TOOLTIP *tip = SvComctlAlloc(sizeof(*tip));
        if (!tip) return FALSE;
        tip->Tools = DSA_Create(sizeof(SV_TOOL), 4);
        if (!tip->Tools) { SvComctlFree(tip); return FALSE; }
        tip->Current = tip->MaxWidth = -1;
        tip->Active = TRUE;
        tip_delay(tip, 0, 0);
        SetWindowLongPtrW(hwnd, -21, (LONG_PTR)tip);
        return TRUE;
    }
    SV_TOOLTIP *tip = (SV_TOOLTIP *)GetWindowLongPtrW(hwnd, -21);
    if (!tip) return DefWindowProcW(hwnd, msg, wp, lp);
    SV_TOOL *key = (SV_TOOL *)lp;
    switch (msg) {
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, -21, 0);
        for (int i = 0; i < tip->Tools->Count; ++i) tip_release(DSA_GetItemPtr(tip->Tools, i));
        DSA_Destroy(tip->Tools);
        SvComctlFree(tip);
        break;
    case 0x401: /* TTM_ACTIVATE */
        tip->Active = !!wp;
        if (!wp) tip_hide(hwnd, tip);
        return 0;
    case 0x403: tip_delay(tip, (UINT)wp, (short)lp); return 0;
    case 0x415: return wp < 4 ? tip->Delay[wp] : 0;
    case 0x40d: return tip->Tools->Count;
    case 0x418: {
        int old = tip->MaxWidth;
        tip->MaxWidth = (int)lp;
        return old;
    }
    case 0x419: return tip->MaxWidth;
    case 0x41c: tip_hide(hwnd, tip); return 0;
    case 0x432: /* TTM_ADDTOOLW */
    case 0x436: /* TTM_SETTOOLINFOW */
    case 0x439: { /* TTM_UPDATETIPTEXTW */
        if (!key || key->Size < 56 || key->Size > sizeof(*key)) return FALSE;
        int i = tip_find(tip, key);
        if (msg != 0x432 && i < 0) return FALSE;
        SV_TOOL tool = {0};
        dsa_move((void *)&tool, (void *)key, key->Size);
        if ((UINT_PTR)key->Text > 65535 && key->Text != (WCHAR *)-1) {
            tool.Text = 0;
            if (!Str_SetPtrW(&tool.Text, key->Text)) return FALSE;
        }
        if (msg == 0x432) {
            if (DSA_InsertItem(tip->Tools, tip->Tools->Count, &tool) >= 0) return TRUE;
            tip_release(&tool);
            return FALSE;
        }
        SV_TOOL *old = DSA_GetItemPtr(tip->Tools, i);
        tip_release(old);
        if (msg == 0x439) { old->Instance = tool.Instance; old->Text = tool.Text; }
        else *old = tool;
        return TRUE;
    }
    case 0x433: case 0x434: case 0x435: {
        int i = tip_find(tip, key);
        if (i < 0) return FALSE;
        SV_TOOL *tool = DSA_GetItemPtr(tip->Tools, i);
        if (msg == 0x433) {
            tip_release(tool);
            DSA_DeleteItem(tip->Tools, i);
            if (tip->Current == i) tip_hide(hwnd, tip);
            else if (tip->Current > i) --tip->Current;
        } else if (msg == 0x434) tool->Bounds = key->Bounds;
        else {
            key->Flags = tool->Flags;
            key->Bounds = tool->Bounds;
            key->Instance = tool->Instance;
            if (key->Size >= 64) key->Param = tool->Param;
        }
        return TRUE;
    }
    case 0x40b: { /* TTM_RELAYEVENT */
        MSG *event = (MSG *)lp;
        if (!event || !tip->Active) return 0;
        if (event->message != WM_MOUSEMOVE) { tip_hide(hwnd, tip); return 0; }
        int x = (short)event->lParam, y = (short)(event->lParam >> 16);
        int hit = -1;
        for (int i = 0; i < tip->Tools->Count; ++i) {
            SV_TOOL *tool = DSA_GetItemPtr(tip->Tools, i);
            RECT r = tool->Bounds;
            if ((tool->Flags & 1) ? (HWND)tool->Id == event->hwnd :
                tool->Owner == event->hwnd && x >= r.left && x < r.right && y >= r.top && y < r.bottom) {
                hit = i;
                break;
            }
        }
        if (hit != tip->Current) {
            tip_hide(hwnd, tip);
            tip->Current = hit;
            if (hit >= 0) SetTimer(hwnd, 1, tip->Delay[3], 0);
        }
        return 0;
    }
    case WM_TIMER:
        KillTimer(hwnd, wp);
        if (wp == 1) tip_show(hwnd, tip);
        if (wp == 2) tip_hide(hwnd, tip);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (dc) {
            RECT r;
            GetClientRect(hwnd, &r);
            SvComctlFill(dc, &r, GetSysColor(24));
            r.left += 5;
            SetTextColor(dc, GetSysColor(23));
            SetBkMode(dc, 1);
            DrawTextW(dc, tip->Caption, -1, &r, DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
