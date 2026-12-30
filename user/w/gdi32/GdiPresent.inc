/* Prefix of the Win7 D3DKMT_PRESENT descriptor. The synchronous color
 * fill path has no source allocation, flip chain or history token. */
typedef struct {
    DWORD device;
    HANDLE window;
    DWORD source_id, source, destination, argb;
    RECT dst, src;
    DWORD sub_count;
    const RECT *sub_rects;
    DWORD present_count, interval, flags, broadcast_count, broadcast[64];
    HANDLE limit;
    unsigned long long history_model;
} KMT_PRESENT;
_Static_assert(__builtin_offsetof(KMT_PRESENT,flags)==88 &&
               __builtin_offsetof(KMT_PRESENT,limit)==352, "Win7 present ABI");
__declspec(dllimport) UINT64 NtUserGetClientRect(HANDLE, RECT *);
__declspec(dllimport) UINT64 NtUserGetDC(HANDLE);

GDI32_API LONG D3DKMTPresent(const KMT_PRESENT *p)
{
    if (!p || !(p->flags & 7) || ((p->flags & 7) & ((p->flags & 7)-1)))
        return KMT_INVALID;
    if (!(p->flags & 2) || (p->flags & ~(2u|0x40u|0x100u)) ||
        p->destination || p->sub_count || p->broadcast_count || p->limit ||
        p->history_model) return KMT_UNSUPPORTED;
    if (!p->window || p->source || ((p->flags & 0x100) && p->source_id))
        return KMT_INVALID;
    lock_adapters();
    BOOL valid = lookup_device_locked(p->device) != NULL;
    BOOL null_context = context_locked(p->device) != NULL;
    unlock_adapters();
    if (!valid) return null_context ? KMT_UNSUPPORTED : KMT_BAD_HANDLE;

    RECT box;
    if (!NtUserGetClientRect(p->window,&box)) return KMT_BAD_HANDLE;
    if (p->flags & 0x40) {
        RECT dst = p->dst;
        if (dst.right <= dst.left || dst.bottom <= dst.top) return KMT_INVALID;
        if (dst.left > box.left) box.left = dst.left;
        if (dst.top > box.top) box.top = dst.top;
        if (dst.right < box.right) box.right = dst.right;
        if (dst.bottom < box.bottom) box.bottom = dst.bottom;
    }
    if (box.left >= box.right || box.top >= box.bottom) return 0;
    HDC dc = (HDC)NtUserGetDC(p->window);
    if (!dc) return KMT_BAD_HANDLE;
    DWORD rgb = p->argb;
    HBRUSH brush = CreateSolidBrush(((rgb & 255) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 255));
    if (!brush) return KMT_NO_MEMORY;
    int saved = SaveDC(dc);
    BOOL ok = FALSE;
    if (saved) {
        SelectObject(dc,brush);
        if (GetCurrentObject(dc,2 /* OBJ_BRUSH */) == brush)
            ok = PatBlt(dc,box.left,box.top,box.right-box.left,box.bottom-box.top,PATCOPY);
        if (!RestoreDC(dc,saved)) ok = FALSE;
    }
    DeleteObject(brush);
    return ok ? 0 : (LONG)0xc0000001;
}
