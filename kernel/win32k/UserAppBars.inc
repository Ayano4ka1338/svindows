/* Reference: Wine programs/explorer/appbar.c (appbar_cliprect,
 * send_poschanged). The desktop owns reservations across processes.
 * Use HWND generations, and withdraw reservations on window teardown. */
typedef struct { INT32 left, top, right, bottom; } BAR_RECT;
typedef struct {
    UINT32 size;
    UINT64 hwnd;
    UINT32 callback, edge;
    BAR_RECT rect;
    INT64 param;
} BAR_MESSAGE;
_Static_assert(sizeof(BAR_MESSAGE) == 48, "APPBARDATA Win64");

typedef struct {
    UINT64 hwnd;
    UINT32 callback, edge;
    BAR_RECT rect;
    BOOLEAN reserved;
} DESKTOP_BAR;
static DESKTOP_BAR desktop_bars[W32K_SLOTS];
static UINT32 desktop_bar_count;
static UINT64 auto_hide_bars[4];

static UINT32 bar_index(UINT64 hwnd)
{
    for (UINT32 i = 0; i < desktop_bar_count; ++i)
        if (desktop_bars[i].hwnd == hwnd) return i;
    return desktop_bar_count;
}

static void bar_positions_changed(UINT64 except)
{
    for (UINT32 i = 0; i < desktop_bar_count; ++i) {
        const DESKTOP_BAR *bar = desktop_bars + i;
        if (bar->hwnd != except && bar->callback)
            KiUserEnqueueMessage(bar->hwnd, bar->callback, 1 /* ABN_POSCHANGED */, 0, 0, 0);
    }
}

static void remove_desktop_bar(UINT64 hwnd)
{
    for (UINT32 i = 0; i < 4; ++i)
        if (auto_hide_bars[i] == hwnd) auto_hide_bars[i] = 0;
    UINT32 index = bar_index(hwnd);
    if (index == desktop_bar_count) return;
    --desktop_bar_count;
    for (; index < desktop_bar_count; ++index)
        desktop_bars[index] = desktop_bars[index + 1];
    bar_positions_changed(hwnd);
}

static void bar_clip_area(BAR_RECT *area, UINT32 edge, BAR_RECT rect)
{
    switch (edge) {
    case 0: if (area->left < rect.right) area->left = rect.right; break;
    case 1: if (area->top < rect.bottom) area->top = rect.bottom; break;
    case 2: if (area->right > rect.left) area->right = rect.left; break;
    case 3: if (area->bottom > rect.top) area->bottom = rect.top; break;
    }
}

static BAR_RECT bar_work_area(UINT32 before)
{
    BAR_RECT area = {0, 0, (INT32)GfxFramebuffer.Width, (INT32)GfxFramebuffer.Height};
    for (UINT32 i = 0; i < before; ++i) {
        const DESKTOP_BAR *bar = desktop_bars + i;
        if (!bar->reserved) continue;
        bar_clip_area(&area,bar->edge,bar->rect);
    }
    if (area.right < area.left) area.right = area.left;
    if (area.bottom < area.top) area.bottom = area.top;
    return area;
}

static BOOLEAN taskbar_position(BAR_MESSAGE *data)
{
    static const WCHAR tray[] = {'S','h','e','l','l','_','T','r','a','y','W','n','d',0};
    for (UINT16 i = 1; i < W32K_SLOTS; ++i) {
        W32K_WINDOW_STATE *w = &g_w32k[i];
        if (w->Kind != W32K_KIND_TASKBAR || !g_window_classes[i] ||
            !KiWideEqual(g_window_classes[i]->Name, tray)) continue;
        data->hwnd = KiUserWindowHandle(i);
        data->rect = (BAR_RECT){w->X, w->Y, w->X + w->W, w->Y + w->H};
        data->edge = w->W >= w->H ? (w->Y <= 0 ? 1 : 3) : (w->X <= 0 ? 0 : 2);
        return TRUE;
    }
    return FALSE;
}

/* The shell owns the taskbar, so it need not register itself as a client
 * of its own appbar service. Only a docked, visible bar reserves space. */
static BAR_RECT desktop_work_area(void)
{
    BAR_RECT area = bar_work_area(desktop_bar_count);
    BAR_MESSAGE bar = {0};
    if (taskbar_position(&bar) && g_w32k[(UINT16)bar.hwnd].Visible &&
        !auto_hide_bars[bar.edge]) {
        BAR_RECT r = bar.rect;
        INT32 sw = GfxFramebuffer.Width, sh = GfxFramebuffer.Height;
        if ((bar.edge == 0 && r.left == 0 && r.right < sw) ||
            (bar.edge == 1 && r.top == 0 && r.bottom < sh) ||
            (bar.edge == 2 && r.right == sw && r.left > 0) ||
            (bar.edge == 3 && r.bottom == sh && r.top > 0))
            bar_clip_area(&area,bar.edge,r);
    }
    return area;
}

static UINT64 desktop_bar_request(UINT32 message, BAR_MESSAGE *data)
{
    UINT64 hwnd = data->hwnd;
    UINT32 index = bar_index(hwnd);
    DESKTOP_BAR *bar = index < desktop_bar_count ? &desktop_bars[index] : NULL;
    switch (message) {
    case 4: { /* ABM_GETSTATE */
        if (!taskbar_position(data)) return 0;
        return 2 | (auto_hide_bars[data->edge] != 0);
    }
    case 5: return taskbar_position(data);
    case 7: return data->edge < 4 ? auto_hide_bars[data->edge] : 0;
    case 2: break; /* ABM_QUERYPOS can precede registration */
    default:
        if (!KiUserWindowValid(hwnd, TRUE) || g_window_destroying[(UINT16)hwnd]) return FALSE;
    }
    switch (message) {
    case 0: /* ABM_NEW */
        if (bar || index >= W32K_SLOTS || g_w32k[(UINT16)hwnd].Parent) return FALSE;
        desktop_bars[desktop_bar_count++] = (DESKTOP_BAR){.hwnd = hwnd, .callback = data->callback};
        return TRUE;
    case 1:
        remove_desktop_bar(hwnd);
        return TRUE;
    case 2: case 3: {
        if (data->edge > 3 || (message == 3 && !bar)) return FALSE;
        BAR_RECT area = bar_work_area(index);
        BAR_RECT *r = &data->rect;
        if (r->left < area.left) r->left = area.left;
        if (r->top < area.top) r->top = area.top;
        if (r->right > area.right) r->right = area.right;
        if (r->bottom > area.bottom) r->bottom = area.bottom;
        if (r->left > r->right || r->top > r->bottom) return FALSE;
        if (message == 3 && (!bar->reserved || bar->edge != data->edge ||
            memcmp(&bar->rect, r, sizeof(*r)))) {
            bar->edge = data->edge;
            bar->rect = *r;
            bar->reserved = TRUE;
            bar_positions_changed(hwnd);
        }
        return TRUE;
    }
    case 6: case 9: return bar != NULL;
    case 8: {
        if (data->edge > 3) return FALSE;
        UINT64 *owner = &auto_hide_bars[data->edge];
        if (data->param ? (*owner && *owner != hwnd) : *owner != hwnd) return FALSE;
        *owner = data->param ? hwnd : 0;
        return TRUE;
    }
    default: return FALSE;
    }
}

static UINT64 SvNtUserAppBar(UINT64 *a)
{
    UINT32 msg = (UINT32)a[0];
    if (!GfxAvailable()) return 0;
    if (msg == 0xffffffffu) { /* internal SPI_GETWORKAREA */
        if (!MmProbeForWrite(a[1], sizeof(BAR_RECT))) return 0;
        UINT64 flags = KiIrqSave();
        BAR_RECT rect = desktop_work_area();
        KiIrqRestore(flags);
        memcpy((void *)a[1], &rect, sizeof(rect));
        return 1;
    }
    if (!MmProbeForRead(a[1], sizeof(BAR_MESSAGE))) return 0;
    BAR_MESSAGE data;
    memcpy(&data, (void *)a[1], sizeof(data));
    if (data.size < sizeof(data)) return 0;
    BOOLEAN output = msg == 2 || msg == 3 || msg == 5;
    if (output && !MmProbeForWrite(a[1], sizeof(data))) return 0;
    UINT64 flags = KiIrqSave();
    UINT64 result = desktop_bar_request(msg, &data);
    KiIrqRestore(flags);
    if (result && output) memcpy((void *)a[1], &data, sizeof(data));
    return result;
}
