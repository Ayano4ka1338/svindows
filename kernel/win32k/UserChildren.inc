/* Parent-relative USER geometry, descendant clipping and child hit testing.
 * A child retains its own client raster but is composited within its parent's
 * client area. Moving an ancestor changes coordinates, never child pixels. */

UINT16 W32kWindowParent(UINT16 slot)
{
    return W32kWindowExists(slot) ? g_w32k[slot].Parent : 0;
}

UINT16 W32kRootSlot(UINT16 slot)
{
    for (unsigned depth = 0; depth < W32K_SLOTS && W32kWindowExists(slot); ++depth) {
        UINT16 parent = g_w32k[slot].Parent;
        if (!parent) return slot;
        slot = parent;
    }
    return 0;
}

static void W32kScreenPosition(UINT16 slot, INT32 *x, INT32 *y)
{
    *x = g_w32k[slot].X; *y = g_w32k[slot].Y;
    for (unsigned depth = 0; depth < W32K_SLOTS; ++depth) {
        slot = g_w32k[slot].Parent;
        if (!W32kWindowExists(slot)) return;
        const W32K_WINDOW_STATE *parent = &g_w32k[slot];
        int border = W32kFrameBorder(parent);
        int top = border;
        if (W32kHasCaption(parent))
            top = W32K_CAPTION_HEIGHT;
        if(parent->Kind==W32K_KIND_TOPLEVEL&&parent->MenuPresent)top+=W32K_MENU_HEIGHT;
        *x += parent->X + border;
        *y += parent->Y + top;
    }
}

void W32kScreenSetParent(UINT16 slot, UINT16 parent)
{
    if (!W32kWindowExists(slot) || !W32kWindowExists(parent) || slot == parent) return;
    if (g_w32k[slot].Kind != W32K_KIND_CHILD) {
        g_w32k[slot].Owner = KiUserWindowHandle(parent);
        return;
    }
    for (UINT16 ancestor = parent; ancestor; ancestor = W32kWindowParent(ancestor))
        if (ancestor == slot) return;
    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    g_w32k[slot].Parent = parent;
    /* CreateWindow places a new child below existing siblings. Raising every
     * new child hides overlapping controls that the application created first. */
    UINT16 lowest=0;
    for(UINT16 w=g_w32k_top;w;w=g_w32k[w].ZPrev)
        if(w!=slot&&g_w32k[w].Parent==parent)lowest=w;
    if(lowest){
        W32kUnlinkLocked(slot);
        UINT16 below=g_w32k[lowest].ZPrev;
        g_w32k[slot].ZPrev=below;g_w32k[slot].ZNext=lowest;
        g_w32k[lowest].ZPrev=slot;
        if(below)g_w32k[below].ZNext=slot;
    }
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
}

static UINT16 W32kChildAt(UINT16 parent, INT32 x, INT32 y, unsigned depth)
{
    for (; depth < W32K_SLOTS; ++depth) {
        INT32 cx, cy, cw, ch;
        W32kClientOrigin(parent, &cx, &cy, &cw, &ch);
        if (x < cx || y < cy || x >= cx+cw || y >= cy+ch) return parent;
        UINT16 child;
        for (child = g_w32k_top; child; child = g_w32k[child].ZPrev) {
            const W32K_WINDOW_STATE *w = &g_w32k[child];
            if (w->Parent != parent || !w->Visible || w->Minimized || (w->Style & 0x08000000u)) continue;
            /* Default STATIC hit testing passes through unless SS_NOTIFY is
             * set. Background labels must not intercept sibling controls. */
            if(w->IsStatic&&!(w->Style&0x100))continue;
            INT32 sx, sy; W32kScreenPosition(child, &sx, &sy);
            if (x >= sx && y >= sy && x < sx + (INT32)w->W && y < sy + (INT32)w->H) break;
        }
        if (!child) return parent;
        parent = child;
    }
    return parent;
}

static void W32kPaintChildren(UINT16 parent, INT32 x, INT32 y, INT32 w, INT32 h,
                              unsigned unused)
{
    (void)unused;
    /* Paint runs under the raster lock shared with g_w32k_composite.
     * Keep the traversal stack off the syscall stack as the table grows. */
    static struct FRAME {
        UINT16 parent, next;
        INT32 x, y, w, h;
    } frames[W32K_SLOTS];
    unsigned depth = 0;
    /* Build per-parent paint lists, from the top of the z-order down.
     * A clipped child must stay behind all higher siblings. Unclipped
     * draws can cover earlier pixels, including those of a sibling subtree. */
    static UINT16 first[W32K_SLOTS], next[W32K_SLOTS];
    memset(first, 0, sizeof(first));
    for (UINT16 child = g_w32k_top; child; child = g_w32k[child].ZPrev) {
        const W32K_WINDOW_STATE *w = &g_w32k[child];
        if (!w->Parent || !w->Visible || w->Minimized) continue;
        UINT16 *link = &first[w->Parent];
        if (!(w->Style & 0x04000000u /* WS_CLIPSIBLINGS */)) {
            while (*link && g_w32k_presented[*link] < g_w32k_presented[child])
                link = &next[*link];
        }
        next[child] = *link;
        *link = child;
    }
    frames[0] = (struct FRAME){parent, first[parent], x, y, w, h};
    for (;;) {
        struct FRAME *f = &frames[depth];
        INT32 cx, cy, cw, ch;
        W32kClientOrigin(f->parent, &cx, &cy, &cw, &ch);
        INT32 right = f->x + f->w < cx + cw ? f->x + f->w : cx + cw;
        INT32 below = f->y + f->h < cy + ch ? f->y + f->h : cy + ch;
        if (f->x < cx) f->x = cx;
        if (f->y < cy) f->y = cy;
        f->w = right - f->x; f->h = below - f->y;
        UINT16 child = f->next;
        if (!child || f->w <= 0 || f->h <= 0 || depth + 1 >= W32K_SLOTS) {
            if (!depth) return;
            --depth; continue;
        }
        f->next = next[child];
        W32kCopyWindowClient(child, g_w32k_composite, g_w32k_composite_w,
                             f->x, f->y, f->w, f->h);
        frames[depth+1] = (struct FRAME){child, first[child], f->x, f->y, f->w, f->h};
        ++depth;
    }
}

/* WM_PAINT is synthesized in window-tree order, not handle allocation
 * order. Visit the parent first, then its children from top to bottom.
 * Transparent siblings wait for opaque siblings on the same thread. */
static UINT16 KiUserNextUpdateWindow(UINT32 tid)
{
    if (!tid) return 0;
    UINT16 pending = 0;
    for (UINT16 i = 1; i < USER_PAINT_SLOTS; ++i) {
        if (g_window_update[i] && g_window_owner[i] == tid && KiUserPaintVisible(i)) { pending = i; break; }
    }
    if (!pending) return 0;

    UINT16 first[W32K_SLOTS] = {0}, next[W32K_SLOTS], tail[W32K_SLOTS] = {0};
    for (UINT16 w = g_w32k_top; w; w = g_w32k[w].ZPrev) {
        if (!g_w32k[w].Visible) continue;
        UINT16 parent = g_w32k[w].Parent;
        if (tail[parent]) next[tail[parent]] = w;
        else first[parent] = w;
        tail[parent] = w;
        next[w] = 0;
    }
    for (UINT16 w = first[0]; w;) {
        if (g_window_owner[w] == tid && g_window_update[w]) {
            if (g_w32k[w].ExStyle & 0x20u) {
                for (UINT16 s = next[w]; s; s = next[s])
                    if (g_window_owner[s] == tid && g_window_update[s] &&
                        !(g_w32k[s].ExStyle & 0x20u)) return s;
            }
            return w;
        }
        if (first[w]) w = first[w];
        else {
            while (w && !next[w]) w = g_w32k[w].Parent;
            if (w) w = next[w];
        }
    }
    /* A window can be invalidated before it is linked into the tree. */
    return pending;
}
