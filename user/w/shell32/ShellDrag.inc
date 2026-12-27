__declspec(dllimport) BOOL ImageList_GetIconSize(HANDLE, int *, int *);
__declspec(dllimport) int ImageList_GetImageCount(HANDLE);
__declspec(dllimport) BOOL ImageList_Draw(HANDLE, int, HDC, int, int, UINT);
__declspec(dllimport) DWORD GetTickCount(void);
typedef struct {
    UINT size, mask;
    int min, max;
    UINT page;
    int pos, track;
} SHELL_SCROLL_INFO;
__declspec(dllimport) BOOL GetScrollInfo(HWND, int, SHELL_SCROLL_INFO *);

typedef struct {
    int next;
    DWORD last;
    BOOL full;
    POINT points[3];
    DWORD ticks[3];
} SHELL_SCROLL_DATA;

static struct {
    HANDLE list;
    HWND window;
    POINT hot, position;
    int width, height;
    HDC background;
    HBITMAP bitmap;
    HGDIOBJ previous;
    BOOL visible;
    DWORD thread;
} dragImage;

BOOL DAD_ShowDragImage(BOOL show)
{
    if (!dragImage.background || dragImage.thread != GetCurrentThreadId()) return FALSE;
    if (!!show == dragImage.visible) return TRUE;
    HDC target = GetDC(dragImage.window);
    if (!target) return FALSE;
    int x = dragImage.position.x - dragImage.hot.x;
    int y = dragImage.position.y - dragImage.hot.y;
    BOOL ok;
    if (show) {
        ok = BitBlt(dragImage.background, 0, 0, dragImage.width, dragImage.height,
                    target, x, y, SRCCOPY) &&
             ImageList_Draw(dragImage.list, 0, target, x, y, 0);
    } else {
        ok = BitBlt(target, x, y, dragImage.width, dragImage.height,
                    dragImage.background, 0, 0, SRCCOPY);
    }
    ReleaseDC(dragImage.window, target);
    if (ok) dragImage.visible = !!show;
    return ok;
}

BOOL DAD_DragLeave(void)
{
    if (!dragImage.background || dragImage.thread != GetCurrentThreadId()) return FALSE;
    BOOL ok = DAD_ShowDragImage(FALSE);
    if (dragImage.previous) SelectObject(dragImage.background, dragImage.previous);
    DeleteDC(dragImage.background);
    DeleteObject(dragImage.bitmap);
    dragImage.background = NULL;
    dragImage.visible = FALSE;
    dragImage.window = NULL;
    return ok;
}

BOOL DAD_SetDragImage(HANDLE list, const POINT *hot)
{
    int width = 0, height = 0;
    if (list && (!ImageList_GetIconSize(list, &width, &height) ||
                 ImageList_GetImageCount(list) < 1)) return FALSE;
    DWORD thread = GetCurrentThreadId(), owner = 0;
    if (!__atomic_compare_exchange_n(&dragImage.thread, &owner, thread, FALSE,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)
        && owner != thread) return FALSE;
    if (dragImage.background) DAD_DragLeave();
    dragImage.list = list;
    dragImage.hot = hot ? *hot : (POINT){0};
    dragImage.width = width;
    dragImage.height = height;
    if (!list) __atomic_store_n(&dragImage.thread, 0, __ATOMIC_RELEASE);
    return TRUE;
}

BOOL DAD_DragEnterEx2(HWND window, POINT position, void *data)
{
    (void)data;
    if (dragImage.thread != GetCurrentThreadId() || !dragImage.list ||
        dragImage.background || (window && !IsWindow(window))) return FALSE;
    HDC target = GetDC(window);
    if (!target) return FALSE;
    HDC saved = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, dragImage.width, dragImage.height);
    ReleaseDC(window, target);
    if (!saved || !bitmap) {
        if (saved) DeleteDC(saved);
        if (bitmap) DeleteObject(bitmap);
        return FALSE;
    }
    dragImage.background = saved;
    dragImage.bitmap = bitmap;
    dragImage.previous = SelectObject(saved, bitmap);
    dragImage.window = window;
    dragImage.position = position;
    if (DAD_ShowDragImage(TRUE)) return TRUE;
    DAD_DragLeave();
    return FALSE;
}

BOOL DAD_DragMove(POINT position)
{
    BOOL visible = dragImage.visible;
    if (!DAD_ShowDragImage(FALSE)) return FALSE;
    dragImage.position = position;
    return !visible || DAD_ShowDragImage(TRUE);
}

/* ExplorerFrame converts the point to client coordinates before calling.
 * Require three samples near the same edge to avoid scrolling on fly-by. */
BOOL DAD_AutoScroll(HWND window, SHELL_SCROLL_DATA *data, const POINT *point)
{
    RECT rect;
    if (!data || !point || (UINT)data->next >= 3 || !GetClientRect(window, &rect))
        return FALSE;
    DWORD now = GetTickCount();
    data->points[data->next] = *point;
    data->ticks[data->next] = now;
    if (++data->next == 3) { data->next = 0; data->full = TRUE; }
    if (!data->full || now - data->last < 80 || now - data->ticks[data->next] > 500)
        return FALSE;
    BOOL sent = FALSE;
    for (int axis = 0; axis < 2; ++axis) {
        int length = axis ? rect.bottom : rect.right;
        int edge = GetSystemMetrics(axis ? SM_CYVSCROLL : SM_CXHSCROLL);
        if (edge > length / 2) edge = length / 2;
        BOOL low = TRUE, high = TRUE;
        for (int i = 0; i < 3; ++i) {
            POINT p = data->points[i];
            if (p.x < 0 || p.y < 0 || p.x >= rect.right || p.y >= rect.bottom) return sent;
            int coord = axis ? p.y : p.x;
            low &= coord < edge;
            high &= coord >= length - edge;
        }
        SHELL_SCROLL_INFO info = {sizeof(info), 7};
        if ((!low && !high) || !GetScrollInfo(window, axis, &info)) continue;
        if (low ? info.pos <= info.min :
            (long long)info.pos + (info.page ? info.page - 1 : 0) >= info.max) continue;
        data->last = now;
        BOOL restore = dragImage.visible && DAD_ShowDragImage(FALSE);
        SendMessageW(window, 0x114 + axis, high ? 1 : 0, 0);
        if (restore) DAD_ShowDragImage(TRUE);
        sent = TRUE;
    }
    return sent;
}
