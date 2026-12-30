/* win32k screen composition: backdrop, z-ordered windows, pointer.
 *
 * Included by the owning translation unit (kernel/ke/Syscall.c) after the
 * window, message and callback parts, which provide the window records and the
 * message queue. GDI retains each window's client raster in kernel memory.
 * Composition reads the last completed paint and draws backdrop, chrome,
 * clients into an off-screen raster before presenting damage.
 * Moving, exposing or covering a window never requires application repaint.
 */

#define W32K_SLOTS        WINPAINT_SLOTS
#define W32K_SHADOW_MARGIN 10 /* shadow extends nine pixels below the window */

/* Non-client parts, in the order a hit test reports them. */
#define W32K_PART_NONE     0
#define W32K_PART_CLIENT   1
#define W32K_PART_CAPTION  2
#define W32K_PART_MINIMIZE 3
#define W32K_PART_MAXIMIZE 4
#define W32K_PART_CLOSE    5
#define W32K_PART_BORDER   6
#define W32K_PART_MENU     7
#define W32K_MENU_HEIGHT  19

/* Windows 10 frame metrics at 100% scaling come from svindows/Win32k.h, so the
 * services that size a window from its style and the painter below agree. */

/* Window style bits user32 and this file agree on. */
#ifndef WS_BORDER
#define WS_BORDER       0x00800000u
#define WS_DLGFRAME     0x00400000u
#define WS_CAPTION      0x00C00000u
#define WS_SYSMENU      0x00080000u
#define WS_THICKFRAME   0x00040000u
#define WS_MINIMIZEBOX  0x00020000u
#define WS_MAXIMIZEBOX  0x00010000u
#define WS_CHILD        0x40000000u
#define WS_POPUP        0x80000000u
#endif

/* System commands and the messages the window manager itself delivers. */
#define W32K_SC_CLOSE     0xF060
#define W32K_SC_MAXIMIZE  0xF030
#define W32K_SC_MINIMIZE  0xF020
#define W32K_SC_RESTORE   0xF120
#define W32K_WM_MOUSEMOVE   0x0200
#define W32K_WM_LBUTTONDOWN 0x0201
#define W32K_WM_LBUTTONUP   0x0202
#define W32K_WM_KEYDOWN     0x0100
#define W32K_WM_KEYUP       0x0101
#define W32K_WM_CHAR        0x0102
#define W32K_WM_SIZE        0x0005
#define W32K_WM_ACTIVATE    0x0006
#define W32K_WM_SETFOCUS    0x0007
#define W32K_WM_KILLFOCUS   0x0008
#define W32K_WM_CLOSE       0x0010
#define W32K_WM_SHOWWINDOW  0x0018
#define W32K_WM_ACTIVATEAPP 0x001C
#define W32K_WM_SYSCOMMAND  0x0112
#define W32K_WM_NCACTIVATE  0x0086

typedef struct _W32K_WINDOW_STATE {
    UINT8   Kind;
    UINT8   Visible;
    UINT8   Active;
    UINT8   Minimized;
    UINT8   Maximized;
    UINT8   HotPart;        /* non-client part under the pointer            */
    UINT8   Dragging;       /* moving the window by its caption             */
    UINT8   TrackLeave;
    INT32   X, Y;
    UINT32  W, H;
    INT32   DragPointerX, DragPointerY;
    INT32   DragOriginX, DragOriginY;
    UINT32  RestoreX, RestoreY, RestoreW, RestoreH;
    UINT16  Parent;
    UINT64  Owner;
    UINT32 LayeredColorKey;
    UINT8 LayeredAttributesSet, LayeredAlpha;
    UINT16  ZPrev, ZNext;   /* z-order list, ZNext toward the top           */
    UINT32  Style;          /* cached: the record lives in user memory      */
    UINT32  ExStyle;
    WCHAR   Title[W32K_TITLE_CHARS];
    BOOLEAN MenuPresent,IsStatic;
    UINT32 PresentFlags, CompositorRefs;
    UINT64 ReadSerial, UpdatedId, DirtyCookie;
    BOOLEAN NotifyOnDirty, DirtyPending;
    INT32 DamageLeft, DamageTop, DamageRight, DamageBottom;
    UINT32 CompositionFlags, NcPolicy, FlipPolicy;
    UINT32 RegionWidth, RegionHeight;
    BOOLEAN HasRegion;
    UINT32 NonClientThemeFlags;
    UINT64 SmallIcon, LargeIcon;
    UINT64 GhostWindow, HungWindow, FrostWindow;
    UINT32 ErrorDialogFlags;
    UINT32 MenuCount;
    WCHAR MenuLabels[16][64];
} W32K_WINDOW_STATE;

static W32K_WINDOW_STATE g_w32k[W32K_SLOTS];
/* Without WS_CLIPSIBLINGS a child DC can draw over a sibling. Keep
 * presentation order separate from activation and hit testing. */
static UINT64 g_w32k_presented[W32K_SLOTS], g_w32k_paint_serial;
typedef struct {
    UINT32 *Pixels;
    UINT32 Width, Height;
} W32K_LAYER;

/* The desktop, animation worker and off-screen captures share the raster
 * target, clipping bounds and child traversal workspace. Serialize those
 * passes with z-order edits. Never dispatch messages under this lock. */
static KSPIN_LOCK g_w32k_raster_lock;

static W32K_LAYER g_w32k_layers[W32K_SLOTS];

static void W32kReplaceLayer(UINT16 slot, W32K_LAYER layer)
{
    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    UINT32 *pixels = g_w32k_layers[slot].Pixels;
    g_w32k_layers[slot] = layer;
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
    if (pixels) ExFreePool(pixels);
}

static UINT16 g_w32k_focus;
static UINT16 g_w32k_top;        /* topmost window slot, 0 = none          */
static UINT16 g_w32k_active;     /* foreground window slot, 0 = none       */
static INT32 g_w32k_pointer_x, g_w32k_pointer_y;
static UINT8 g_w32k_pointer_buttons;
static BOOLEAN g_w32k_pointer_valid;
static UINT32 g_w32k_double_click_time = 500;
static struct {
    UINT64 Window, Time, WParam;
    UINT32 Message;
    INT32 X, Y;
} g_w32k_last_click;

static UINT64 SvNtUserDoubleClickTime(UINT64 *a)
{
    if (!a[0]) return __atomic_load_n(&g_w32k_double_click_time, __ATOMIC_RELAXED);
    UINT32 ms = (UINT32)a[1];
    if (ms > 5000) ms = 5000;
    __atomic_store_n(&g_w32k_double_click_time, ms ? ms : 500, __ATOMIC_RELAXED);
    return 1;
}

/* Match Wine win32u/message.c's double-click translation using the desktop
 * input stream and the registered window class. The desktop's double-click
 * rectangle is four pixels wide and high (Serverinfo.c). */
static UINT32 W32kMouseDownMessage(UINT16 slot, UINT32 message,
                                  UINT64 wparam, INT32 x, INT32 y)
{
    UINT64 hwnd = KiUserWindowHandle(slot);
    UINT64 now = KeGetTickCount() * 10;
    USER_CLASS_LOCAL *cls = g_window_classes[slot];
    if (cls && (cls->Style & 8 /* CS_DBLCLKS */) &&
        g_w32k_last_click.Window == hwnd &&
        g_w32k_last_click.Message == message &&
        g_w32k_last_click.WParam == wparam &&
        now - g_w32k_last_click.Time <
            __atomic_load_n(&g_w32k_double_click_time, __ATOMIC_RELAXED) &&
        x - g_w32k_last_click.X > -2 && x - g_w32k_last_click.X < 2 &&
        y - g_w32k_last_click.Y > -2 && y - g_w32k_last_click.Y < 2) {
        g_w32k_last_click.Message = 0;
        return message + 2;
    }
    g_w32k_last_click.Window = hwnd;
    g_w32k_last_click.Message = message;
    g_w32k_last_click.WParam = wparam;
    g_w32k_last_click.Time = now;
    g_w32k_last_click.X = x;
    g_w32k_last_click.Y = y;
    return message;
}

static UINT8 g_w32k_async_keys[256];
static struct {
    UINT64 Window, Due;
    INT32 X, Y;
    UINT32 Milliseconds;
} g_w32k_hover;

static UINT16 g_w32k_input_root; /* explicit X11 event destination during dispatch */
static UINT16 g_w32k_capture;    /* window holding the mouse capture       */
static UINT16 g_w32k_drag;       /* caption drag keeps its owner across hit tests */
static BOOLEAN g_w32k_shift, g_w32k_ctrl, g_w32k_alt;
static INT32 g_w32k_cascade;     /* CW_USEDEFAULT placement walk           */
static volatile UINT32 g_w32k_xorg_frame_sequence;

static void W32kComposeRect(INT32 x, INT32 y, INT32 width, INT32 height);
static void W32kInvalidateWindow(UINT16 slot);
static void W32kSendWindowMessage(UINT16 slot, UINT32 message, UINT64 wparam,
                                  INT64 lparam);
static void W32kRaise(UINT16 slot);

static void W32kScreenPosition(UINT16 slot, INT32 *x, INT32 *y);
static UINT16 W32kChildAt(UINT16 parent, INT32 x, INT32 y, unsigned depth);

/* --- geometry ------------------------------------------------------------ */

BOOLEAN W32kWindowExists(UINT16 slot)
{
    return slot && slot < W32K_SLOTS && g_w32k[slot].Kind != W32K_KIND_NONE;
}

static BOOLEAN W32kMessageOnly(UINT16 slot)
{
    return W32kWindowExists(slot) && g_w32k[slot].Kind == W32K_KIND_MESSAGE;
}


UINT16 W32kActiveSlot(void)
{
    return g_w32k_active;
}

UINT32 W32kWindowStyle(UINT16 slot)
{
    if (!W32kWindowExists(slot)) return 0;
    UINT32 style = g_w32k[slot].Style & ~(0x10000000u | 0x20000000u | 0x01000000u);
    if (g_w32k[slot].Visible) style |= 0x10000000u;
    if (g_w32k[slot].Minimized) style |= 0x20000000u;
    if (g_w32k[slot].Maximized) style |= 0x01000000u;
    return style;
}

static UINT32 W32kWindowExStyle(UINT16 slot)
{
    return W32kWindowExists(slot) ? g_w32k[slot].ExStyle : 0;
}

static void W32kSetExStyle(UINT16 slot, UINT32 style)
{
    if (!W32kWindowExists(slot)) return;
    if (!(style & 0x80000u)) {
        g_w32k[slot].LayeredAttributesSet = FALSE;
        W32kReplaceLayer(slot, (W32K_LAYER){0});
    }
    g_w32k[slot].ExStyle = style;
}

static UINT64 SvNtUserLayeredAttributes(UINT64 *arguments)
{
    UINT64 window = arguments[0];
    BOOLEAN set = arguments[1] != 0;
    if (!KiUserWindowValid(window, set)) return 0;
    W32K_WINDOW_STATE *state = &g_w32k[(UINT16)window];
    if (!(state->ExStyle & 0x80000u)) return 0;
    if (set) {
        UINT32 flags = (UINT32)(arguments[2] >> 32) & 0xffu;
        if (!flags || flags > 3) return 0;
        W32kReplaceLayer((UINT16)window, (W32K_LAYER){0});
        state->LayeredColorKey = (UINT32)arguments[2];
        state->LayeredAttributesSet = (UINT8)flags;
        state->LayeredAlpha = (UINT8)(arguments[2] >> 40);
        if (state->Visible)
            W32kComposeRect(state->X,state->Y,state->W,state->H);
    }
    return state->LayeredAttributesSet ?
        ((UINT64)state->LayeredAlpha << 40) |
        ((UINT64)state->LayeredAttributesSet << 32) | state->LayeredColorKey : 0;
}

static UINT64 SvNtUserGetWindowStyle(UINT64 *arguments)
{
    return KiUserWindowValid(arguments[0], FALSE) ?
        W32kWindowStyle((UINT16)arguments[0]) : 0;
}

/* Kernel-side geometry read: the services that answer ring 3 probe the user
 * buffer themselves, so window-to-window arithmetic stays inside the kernel. */
BOOLEAN W32kWindowRect(UINT16 slot, INT32 *x, INT32 *y, UINT32 *width,
                       UINT32 *height)
{
    if (!W32kWindowExists(slot))
        return FALSE;
    W32kScreenPosition(slot, x, y);
    *width = g_w32k[slot].W;
    *height = g_w32k[slot].H;
    return TRUE;
}

static BOOLEAN W32kWindowLocalRect(UINT16 slot, INT32 *x, INT32 *y,
                                    UINT32 *width, UINT32 *height)
{
    if (!W32kWindowExists(slot))
        return FALSE;
    *x = g_w32k[slot].X;
    *y = g_w32k[slot].Y;
    *width = g_w32k[slot].W;
    *height = g_w32k[slot].H;
    return TRUE;
}

void W32kRaiseSlot(UINT16 slot)
{
    W32kRaise(slot);
}

/* WS_CAPTION combines WS_BORDER and WS_DLGFRAME. Plain popups have
 * neither, so their entire rectangle belongs to the application. */
static INT32 W32kFrameBorder(const W32K_WINDOW_STATE *w)
{
    return w->Kind==W32K_KIND_TOPLEVEL &&
        (w->Style & (WS_CAPTION | 0x00040000u /* WS_THICKFRAME */)) ? W32K_BORDER : 0;
}

static BOOLEAN W32kHasCaption(const W32K_WINDOW_STATE *w)
{
    return w->Kind==W32K_KIND_TOPLEVEL && (w->Style & WS_CAPTION)==WS_CAPTION;
}

/* Screen rectangle of a window's client area. */
void W32kClientOrigin(UINT16 slot, INT32 *x, INT32 *y, INT32 *width,
                      INT32 *height)
{
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    INT32 border = W32kFrameBorder(window);
    INT32 top = border;
    if (window->Kind == W32K_KIND_TOPLEVEL) {
        /* The style was cached at creation: the window record itself lives in
         * the owning process's address space and the input thread has no
         * mapping for it. */
        if (W32kHasCaption(window))
            top = W32K_CAPTION_HEIGHT;
    }
    if (window->Kind == W32K_KIND_TOPLEVEL && window->MenuPresent)
        top += W32K_MENU_HEIGHT;
    INT32 cw = (INT32)window->W - border * 2;
    INT32 ch = (INT32)window->H - top - border;
    if (cw < 0) cw = 0;
    if (ch < 0) ch = 0;
    W32kScreenPosition(slot, x, y);
    *x += border; *y += top;
    *width = cw;
    *height = ch;
}

/* A child may have WS_VISIBLE while its popup or a higher ancestor is
 * hidden. Keep its retained surface current without touching the display. */
static BOOLEAN W32kOnScreen(UINT16 slot)
{
    for (UINT32 n=0; n<W32K_SLOTS && W32kWindowExists(slot); ++n) {
        W32K_WINDOW_STATE *w=&g_w32k[slot];
        if (!w->Visible || w->Minimized || !w->W || !w->H) return FALSE;
        if (!w->Parent) return w->Kind != W32K_KIND_CHILD && w->Kind != W32K_KIND_MESSAGE;
        slot=w->Parent;
    }
    return FALSE;
}

static void W32kDamageBounds(UINT16 slot)
{
    if (!W32kOnScreen(slot)) return;
    W32K_WINDOW_STATE *w=&g_w32k[slot];
    INT32 x,y,margin=w->Kind==W32K_KIND_TOPLEVEL ? W32K_SHADOW_MARGIN : 0;
    W32kScreenPosition(slot,&x,&y);
    W32kComposeRect(x-margin,y-margin,(INT32)w->W+2*margin,(INT32)w->H+2*margin);
}

static void W32kButtonRect(UINT16 slot, UINT8 part, INT32 *x, INT32 *y,
                           UINT32 *w, UINT32 *h)
{
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    INT32 index = part == W32K_PART_CLOSE ? 0
                : part == W32K_PART_MAXIMIZE ? 1 : 2;
    *w = W32K_BUTTON_WIDTH;
    *h = W32K_CAPTION_HEIGHT - W32K_BORDER;
    *x = window->X + (INT32)window->W - W32K_BORDER -
         (index + 1) * W32K_BUTTON_WIDTH;
    *y = window->Y + W32K_BORDER;
}

static UINT8 W32kHitTest(UINT16 slot, INT32 x, INT32 y, BOOLEAN *in_client)
{
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    UINT32 style = window->Style;

    if (window->Kind == W32K_KIND_CHILD) {
        INT32 sx, sy; W32kScreenPosition(slot, &sx, &sy);
        *in_client = x >= sx && y >= sy && x < sx + (INT32)window->W &&
                     y < sy + (INT32)window->H;
        return *in_client ? W32K_PART_CLIENT : W32K_PART_NONE;
    }
    *in_client = FALSE;
    if (x < window->X || y < window->Y ||
        x >= window->X + (INT32)window->W ||
        y >= window->Y + (INT32)window->H)
        return W32K_PART_NONE;
    if (window->Kind != W32K_KIND_TOPLEVEL)
        return W32K_PART_CLIENT;

    if (W32kHasCaption(window)) {
        if (y < window->Y + W32K_CAPTION_HEIGHT) {
            if (style & WS_SYSMENU) {
                for (UINT8 part = W32K_PART_MINIMIZE;
                     part <= W32K_PART_CLOSE; ++part) {
                    INT32 bx, by;
                    UINT32 bw, bh;
                    W32kButtonRect(slot, part, &bx, &by, &bw, &bh);
                    if (x >= bx && x < bx + (INT32)bw && y >= by &&
                        y < by + (INT32)bh)
                        return (part == W32K_PART_MINIMIZE && !(style & WS_MINIMIZEBOX)) ||
                               (part == W32K_PART_MAXIMIZE && !(style & WS_MAXIMIZEBOX))
                               ? W32K_PART_NONE : part;
                }
            }
            return W32K_PART_CAPTION;
        }
    }
    INT32 menu_y=window->Y+(W32kHasCaption(window)?W32K_CAPTION_HEIGHT:W32kFrameBorder(window));
    if(window->MenuPresent&&y>=menu_y&&y<menu_y+W32K_MENU_HEIGHT)return W32K_PART_MENU;
    INT32 cx, cy, cw, ch;
    W32kClientOrigin(slot, &cx, &cy, &cw, &ch);
    if (x >= cx && y >= cy && x < cx + cw && y < cy + ch) {
        *in_client = TRUE;
        return W32K_PART_CLIENT;
    }
    return W32K_PART_BORDER;
}

/* --- z-order ------------------------------------------------------------- */

static void W32kUnlinkLocked(UINT16 slot)
{
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    if (g_w32k_top == slot)
        g_w32k_top = window->ZPrev;
    if (window->ZPrev)
        g_w32k[window->ZPrev].ZNext = window->ZNext;
    if (window->ZNext)
        g_w32k[window->ZNext].ZPrev = window->ZPrev;
    window->ZPrev = window->ZNext = 0;
}

/* An owned popup belongs above its owner, including a topmost owner. */
static UINT32 W32kStackRank(UINT16 slot)
{
    if (g_w32k[slot].Kind == W32K_KIND_DESKTOP) return 0;
    for (UINT32 depth = 0; depth < W32K_SLOTS; ++depth) {
        if (g_w32k[slot].Kind == W32K_KIND_TASKBAR || (g_w32k[slot].ExStyle & 8))
            return 2 + depth;
        UINT64 owner = g_w32k[slot].Owner;
        if (!owner || !KiUserWindowValid(owner, FALSE)) break;
        slot = (UINT16)owner;
    }
    return 1;
}

static void W32kRaise(UINT16 slot)
{
    if (!W32kWindowExists(slot) || g_w32k[slot].Kind == W32K_KIND_MESSAGE)
        return;
    /* Raising a child reorders siblings only. Its top-level ancestor is
     * raised explicitly by foreground activation, never by control layout. */
    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    if (!W32kWindowExists(slot)) {
        KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
        return;
    }
    W32kUnlinkLocked(slot);
    /* Desktop < application windows < taskbar and shell-style popup windows. */
    UINT32 rank = W32kStackRank(slot);
    UINT16 below = 0;
    for (UINT16 current = g_w32k_top; current;
         current = g_w32k[current].ZPrev) {
        UINT32 current_rank = W32kStackRank(current);
        if (current_rank <= rank) { below = current; break; }
    }
    if (below) {
        UINT16 above = g_w32k[below].ZNext;
        g_w32k[slot].ZPrev = below;
        g_w32k[slot].ZNext = above;
        g_w32k[below].ZNext = slot;
        if (above) g_w32k[above].ZPrev = slot;
        else g_w32k_top = slot;
    } else if (g_w32k_top) {
        UINT16 bottom = g_w32k_top;
        while (g_w32k[bottom].ZPrev) bottom = g_w32k[bottom].ZPrev;
        g_w32k[slot].ZPrev = 0;
        g_w32k[slot].ZNext = bottom;
        g_w32k[bottom].ZPrev = slot;
    } else {
        g_w32k[slot].ZPrev = g_w32k[slot].ZNext = 0;
        g_w32k_top = slot;
    }
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
}

/* ZPrev points down; HWND_BOTTOM and sibling handles must retain the
 * requested ordering instead of implicitly raising a background control. */
void W32kSetZOrder(UINT16 slot, UINT64 after)
{
    if (!W32kWindowExists(slot) || g_w32k[slot].Kind == W32K_KIND_MESSAGE) return;
    if (after == 0 || after == (UINT64)-1 || after == (UINT64)-2) {
        UINT64 irq=KiIrqSave();
        UINT16 above=g_w32k[slot].ZNext;
        if (!g_w32k[slot].Parent && after)
            W32kSetExStyle(slot,after==(UINT64)-1 ? g_w32k[slot].ExStyle|8u :
                                                  g_w32k[slot].ExStyle&~8u);
        W32kRaise(slot);
        if (above!=g_w32k[slot].ZNext) W32kDamageBounds(slot);
        KiIrqRestore(irq);
        return;
    }
    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    UINT16 anchor = 0;
    if (after == 1) {
        for (UINT16 w = g_w32k_top; w; w = g_w32k[w].ZPrev)
            if (w != slot && g_w32k[w].Parent == g_w32k[slot].Parent)
                anchor = w;
    } else {
        anchor = (UINT16)after;
        if (!W32kWindowExists(anchor) || anchor == slot ||
            g_w32k[anchor].Kind == W32K_KIND_MESSAGE ||
            g_w32k[anchor].Parent != g_w32k[slot].Parent) goto done;
    }
    if (!anchor || g_w32k[slot].ZNext==anchor) goto done;
    W32kUnlinkLocked(slot);
    UINT16 below = g_w32k[anchor].ZPrev;
    g_w32k[slot].ZPrev = below;
    g_w32k[slot].ZNext = anchor;
    g_w32k[anchor].ZPrev = slot;
    if (below) g_w32k[below].ZNext = slot;
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
    W32kDamageBounds(slot);
    return;
done:
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
}

static UINT16 W32kWindowAt(INT32 x, INT32 y)
{
    if (W32kWindowExists(g_w32k_input_root))
        return W32kChildAt(g_w32k_input_root,x,y,0);
    for (UINT16 slot = g_w32k_top; slot; slot = g_w32k[slot].ZPrev) {
        W32K_WINDOW_STATE *window = &g_w32k[slot];
        if (!window->Kind || !window->Visible || window->Minimized || window->Parent ||
            window->Kind == W32K_KIND_CHILD || (window->Style & 0x08000000u))
            continue;
        /* WS_EX_TRANSPARENT on a layered window passes input through the
         * entire overlay. Otherwise only fully transparent pixels pass. */
        if ((window->ExStyle & 0x80020u)==0x80020u) continue;
        if ((window->LayeredAttributesSet & 2) && !window->LayeredAlpha) continue;
        const W32K_LAYER *layer=&g_w32k_layers[slot];
        if (layer->Pixels) {
            UINT32 px=(UINT32)x-(UINT32)window->X, py=(UINT32)y-(UINT32)window->Y;
            if (px>=layer->Width || py>=layer->Height) continue;
            UINT32 mask=~GfxColor(255,255,255);
            if (mask && (layer->Pixels[py*layer->Width+px]&mask)==mask) continue;
        }
        if (x >= window->X && y >= window->Y &&
            x < window->X + (INT32)window->W &&
            y < window->Y + (INT32)window->H)
            return W32kChildAt(slot, x, y, 0);
    }
    return 0;
}

static UINT16 W32kFocusWindow(void)
{
    if (!W32kWindowExists(g_w32k_active) || !g_w32k[g_w32k_active].Visible ||
        g_w32k[g_w32k_active].Minimized || (g_w32k[g_w32k_active].Style & 0x08000000u)) return 0;
    if (W32kWindowExists(g_w32k_focus) && W32kRootSlot(g_w32k_focus) == g_w32k_active) {
        UINT16 slot = g_w32k_focus;
        for (unsigned depth = 0; slot && depth < W32K_SLOTS; ++depth) {
            if (!g_w32k[slot].Visible || g_w32k[slot].Minimized || (g_w32k[slot].Style & 0x08000000u))
                return g_w32k_active;
            slot = g_w32k[slot].Parent;
        }
        return g_w32k_focus;
    }
    return g_w32k_active;
}

static void W32kSetActive(UINT16 slot)
{
    if (g_w32k_active == slot)
        return;
    UINT64 flags = KiIrqSave();
    UINT16 previous = g_w32k_active;
    g_w32k_active = slot;
    if (W32kWindowExists(previous)) {
        g_w32k[previous].Active = FALSE;
        W32kComposeRect(g_w32k[previous].X-W32K_SHADOW_MARGIN, g_w32k[previous].Y-W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[previous].W+2*W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[previous].H+2*W32K_SHADOW_MARGIN);
    }
    if (W32kWindowExists(slot)) {
        g_w32k[slot].Active = TRUE;
        W32kComposeRect(g_w32k[slot].X-W32K_SHADOW_MARGIN, g_w32k[slot].Y-W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[slot].W+2*W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[slot].H+2*W32K_SHADOW_MARGIN);
    }
    if (slot && g_window_shell_visible[slot]) KiUserNotifyShell(slot, 4); /* HSHELL_WINDOWACTIVATED */
    UINT64 next_hwnd = slot ? KiUserWindowHandle(slot) : 0;
    UINT64 previous_hwnd = previous ? KiUserWindowHandle(previous) : 0;
    BOOLEAN app_changed = g_window_process[previous] != g_window_process[slot];
    if (previous) {
        if (app_changed)
            W32kSendWindowMessage(previous, W32K_WM_ACTIVATEAPP, 0, g_window_owner[slot]);
        W32kSendWindowMessage(previous, W32K_WM_NCACTIVATE, 0, 0);
        UINT64 state = g_w32k[previous].Minimized ? 0x10000 : 0;
        W32kSendWindowMessage(previous, W32K_WM_ACTIVATE, state, (INT64)next_hwnd);
    }
    if (slot) {
        if (app_changed)
            W32kSendWindowMessage(slot, W32K_WM_ACTIVATEAPP, 1, g_window_owner[previous]);
        W32kSendWindowMessage(slot, W32K_WM_NCACTIVATE, 1, 0);
        UINT64 state = g_w32k[slot].Minimized ? 0x10001 : 1;
        W32kSendWindowMessage(slot, W32K_WM_ACTIVATE, state, (INT64)previous_hwnd);
    }
    KiIrqRestore(flags);
}

/* --- painting ------------------------------------------------------------ */

/* Activation belongs to a root window; keyboard focus may belong to a child. */
void W32kActivateWindow(UINT64 hwnd)
{
    W32kSetActive(W32kRootSlot((UINT16)hwnd));
}
void W32kSetFocus(UINT64 hwnd)
{
    UINT16 slot = hwnd ? (UINT16)(hwnd & 0xFFFF) : 0;
    if (!W32kWindowExists(slot))
        slot = 0;
    UINT16 previous = W32kFocusWindow();
    if (previous == slot && g_w32k_active == W32kRootSlot(slot))
        return;
    W32kSetActive(W32kRootSlot(slot));
    g_w32k_focus = slot;
    if (previous)
        W32kSendWindowMessage(previous, W32K_WM_KILLFOCUS, slot ? KiUserWindowHandle(slot) : 0, 0);
    if (slot)
        W32kSendWindowMessage(slot, W32K_WM_SETFOCUS, previous ? KiUserWindowHandle(previous) : 0, 0);
}

static void W32kInvalidateWindow(UINT16 slot)
{
    if (!W32kWindowExists(slot))
        return;
    KiUserInvalidateWindow(slot);
}

#include "ScreenRaster.inc"
#include "UserChildren.inc"

static void W32kFillRectClipped(INT32 x, INT32 y, INT32 width, INT32 height,
                                UINT32 color, INT32 cx, INT32 cy, INT32 cw,
                                INT32 ch)
{
    if (x < cx) { width -= cx - x; x = cx; }
    if (y < cy) { height -= cy - y; y = cy; }
    if (x + width > cx + cw) width = cx + cw - x;
    if (y + height > cy + ch) height = cy + ch - y;
    if (width <= 0 || height <= 0)
        return;
    W32kRasterFill(x, y, width, height,
                GfxColor((UINT8)(color >> 16), (UINT8)(color >> 8),
                         (UINT8)color));
}

/* The desktop layer is a flat Windows-style background. */
static void W32kPaintBackdrop(INT32 x, INT32 y, INT32 width, INT32 height)
{
    UINT32 sw = GfxFramebuffer.Width, sh = GfxFramebuffer.Height;
    if (x < 0) { width += x; x = 0; }
    if (y < 0) { height += y; y = 0; }
    if (x + width > (INT32)sw) width = (INT32)sw - x;
    if (y + height > (INT32)sh) height = (INT32)sh - y;
    if (width <= 0 || height <= 0 || !GfxAvailable())
        return;
    for (INT32 row = 0; row < height; ++row) {
        INT32 t = ((y + row) * 255) / (sh > 1 ? (INT32)sh - 1 : 1);
        UINT8 r = (UINT8)((0x0A * (255 - t) + 0x03 * t) / 255);
        UINT8 g = (UINT8)((0x32 * (255 - t) + 0x10 * t) / 255);
        UINT8 b = (UINT8)((0x53 * (255 - t) + 0x1E * t) / 255);
        W32kRasterFill(x, y + row, width, 1, GfxColor(r, g, b));
    }
}

static void W32kGlyphMinimize(INT32 cx, INT32 cy, UINT32 color)
{
    W32kRasterFill(cx - 5, cy, 10, 1, color);
}

static void W32kGlyphMaximize(INT32 cx, INT32 cy, UINT32 color)
{
    W32kRasterFill((INT32)(cx - 5), (INT32)(cy - 5), 10, 1, color);
    W32kRasterFill((INT32)(cx - 5), (INT32)(cy + 4), 10, 1, color);
    W32kRasterFill((INT32)(cx - 5), (INT32)(cy - 5), 1, 10, color);
    W32kRasterFill((INT32)(cx + 4), (INT32)(cy - 5), 1, 10, color);
}

static void W32kGlyphRestore(INT32 cx, INT32 cy, UINT32 color)
{
    W32kRasterFill((INT32)(cx - 3), (INT32)(cy - 2), 8, 1, color);
    W32kRasterFill((INT32)(cx - 3), (INT32)(cy + 5), 8, 1, color);
    W32kRasterFill((INT32)(cx - 3), (INT32)(cy - 2), 1, 8, color);
    W32kRasterFill((INT32)(cx + 4), (INT32)(cy - 2), 1, 8, color);
    W32kRasterFill((INT32)(cx - 5), (INT32)(cy - 4), 8, 1, color);
    W32kRasterFill((INT32)(cx - 5), (INT32)(cy - 4), 1, 8, color);
}

static void W32kGlyphClose(INT32 cx, INT32 cy, UINT32 color)
{
    for (INT32 i = -5; i <= 5; ++i) {
        W32kRasterPixel((INT32)(cx + i), (INT32)(cy + i), color);
        W32kRasterPixel((INT32)(cx + i), (INT32)(cy - i), color);
    }
}

/* The Windows 10 frame: 1 pixel border, a light caption with the title, and
 * the three caption buttons. The button under the pointer is highlighted the
 * way Windows does it - light grey for minimize and maximize, #E81123 for
 * close. */
/* The class and per-window icons are USER handles. Only the published
 * pixels are accessible when composing from another process. */
static const UINT32 *W32kIconImage(UINT64 handle)
{
    UINT16 index = (UINT16)handle;
    if (index < W32K_WINDOW_SLOTS || index >= USER_OBJECT_SLOTS) return NULL;
    USER_OBJECT_OWNER *obj = &g_user_objects[index];
    if (!obj->Process || obj->Type != USER_TYPE_CURSOR || !obj->Icon ||
        handle != (((UINT64)obj->Generation << 16) | index)) return NULL;
    return obj->IconPixels;
}

/* Keep complete HWNDs, including generation, so reusing a destroyed
 * window's slot cannot transfer its associations to the next window. */
static UINT64 SvNtUserWindowRelation(UINT64 *a)
{
    UINT64 flags = KiIrqSave(), result = 0;
    UINT64 hwnd = a[0], other = a[1];
    if (!KiUserWindowValid(hwnd, FALSE)) goto done;
    W32K_WINDOW_STATE *w = &g_w32k[(UINT16)hwnd];
    switch (a[2]) {
    case 0: /* GhostWindowFromHungWindow */
        if (KiUserWindowValid(w->GhostWindow, FALSE))
            result = w->GhostWindow;
        break;
    case 1: /* HungWindowFromGhostWindow */
        if (KiUserWindowValid(w->HungWindow, FALSE))
            result = w->HungWindow;
        break;
    case 2: /* RegisterGhostWindow */
    case 3: /* RegisterFrostWindow */
        if (hwnd == other || (other && !KiUserWindowValid(other, TRUE))) break;
        if (a[2] == 3) {
            if (KiUserWindowValid(w->FrostWindow, FALSE) &&
                !KiUserWindowValid(w->FrostWindow, TRUE)) break;
            w->FrostWindow = other;
        } else {
            if (KiUserWindowValid(w->GhostWindow, FALSE) &&
                !KiUserWindowValid(w->GhostWindow, TRUE)) break;
            W32K_WINDOW_STATE *ghost = other ? &g_w32k[(UINT16)other] : NULL;
            if (ghost && KiUserWindowValid(ghost->HungWindow, FALSE) &&
                ghost->HungWindow != hwnd) break;
            if (KiUserWindowValid(w->GhostWindow, FALSE))
                g_w32k[(UINT16)w->GhostWindow].HungWindow = 0;
            w->GhostWindow = other;
            if (ghost) ghost->HungWindow = hwnd;
        }
        result = 1;
        break;
    case 4: /* RegisterErrorReportingDialog */
        if (!KiUserWindowValid(hwnd, TRUE)) break;
        w->ErrorDialogFlags = (UINT32)other;
        result = 1;
        break;
    }
done:
    KiIrqRestore(flags);
    return result;
}

static UINT64 SvNtUserWindowIcon(UINT64 *a)
{
    BOOLEAN set = a[3] != 0;
    if (a[1] > (set ? 1u : 2u) || !KiUserWindowValid(a[0], set)) return 0;
    UINT16 slot = (UINT16)a[0];
    UINT64 flags = KiIrqSave();
    W32K_WINDOW_STATE *w = &g_w32k[slot];
    UINT64 *field = a[1] == 1 ? &w->LargeIcon : &w->SmallIcon;
    UINT64 old = *field;
    if (set) {
        *field = a[2];
        if (W32kOnScreen(slot) && W32kHasCaption(w))
            W32kComposeRect(w->X, w->Y, w->W, W32K_CAPTION_HEIGHT);
    } else if (!old && a[1] == 2) old = w->LargeIcon;
    KiIrqRestore(flags);
    return old;
}

static void W32kPaintFrame(UINT16 slot, INT32 cx, INT32 cy, INT32 cw, INT32 ch)
{
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    UINT32 style = window->Style;

    BOOLEAN active = g_w32k_active == slot;
    INT32 x = window->X, y = window->Y;
    INT32 w = (INT32)window->W, h = (INT32)window->H;
    UINT32 border = active ? 0xC8C8C8 : 0xDCDCDC;

    static const UINT8 shadow_alpha[8] = {56, 42, 30, 21, 14, 9, 5, 2};
    for (INT32 i = 8; i >= 1; --i) {
        UINT32 alpha = shadow_alpha[i-1];
        if (!active) alpha = alpha*3/4;
        INT32 sx = x-i, sy = y-i+2, sw = w+i*2, sh = h+i*2;
        W32kRasterShadow(sx, sy, sw, 1, alpha);
        W32kRasterShadow(sx, sy+sh-1, sw, 1, alpha);
        W32kRasterShadow(sx, sy+1, 1, sh-2, alpha);
        W32kRasterShadow(sx+sw-1, sy+1, 1, sh-2, alpha);
    }
    W32kRasterShadow(x, y+h, w, 2, active ? 64 : 48);
    /* The completed client raster is layered over this base before presenting
     * the damage, so no intermediate shadow or fill reaches the display. */
    W32kFillRectClipped(x, y, w, h, 0xFFFFFF, cx, cy, cw, ch);
    if (W32kFrameBorder(window)) {
        W32kFillRectClipped(x, y, w, 1, border, cx, cy, cw, ch);
        W32kFillRectClipped(x, y, 1, h, border, cx, cy, cw, ch);
        W32kFillRectClipped(x + w - 1, y, 1, h, border, cx, cy, cw, ch);
        W32kFillRectClipped(x, y + h - 1, w, 1, border, cx, cy, cw, ch);
    }
    if (cy>=y+W32K_CAPTION_HEIGHT+W32K_MENU_HEIGHT || cy+ch<=y) return;
    if(window->MenuPresent){
        INT32 my=y+(W32kHasCaption(window)?W32K_CAPTION_HEIGHT:W32kFrameBorder(window)),mx=x+1;
        W32kFillRectClipped(mx,my,w-2,W32K_MENU_HEIGHT,0xf0f0f0,cx,cy,cw,ch);
        for(UINT32 i=0;i<window->MenuCount;i++){
            INT32 width=16;for(UINT32 j=0;window->MenuLabels[i][j];j++)width+=GfxUiCharWidth(window->MenuLabels[i][j]);
            INT32 available=x+w-1-(mx+8);if(available<=0)break;
            if(available>width-16)available=width-16;
            W32kRasterText(mx+8,my+(W32K_MENU_HEIGHT+GfxUiAscent())/2,window->MenuLabels[i],0,available,my,W32K_MENU_HEIGHT);
            mx+=width;
        }
    }
    if (!W32kHasCaption(window) || cy>=y+W32K_CAPTION_HEIGHT)
        return;

    if (style & WS_SYSMENU) {
        for (UINT8 part = W32K_PART_MINIMIZE; part <= W32K_PART_CLOSE; ++part) {
            INT32 bx, by;
            UINT32 bw, bh;
            W32kButtonRect(slot, part, &bx, &by, &bw, &bh);
            if (window->HotPart == part) {
                UINT32 fill = part == W32K_PART_CLOSE ? 0xE81123 : 0xE5E5E5;
                W32kFillRectClipped(bx, by, (INT32)bw, (INT32)bh, fill, cx, cy,
                                    cw, ch);
            }
            UINT32 glyph = (window->HotPart == part &&
                            part == W32K_PART_CLOSE) ? 0xFFFFFF : 0x000000;
            UINT32 color = GfxColor((UINT8)(glyph >> 16), (UINT8)(glyph >> 8),
                                    (UINT8)glyph);
            INT32 gx = bx + (INT32)bw / 2, gy = by + (INT32)bh / 2;
            if (part == W32K_PART_MINIMIZE)
                W32kGlyphMinimize(gx, gy, color);
            else if (part == W32K_PART_MAXIMIZE) {
                if (window->Maximized)
                    W32kGlyphRestore(gx, gy, color);
                else
                    W32kGlyphMaximize(gx, gy, color);
            } else
                W32kGlyphClose(gx, gy, color);
        }
    }

    INT32 inset = 8;
    if ((style & WS_SYSMENU) && !(window->NonClientThemeFlags & 2u) &&
        !(window->ExStyle & 0x80u) && w >= 3 * W32K_BUTTON_WIDTH + 32) {
        USER_CLASS_LOCAL *cls = g_window_classes[slot];
        const UINT32 *icon = W32kIconImage(window->SmallIcon);
        if (!icon) icon = W32kIconImage(window->LargeIcon);
        if (!icon && cls) icon = W32kIconImage(cls->SmallIcon);
        if (!icon && cls) icon = W32kIconImage(cls->Icon);
        if (icon) {
            for (int j = 0; j < 16; ++j)
                for (int i = 0; i < 16; ++i) {
                    UINT32 pixel = icon[j * 64 + i * 2];
                    W32kRasterFill(x + inset + i, y + (W32K_CAPTION_HEIGHT - 16)/2 + j,
                                   1, 1, GfxColor((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255));
                }
            inset += 21;
        }
    }
    if (window->Title[0] && !(window->NonClientThemeFlags & 1u /* WTNCA_NODRAWCAPTION */)) {
        /* The UI face is proportional, so the title is measured and drawn with
         * the same metrics a client would get from GetTextExtentPoint32W. */
        INT32 baseline = y + (W32K_CAPTION_HEIGHT + GfxUiAscent()) / 2;
        INT32 title_width = w - inset - 8;
        if (style & WS_SYSMENU) title_width -= 3 * W32K_BUTTON_WIDTH;
        W32kRasterText(x + inset, baseline, window->Title, 0x000000,
                       title_width, y + W32K_BORDER,
                       W32K_CAPTION_HEIGHT - W32K_BORDER);
    }
}

/* A window DC is backed by the screen. Client painting must never overwrite
 * a higher window, regardless of the order in which WM_PAINT gets dispatched.
 * Screen coordinates are used here because each DC already translates its
 * client origin before writing pixels. */
BOOLEAN W32kScreenPixelVisible(UINT64 hwnd, INT32 x, INT32 y)
{
    UINT16 slot = (UINT16)hwnd;
    if (!W32kWindowExists(slot) || !g_w32k[slot].Visible ||
        g_w32k[slot].Minimized)
        return FALSE;
    for (UINT16 above = g_w32k[slot].ZNext; above;
         above = g_w32k[above].ZNext) {
        const W32K_WINDOW_STATE *window = &g_w32k[above];
        if (window->Visible && !window->Minimized &&
            x >= window->X && y >= window->Y &&
            x < window->X + (INT32)window->W &&
            y < window->Y + (INT32)window->H)
            return FALSE;
    }
    return TRUE;
}

/* Fast path for large fills and surface copies when no higher window touches
 * the destination rectangle. A partly covered rectangle uses pixel clipping. */
BOOLEAN W32kScreenRectUnobscured(UINT64 hwnd, INT32 x, INT32 y,
                                 INT32 width, INT32 height)
{
    UINT16 slot = (UINT16)hwnd;
    if (!W32kWindowExists(slot) || !g_w32k[slot].Visible ||
        g_w32k[slot].Minimized || width <= 0 || height <= 0)
        return FALSE;
    for (UINT16 above = g_w32k[slot].ZNext; above;
         above = g_w32k[above].ZNext) {
        const W32K_WINDOW_STATE *window = &g_w32k[above];
        if (window->Visible && !window->Minimized &&
            x < window->X + (INT32)window->W &&
            y < window->Y + (INT32)window->H &&
            x + width > window->X && y + height > window->Y)
            return FALSE;
    }
    return TRUE;
}

static UINT64 SvNtUserUpdateLayeredWindow(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    UINT16 slot = (UINT16)a[0];
    W32K_WINDOW_STATE *w = &g_w32k[slot];
    UINT32 width = w->W, height = w->H;
    if (!(w->ExStyle & 0x80000u) || w->LayeredAttributesSet || w->Parent ||
        !width || !height || width > 4096 || height > 2160) return 0;
    UINT32 *pixels = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)width*height*4, 'ryaL');
    if (!pixels) return 0;
    UINT64 irq = KiIrqSave();
    if (!KiUserWindowValid(a[0],TRUE) || width != w->W || height != w->H ||
        !W32kReadLayer(a[1],(INT32)a[2],(INT32)a[3],width,height,pixels,
                       (UINT32)a[4],a[5] != 0,(UINT32)a[6])) {
        KiIrqRestore(irq);
        ExFreePool(pixels);
        return 0;
    }
    W32kReplaceLayer(slot, (W32K_LAYER){pixels,width,height});
    W32kComposeRect(w->X,w->Y,width,height);
    KiIrqRestore(irq);
    return 1;
}

static void W32kPaintLayer(UINT16 slot, INT32 x, INT32 y, INT32 width, INT32 height)
{
    const W32K_LAYER *layer = &g_w32k_layers[slot];
    INT32 left = g_w32k[slot].X, top = g_w32k[slot].Y;
    UINT32 mask = ~GfxColor(255,255,255);
    if (!mask) return;
    UINT32 shift = __builtin_ctz(mask);
    for (INT32 row = y > top ? y : top; row < y+height && (UINT32)(row-top) < layer->Height; ++row) {
        UINT32 *out = g_w32k_composite + (UINT64)row*g_w32k_composite_w;
        const UINT32 *src = layer->Pixels + (UINT64)(row-top)*layer->Width;
        for (INT32 col = x > left ? x : left; col < x+width && (UINT32)(col-left) < layer->Width; ++col) {
            UINT32 pixel = src[col-left], inverse = (pixel & mask) >> shift;
            if (inverse == 255) continue;
            UINT32 result = 0;
            for (UINT32 bit = 0; bit < 32; bit += 8) {
                if (bit == shift) continue;
                UINT32 a = (pixel >> bit) & 255, b = (out[col] >> bit) & 255;
                result |= ((a*(255-inverse) + b*inverse + 127)/255) << bit;
            }
            out[col] = result;
        }
    }
}

/* Assemble one complete damage rectangle from retained layers. No WM_PAINT
 * is generated here: visibility changes do not modify application content. */
/* Constant alpha applies to the complete window, including child controls.
 * Save the damaged background once, then composite the finished subtree. */
static void W32kPaintWindowTree(UINT16 slot, INT32 x, INT32 y, INT32 width, INT32 height)
{
    W32K_WINDOW_STATE *w = &g_w32k[slot];
    if (g_w32k_layers[slot].Pixels) {
        W32kPaintLayer(slot,x,y,width,height);
        return;
    }
    UINT32 alpha = (w->LayeredAttributesSet & 2) ? w->LayeredAlpha : 255;
    if (!alpha) return;
    BOOLEAN keyed = (w->LayeredAttributesSet & 1) != 0;
    UINT32 *behind = NULL;
    if (keyed || alpha < 255) {
        INT32 margin = w->Kind == W32K_KIND_TOPLEVEL ? W32K_SHADOW_MARGIN : 0;
        INT32 right = w->X + (INT32)w->W + margin, bottom = w->Y + (INT32)w->H + margin;
        if (right > x+width) right=x+width;
        if (bottom > y+height) bottom=y+height;
        if (x < w->X-margin) x=w->X-margin;
        if (y < w->Y-margin) y=w->Y-margin;
        width=right-x;
        height=bottom-y;
        if (width<=0 || height<=0) return;
        behind=ExAllocatePoolWithTag(NonPagedPool,(SIZE_T)width*height*4,'dneB');
        if (!behind) return;
        for (INT32 row=0; row<height; ++row)
            for (INT32 col=0; col<width; ++col)
                behind[row*width+col]=g_w32k_composite[(y+row)*g_w32k_composite_w+x+col];
    }
    if (w->Kind == W32K_KIND_TOPLEVEL)
        W32kPaintFrame(slot,x,y,width,height);
    else if (w->Kind != W32K_KIND_DESKTOP)
        W32kFillRectClipped(w->X,w->Y,w->W,w->H,0x1F1F1F,x,y,width,height);
    W32kCopyWindowClient(slot,g_w32k_composite,g_w32k_composite_w,x,y,width,height);
    W32kPaintChildren(slot,x,y,width,height,0);
    if (!behind) return;
    UINT32 key=GfxColor((UINT8)w->LayeredColorKey,(UINT8)(w->LayeredColorKey>>8),
                        (UINT8)(w->LayeredColorKey>>16));
    UINT32 mask=GfxColor(255,255,255);
    for (INT32 row=0; row<height; ++row) {
        UINT32 *out=g_w32k_composite+(y+row)*g_w32k_composite_w+x;
        for (INT32 col=0; col<width; ++col) {
            UINT32 fg=out[col], bg=behind[row*width+col];
            if (keyed && !((fg^key)&mask)) out[col]=bg;
            else if (alpha<255) {
                UINT32 color=0;
                for (UINT32 bit=0;bit<32;bit+=8)
                    color |= ((((fg>>bit)&255)*alpha+((bg>>bit)&255)*(255-alpha)+127)/255)<<bit;
                out[col]=color;
            }
        }
    }
    ExFreePool(behind);
}

/* GDI publishes complete window surfaces in dc_present. During redirection
 * collect their damage until the desktop worker presents the next frame.
 * Geometry changes still compose immediately against the retained surfaces. */
static struct {
    PKPROCESS Owner;
    UINT32 Generation;
    BOOLEAN Pending;
    INT32 Left, Top, Right, Bottom;
} redirection;

static void W32kFlushRedirection(void)
{
    if (!redirection.Pending) return;
    redirection.Pending = FALSE;
    W32kComposeRect(redirection.Left, redirection.Top,
                    redirection.Right - redirection.Left,
                    redirection.Bottom - redirection.Top);
}

static void W32kRedirectDamage(INT32 x, INT32 y, INT32 w, INT32 h)
{
    INT32 sw = (INT32)GfxFramebuffer.Width, sh = (INT32)GfxFramebuffer.Height;
    if (w <= 0 || h <= 0 || x >= sw || y >= sh || x <= -w || y <= -h) return;
    INT32 right = w > sw - x ? sw : x + w;
    INT32 bottom = h > sh - y ? sh : y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (!redirection.Pending || x < redirection.Left) redirection.Left = x;
    if (!redirection.Pending || y < redirection.Top) redirection.Top = y;
    if (!redirection.Pending || right > redirection.Right) redirection.Right = right;
    if (!redirection.Pending || bottom > redirection.Bottom) redirection.Bottom = bottom;
    redirection.Pending = TRUE;
}

/* Windows 7 WCA numbers differ from later versions. The redirection client
 * takes a single snapshot containing the flags, NC policy and Flip3D policy. */
static UINT64 SvNtUserComposition(UINT64 *a)
{
    UINT64 irq = KiIrqSave();
    UINT32 op = (UINT32)a[1], attr = (UINT32)a[2], value = (UINT32)a[3];
    UINT64 result = 0;
    if (!KiUserWindowValid(a[0], op == 2 || op == 4)) goto done;
    W32K_WINDOW_STATE *w = &g_w32k[(UINT16)a[0]];
    if (op == 0) {
        UINT32 info[] = {w->CompositionFlags, w->NcPolicy, w->FlipPolicy};
        if (!MmProbeForWrite(a[2], sizeof(info))) goto done;
        memcpy((void *)a[2], info, sizeof(info));
        result = 1;
    } else if (op == 1 || op == 2) {
        static const UINT16 masks[] = {
            0, 0, 0, 0x40, 2, 0, 4, 8, 0, 0, 0x20, 1, 0, 0, 0x200, 0x80, 0x100, 0x10
        };
        if (attr == 1 && op == 1) {
            value = redirection.Owner && !(w->CompositionFlags & 1) &&
                    (w->NcPolicy == 2 || (!w->NcPolicy && W32kHasCaption(w)));
        } else if (attr == 2 || attr == 8) {
            UINT32 *policy = attr == 2 ? &w->NcPolicy : &w->FlipPolicy;
            if (op == 2) {
                if (value > 2) goto done;
                *policy = value;
            }
            value = *policy;
        } else if (attr < sizeof(masks)/sizeof(*masks) && masks[attr]) {
            if (op == 2) {
                if (value) w->CompositionFlags |= masks[attr];
                else w->CompositionFlags &= ~masks[attr];
            }
            value = !!(w->CompositionFlags & masks[attr]);
        } else goto done;
        result = (1ULL << 32) | value;
    } else if (op == 3 && w->HasRegion) {
        result = ((UINT64)w->RegionHeight << 32) | w->RegionWidth;
    } else if (op == 4) {
        /* Only full rectangular regions are supported by the compositor. */
        if ((attr || value) && (attr != w->W || value != w->H)) goto done;
        w->RegionWidth = attr;
        w->RegionHeight = value;
        w->HasRegion = (attr || value);
        result = 1;
    } else if (op == 5 && MmProbeForWrite(a[2], 16)) {
        const USER_MIN_RECT *r = &g_shell_min_rect[(UINT16)a[0]];
        if (r->Window == a[0] && KiUserWindowValid(r->Listener, FALSE) &&
            g_window_shell_hook[(UINT16)r->Listener]) {
            memcpy((void *)a[2], &r->Left, 16);
            result = 1;
        }
    }
done:
    KiIrqRestore(irq);
    return result;
}

static void W32kCompositionChanged(void)
{
    ++redirection.Generation;
    for (UINT16 i = 1; i < W32K_SLOTS; ++i) {
        g_w32k[i].CompositorRefs = 0;
        g_w32k[i].PresentFlags = 0;
        g_w32k[i].NotifyOnDirty = g_w32k[i].DirtyPending = FALSE;
        g_w32k[i].DirtyCookie = g_w32k[i].UpdatedId = 0;
        g_w32k[i].ReadSerial = 0;
    }
    W32kScreenCompose();
    for (UINT16 i = 1; i < W32K_SLOTS; ++i) {
        if (!W32kWindowExists(i) || g_w32k[i].Parent ||
            g_w32k[i].Kind == W32K_KIND_MESSAGE || !g_window_owner[i]) continue;
        KiUserEnqueueMessage(KiUserWindowHandle(i), 0x031e /* WM_DWMCOMPOSITIONCHANGED */,
                             0, 0, 0, 0);
    }
}

BOOLEAN W32kStopRedirection(PKPROCESS process)
{
    UINT64 irq = KiIrqSave();
    BOOLEAN active = process && redirection.Owner == process;
    if (active) {
        KeLog("[w32k] redirection stopped pid=%u\n", (unsigned)process->ProcessId);
        redirection.Owner = NULL;
        redirection.Pending = FALSE; /* Full repaint includes pending damage. */
        W32kCompositionChanged();
    }
    KiIrqRestore(irq);
    return active;
}

/* A software surface is identified by its generation-checked window handle.
 * Only the registered compositor may consume a publication. Dirty rectangles
 * are accumulated in window coordinates across descendant DCs. */
static UINT64 SvNtGdiRedirectedSurface(UINT64 *a)
{
    UINT64 irq = KiIrqSave(), result = 0;
    if (!a[1]) { result = redirection.Generation; goto done; }
    if (a[1] == 9) {
        /* One token per armed surface, coalescing writes until collection. */
        if (redirection.Owner != KeGetCurrentThread()->Process ||
            !MmProbeForWrite(a[3], 4)) goto done;
        UINT32 capacity = (UINT32)a[2] / 32, count = 0;
        for (UINT16 i = 1; i < W32K_SLOTS; ++i)
            if (g_w32k[i].DirtyPending) ++count;
        *(UINT32 *)a[3] = count;
        if (count > capacity || (count && !MmProbeForWrite(a[0], count * 32))) goto done;
        UINT64 *tokens = (UINT64 *)a[0];
        for (UINT16 i = 1; i < W32K_SLOTS; ++i) {
            W32K_WINDOW_STATE *window = &g_w32k[i];
            if (!window->DirtyPending) continue;
            UINT64 record[4] = {window->DirtyCookie, KiUserWindowHandle(i),
                                window->UpdatedId, window->PresentFlags};
            memcpy(tokens, record, sizeof(record));
            tokens += 4;
            window->DirtyPending = FALSE;
        }
        result = 1;
        goto done;
    }
    if (redirection.Owner != KeGetCurrentThread()->Process ||
        !KiUserWindowValid(a[0], FALSE)) goto done;
    UINT16 slot = (UINT16)a[0];
    W32K_WINDOW_STATE *w = &g_w32k[slot];
    if (!W32kWindowExists(slot) || w->Kind == W32K_KIND_MESSAGE) goto done;
    switch (a[1]) {
    case 1:
        w->PresentFlags = (UINT32)a[2];
        result = 1;
        break;
    case 2:
        if (!MmProbeForRead(a[3], sizeof(UINT64))) break;
        memcpy(&w->UpdatedId, (void *)a[3], sizeof(UINT64));
        result = 1;
        break;
    case 3: {
        /* Software, no shared video allocation or GPU synchronization handle. */
        UINT32 data[12] = {0, w->W, w->H, 0, 21, 0}; /* D3DFMT_A8R8G8B8 */
        if (!MmProbeForWrite(a[3], sizeof(data))) break;
        memcpy((void *)a[3], data, sizeof(data));
        result = 1;
        break;
    }
    case 4: {
        INT32 data[5] = {0, 0, 0, 0, (INT32)w->PresentFlags};
        if (!MmProbeForWrite(a[3], sizeof(data))) break;
        if (w->ReadSerial != g_w32k_presented[slot]) {
            data[0] = w->DamageLeft;
            data[1] = w->DamageTop;
            data[2] = w->DamageRight;
            data[3] = w->DamageBottom;
            if (data[2] <= data[0] || data[3] <= data[1]) {
                data[0] = data[1] = 0;
                data[2] = w->W;
                data[3] = w->H;
            }
            w->ReadSerial = g_w32k_presented[slot];
        }
        memcpy((void *)a[3], data, sizeof(data));
        result = 1;
        break;
    }
    case 5:
        w->NotifyOnDirty = a[2] != 0;
        w->DirtyCookie = a[3];
        w->DirtyPending = w->NotifyOnDirty && w->ReadSerial != g_w32k_presented[slot];
        result = 1;
        break;
    case 6: {
        UINT32 style[8] = {0, w->W, w->H, 0, 0, 0, 0, 0};
        if (!MmProbeForWrite(a[3], sizeof(style))) break;
        memcpy((void *)a[3], style, sizeof(style));
        result = 1;
        break;
    }
    case 7:
        if (w->CompositorRefs == 0xffffffffu) break;
        ++w->CompositorRefs;
        result = 1;
        break;
    case 8:
        if (!w->CompositorRefs) break;
        --w->CompositorRefs;
        result = 1;
        break;
    }
done:
    KiIrqRestore(irq);
    return result;
}

static UINT64 SvNtUserRedirection(UINT64 *a)
{
    PKPROCESS caller = KeGetCurrentThread()->Process;
    UINT64 irq = KiIrqSave();
    BOOLEAN result = FALSE;
    switch (a[0]) {
    case 0: result = redirection.Owner != NULL; break;
    case 1:
        if (!redirection.Owner && PsOwnsSessionPort(caller) &&
            GfxAvailable() && W32kPrepareComposite()) {
            redirection.Owner = caller;
            KeLog("[w32k] redirection started pid=%u\n", (unsigned)caller->ProcessId);
            W32kCompositionChanged();
            result = TRUE;
        }
        break;
    case 2: result = W32kStopRedirection(caller); break;
    case 4: result = caller && redirection.Owner == caller; break;
    case 3:
        if (redirection.Owner) {
            W32kFlushRedirection();
            result = TRUE;
        }
        break;
    }
    KiIrqRestore(irq);
    return result;
}

#include "UserAnimation.inc"

static void W32kComposeRect(INT32 x, INT32 y, INT32 width, INT32 height)
{
    if (!GfxAvailable() || width <= 0 || height <= 0)
        return;
    INT32 sw = (INT32)GfxFramebuffer.Width, sh = (INT32)GfxFramebuffer.Height;
    if (x < 0) { width += x; x = 0; }
    if (y < 0) { height += y; y = 0; }
    if (x + width > sw) width = sw - x;
    if (y + height > sh) height = sh - y;
    if (width <= 0 || height <= 0)
        return;

    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    /* Pointer restoration also reads undamaged pixels from this raster. */
    if (!g_w32k_composite || g_w32k_composite_w!=(UINT32)sw ||
        g_w32k_composite_h!=(UINT32)sh) {
        if (!W32kEnsureComposite()) { KiReleaseRawSpinLock(&g_w32k_raster_lock, flags); return; }
        x=y=0; width=sw; height=sh;
    }
    HalConsoleSetGraphicsMode(TRUE);
    g_w32k_clip_x = x; g_w32k_clip_y = y;
    g_w32k_clip_w = width; g_w32k_clip_h = height;

    BOOLEAN covered=FALSE;
    UINT16 list[W32K_SLOTS];
    UINT32 count = 0;
    for (UINT16 slot = g_w32k_top; slot && count < W32K_SLOTS;
         slot = g_w32k[slot].ZPrev) {
        list[count++] = slot;
        /* A fully opaque window supplies every pixel inside its bounds.
         * Shadows and layered windows still need the pixels underneath. */
        W32K_WINDOW_STATE *w=&g_w32k[slot];
        if (slot!=transition.slot && w->Visible && !w->Minimized &&
            (w->Kind==W32K_KIND_TOPLEVEL || w->Kind==W32K_KIND_TASKBAR) &&
            !w->LayeredAttributesSet && !g_w32k_layers[slot].Pixels &&
            w->X<=x && w->Y<=y && w->X+(INT32)w->W>=x+width &&
            w->Y+(INT32)w->H>=y+height) { covered=TRUE; break; }
    }
    if (!covered) W32kPaintBackdrop(x,y,width,height);
    for (UINT32 i = count; i > 0; --i) {
        UINT16 slot = list[i - 1];
        if (slot==transition.slot) {
            W32kPaintTransition(x,y,width,height);
            continue;
        }
        W32K_WINDOW_STATE *window = &g_w32k[slot];
        if (!window->Kind || !window->Visible || window->Minimized ||
            window->Kind == W32K_KIND_CHILD || !window->W || !window->H)
            continue;
        INT32 margin = window->Kind == W32K_KIND_TOPLEVEL ? W32K_SHADOW_MARGIN : 0;
        if (window->X - margin >= x + width || window->Y - margin >= y + height ||
            window->X + (INT32)window->W + margin <= x ||
            window->Y + (INT32)window->H + margin <= y)
            continue;
        W32kPaintWindowTree(slot,x,y,width,height);
    }

    W32kPresentDamage(x, y, width, height);
    __sync_add_and_fetch(&g_w32k_xorg_frame_sequence, 1);
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
}

/* Export one retained window tree without unrelated desktop occluders.
 * The caller owns a screen-sized scratch raster; no socket I/O occurs while
 * the composition target is borrowed. */
static BOOLEAN W32kComposeWindow(UINT16 slot, UINT32 *pixels, UINT32 stride)
{
    if (!W32kWindowExists(slot) || !pixels || stride < GfxFramebuffer.Width)
        return FALSE;
    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    UINT32 *saved = g_w32k_composite;
    UINT32 saved_w = g_w32k_composite_w;
    INT32 old_x=g_w32k_clip_x, old_y=g_w32k_clip_y;
    INT32 old_w=g_w32k_clip_w, old_h=g_w32k_clip_h;
    g_w32k_composite = pixels; g_w32k_composite_w = stride;
    g_w32k_clip_x=0; g_w32k_clip_y=0;
    g_w32k_clip_w=GfxFramebuffer.Width; g_w32k_clip_h=GfxFramebuffer.Height;
    W32kRasterFill(0,0,g_w32k_clip_w,g_w32k_clip_h,GfxColor(255,255,255));
    W32kPaintWindowTree(slot,0,0,g_w32k_clip_w,g_w32k_clip_h);
    g_w32k_composite=saved; g_w32k_composite_w=saved_w;
    g_w32k_clip_x=old_x; g_w32k_clip_y=old_y;
    g_w32k_clip_w=old_w; g_w32k_clip_h=old_h;
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
    return TRUE;
}

void W32kScreenDamage(INT32 x, INT32 y, INT32 width, INT32 height)
{
    W32kComposeRect(x, y, width, height);
}

void W32kPresentWindowDamage(UINT16 slot, INT32 x, INT32 y, INT32 width, INT32 height)
{
    BOOLEAN visible = W32kOnScreen(slot);
    UINT64 serial = ++g_w32k_paint_serial;
    for (UINT32 depth = 0; slot && slot < W32K_SLOTS && depth < W32K_SLOTS; ++depth) {
        W32K_WINDOW_STATE *w = &g_w32k[slot];
        if (redirection.Owner) {
            INT32 sx, sy;
            W32kScreenPosition(slot, &sx, &sy);
            INT32 left = x - sx, top = y - sy;
            INT32 right = left + width, bottom = top + height;
            BOOLEAN first = w->ReadSerial == g_w32k_presented[slot];
            if (first || left < w->DamageLeft) w->DamageLeft = left;
            if (first || top < w->DamageTop) w->DamageTop = top;
            if (first || right > w->DamageRight) w->DamageRight = right;
            if (first || bottom > w->DamageBottom) w->DamageBottom = bottom;
            if (w->NotifyOnDirty) w->DirtyPending = TRUE;
        }
        g_w32k_presented[slot] = serial;
        slot = g_w32k[slot].Parent;
    }
    if (visible) {
        if (redirection.Owner) W32kRedirectDamage(x, y, width, height);
        else W32kComposeRect(x, y, width, height);
    }
}

void W32kScreenCompose(void)
{
    W32kComposeRect(0, 0, (INT32)GfxFramebuffer.Width,
                    (INT32)GfxFramebuffer.Height);
}

/* --- lifecycle ----------------------------------------------------------- */

/* CW_USEDEFAULT arrives as 0x80000000; Windows cascades such windows instead
 * of placing them at the raw value, which would be far off screen. Zero
 * dimensions are literal and must not create a default-sized visible window. */
static void W32kResolveDefaultPosition(INT32 *x, INT32 *y, UINT32 *w, UINT32 *h)
{
    INT32 sw = (INT32)GfxFramebuffer.Width, sh = (INT32)GfxFramebuffer.Height;
    if ((UINT32)*w == 0x80000000u)
        *w = sw > 900 ? 800 : (UINT32)(sw * 3 / 4);
    if ((UINT32)*h == 0x80000000u)
        *h = sh > 700 ? 600 : (UINT32)(sh * 2 / 3);
    if (*w > (UINT32)(sw - 40))
        *w = (UINT32)(sw - 40);
    if (*h > (UINT32)(sh - 80))
        *h = (UINT32)(sh - 80);
    if ((UINT32)*x == 0x80000000u) {
        g_w32k_cascade = (g_w32k_cascade + 1) % 8;
        *x = 24 + g_w32k_cascade * 24;
        *y = 24 + g_w32k_cascade * 24;
    } else if ((UINT32)*y == 0x80000000u) {
        *y = 24 + g_w32k_cascade * 24;
    }
}

UINT8 W32kClassifyWindow(const WCHAR *class_name, UINT32 style)
{
    if (style & WS_CHILD) return W32K_KIND_CHILD;
    if (!class_name) return W32K_KIND_TOPLEVEL;
    for (UINT32 i = 0; class_name[i]; ++i) {
        if (class_name[i] == 'W' && class_name[i + 1] == 'o' &&
            class_name[i + 2] == 'r' && class_name[i + 3] == 'k' &&
            class_name[i + 4] == 'e' && class_name[i + 5] == 'r' &&
            class_name[i + 6] == 'W')
            return W32K_KIND_DESKTOP;
        if (class_name[i] == 'P' && class_name[i + 1] == 'r' &&
            class_name[i + 2] == 'o' && class_name[i + 3] == 'g' &&
            class_name[i + 4] == 'm' && class_name[i + 5] == 'a' &&
            class_name[i + 6] == 'n')
            return W32K_KIND_DESKTOP;
        if (class_name[i] == 'S' && class_name[i + 1] == 'h' &&
            class_name[i + 2] == 'e' && class_name[i + 3] == 'l' &&
            class_name[i + 4] == 'l' && class_name[i + 5] == '_')
            return W32K_KIND_TASKBAR;
    }
    return W32K_KIND_TOPLEVEL;
}

void W32kScreenWindowCreated(UINT16 slot, const WCHAR *title, UINT32 style,
                             INT32 x, INT32 y, UINT32 w, UINT32 h, UINT8 kind)
{
    if (!slot || slot >= W32K_SLOTS)
        return;
    UINT64 flags = KiIrqSave();
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    memset(window, 0, sizeof(*window));
    g_w32k_presented[slot] = 0;
    window->Kind = kind;
    window->Visible = !!(style & 0x10000000u);
    /* The style decides which parts of the frame exist, so it is cached here:
     * the window record itself belongs to the owning process's address space
     * and the compositor also runs on threads that cannot reach it. */
    window->Style = style;
    if (kind == W32K_KIND_DESKTOP)
        window->Style = WS_POPUP;
    if (kind == W32K_KIND_TOPLEVEL)
        W32kResolveDefaultPosition(&x, &y, &w, &h);
    window->X = x;
    window->Y = y;
    window->W = w;
    window->H = h;
    if (title) {
        UINT32 i = 0;
        for (; i < W32K_TITLE_CHARS - 1 && title[i]; ++i)
            window->Title[i] = title[i];
        window->Title[i] = 0;
    }
    if (kind == W32K_KIND_MESSAGE) {
        KiIrqRestore(flags);
        return;
    }
    W32kRaise(slot);
    /* The child is not attached yet. Its first paint publishes its client. */
    if (kind == W32K_KIND_DESKTOP) window->Visible = TRUE;
    W32kDamageBounds(slot);
    (void)style;
    KiIrqRestore(flags);
}

#include "UserAppBars.inc"

static void W32kStartTransition(UINT16 slot, BOOLEAN restore)
{
    W32K_WINDOW_STATE *w=&g_w32k[slot];
    if (w->CompositionFlags & 0x40) return; /* transitions disabled */
    if (!w->Visible || w->Kind!=W32K_KIND_TOPLEVEL || w->Minimized!=restore ||
        !w->W || !w->H || (w->ExStyle & 0x80u)) return;
    INT32 sw=GfxFramebuffer.Width, sh=GfxFramebuffer.Height;
    if (sw<=0 || sh<=0 || sw>4096 || sh>2160) return;
    INT32 x=w->X<0 ? 0 : w->X, y=w->Y<0 ? 0 : w->Y;
    INT32 right=w->X+(INT32)w->W, bottom=w->Y+(INT32)w->H;
    if (right>sw) right=sw;
    if (bottom>sh) bottom=sh;
    if (x>=right || y>=bottom) return;
    UINT32 *pixels=ExAllocatePoolWithTag(NonPagedPool,(SIZE_T)sw*sh*4,'minA');
    if (!pixels) return;
    if (!W32kComposeWindow(slot,pixels,sw)) { ExFreePool(pixels); return; }
    BAR_RECT area=desktop_work_area();
    INT32 tx=(x+right)/2, ty=sh-1;
    if (area.bottom<sh) ty=area.bottom;
    else if (area.top>0) ty=area.top-1;
    else if (area.left>0 || area.right<sw) {
        tx=area.left>0 ? area.left-1 : area.right;
        ty=(y+bottom)/2;
    }
    INT32 tw=1, th=1;
    const USER_MIN_RECT *r=&g_shell_min_rect[slot];
    if (r->Window && r->Window==KiUserWindowHandle(slot) &&
        KiUserWindowValid(r->Listener,FALSE) && g_window_shell_hook[(UINT16)r->Listener]) {
        tx=r->Left; ty=r->Top;
        tw=r->Right-tx; th=r->Bottom-ty;
    }
    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    UINT32 *previous = transition.pixels;
    transition=(W32K_TRANSITION){slot,restore,KeGetTickCount(),pixels,(UINT32)sw,
        x,y,right-x,bottom-y,tx,ty,tw,th,restore ? 1024u : 0u};
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
    if (previous) {
        ExFreePool(previous);
        W32kScreenCompose();
    }
}

void W32kScreenWindowDestroyed(UINT16 slot)
{
    if (!W32kWindowExists(slot))
        return;
    UINT64 flags = KiIrqSave();
    INT32 x, y; W32kScreenPosition(slot, &x, &y);
    INT32 w = (INT32)g_w32k[slot].W, h = (INT32)g_w32k[slot].H;
    BOOLEAN visible=W32kOnScreen(slot);
    W32kEndTransition(slot);
    W32kReplaceLayer(slot, (W32K_LAYER){0});
    remove_desktop_bar(KiUserWindowHandle(slot));
    UINT64 raster = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    W32kUnlinkLocked(slot);
    if (g_w32k_active == slot)
        g_w32k_active = 0;
    if (g_w32k_capture == slot)
        g_w32k_capture = 0;
    if (g_w32k_focus == slot) g_w32k_focus = 0;
    if (g_w32k_drag == slot)
        g_w32k_drag = 0;
    memset(&g_w32k[slot], 0, sizeof(g_w32k[slot]));
    KiReleaseRawSpinLock(&g_w32k_raster_lock, raster);
    if (visible) W32kComposeRect(x - W32K_SHADOW_MARGIN, y - W32K_SHADOW_MARGIN,
                    w + 2 * W32K_SHADOW_MARGIN, h + 2 * W32K_SHADOW_MARGIN);
    KiIrqRestore(flags);
}

void W32kScreenSetTitle(UINT16 slot, const WCHAR *title)
{
    if (!W32kWindowExists(slot))
        return;
    UINT64 flags = KiIrqSave();
    UINT32 i = 0;
    if (title)
        for (; i < W32K_TITLE_CHARS - 1 && title[i]; ++i)
            g_w32k[slot].Title[i] = title[i];
    g_w32k[slot].Title[i] = 0;
    if (g_w32k[slot].Kind==W32K_KIND_TOPLEVEL && W32kOnScreen(slot))
        W32kComposeRect(g_w32k[slot].X, g_w32k[slot].Y, (INT32)g_w32k[slot].W,
                        W32K_CAPTION_HEIGHT + 2);
    KiIrqRestore(flags);
}

/* SetWindowTextW reaches the frame by handle, the way user32 calls it. */
void W32kSetWindowText(UINT64 hwnd, const WCHAR *text)
{
    W32kScreenSetTitle((UINT16)(hwnd & 0xFFFF), text);
}

static BOOLEAN W32kApplyWindowGeometry(UINT64 hwnd, INT32 x, INT32 y,
                                       UINT32 width, UINT32 height)
{
    UINT16 slot = (UINT16)(hwnd & 0xFFFF);
    if (!W32kWindowExists(slot))
        return FALSE;
    UINT64 flags = KiIrqSave();
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    if (window->X == x && window->Y == y && window->W == width &&
        window->H == height)
    {
        KiIrqRestore(flags);
        return FALSE;
    }
    BOOLEAN was_drawn=W32kOnScreen(slot);
    INT32 old_x, old_y; W32kScreenPosition(slot, &old_x, &old_y);
    UINT32 old_w = window->W, old_h = window->H;
    BOOLEAN resized = window->W != width || window->H != height;
    window->X = x;
    window->Y = y;
    window->W = width;
    window->H = height;
    if (window->Kind == W32K_KIND_DESKTOP) {
        W32kScreenCompose();
        KiIrqRestore(flags);
        return FALSE;
    }
    if (!was_drawn) {
        W32kDamageBounds(slot);
        KiIrqRestore(flags);
        return resized;
    }
    W32kScreenPosition(slot, &x, &y);
    INT32 damage_left = old_x < x ? old_x : x;
    INT32 damage_top = old_y < y ? old_y : y;
    INT32 old_right = old_x + (INT32)old_w;
    INT32 new_right = x + (INT32)width;
    INT32 old_bottom = old_y + (INT32)old_h;
    INT32 new_bottom = y + (INT32)height;
    INT32 damage_right = old_right > new_right ? old_right : new_right;
    INT32 damage_bottom = old_bottom > new_bottom ? old_bottom : new_bottom;
    /* Recompose the union once so the old and new positions never appear as
     * two separately presented intermediate frames during a drag. */
    W32kComposeRect(damage_left - W32K_SHADOW_MARGIN, damage_top - W32K_SHADOW_MARGIN,
                    damage_right - damage_left + 2 * W32K_SHADOW_MARGIN,
                    damage_bottom - damage_top + 2 * W32K_SHADOW_MARGIN);
    KiIrqRestore(flags);
    return resized;
}

void W32kMoveWindow(UINT64 hwnd, INT32 x, INT32 y, UINT32 width, UINT32 height)
{
    UINT16 slot = (UINT16)hwnd;
    if (W32kApplyWindowGeometry(hwnd, x, y, width, height)) {
        if (g_w32k[slot].Visible) W32kInvalidateWindow(slot);
        INT32 cx, cy, cw, ch;
        W32kClientOrigin(slot, &cx, &cy, &cw, &ch);
        W32kSendWindowMessage(slot, W32K_WM_SIZE, g_w32k[slot].Maximized ? 2 : 0,
                              (INT64)(UINT32)((((UINT32)ch & 0xFFFF) << 16) |
                                              ((UINT32)cw & 0xFFFF)));
    }
}

static void W32kMaximizeWindow(UINT16 slot, BOOLEAN maximize)
{
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    if (window->Maximized == maximize) return;
    if (maximize) {
        window->RestoreX = (UINT32)window->X;
        window->RestoreY = (UINT32)window->Y;
        window->RestoreW = window->W;
        window->RestoreH = window->H;
    }
    BAR_RECT area = desktop_work_area();
    INT32 x = maximize ? area.left : (INT32)window->RestoreX;
    INT32 y = maximize ? area.top : (INT32)window->RestoreY;
    INT32 width = maximize ? area.right-area.left : (INT32)window->RestoreW;
    INT32 height = maximize ? area.bottom-area.top : (INT32)window->RestoreH;
    if (width <= 0 || height <= 0) return;
    if (!window->Minimized) {
        W32kStartTransition(slot,FALSE);
        UINT64 raster = KiAcquireRawSpinLock(&g_w32k_raster_lock);
        if (transition.slot==slot) {
            transition.target_x=x;
            transition.target_y=y;
            transition.target_w=width;
            transition.target_h=height;
        }
        KiReleaseRawSpinLock(&g_w32k_raster_lock, raster);
    }
    window->Maximized = maximize;
    W32kMoveWindow(KiUserWindowHandle(slot),x,y,width,height);
}

static void W32kShowWindowLocked(UINT64 hwnd, UINT32 command)
{
    UINT16 slot = (UINT16)(hwnd & 0xFFFF);
    if (!W32kWindowExists(slot))
        return;
    if ((command == 0 || command == 2 || command == 6 || command == 7) &&
        g_w32k_drag == slot) {
        g_w32k_drag = 0;
        g_w32k[slot].Dragging = 0;
    }
    if (g_w32k[slot].Kind == W32K_KIND_DESKTOP) {
        g_w32k[slot].Visible = TRUE;
        W32kScreenCompose();
        return;
    }
    BOOLEAN visible = command != 0;
    /* A hidden capture owner must not intercept the next button press. */
    if ((!visible || command==2 || command==6 || command==7) && g_w32k_capture) {
        for (UINT16 w=g_w32k_capture; w; w=g_w32k[w].Parent) {
            if (w!=slot) continue;
            UINT16 old=g_w32k_capture;
            g_w32k_capture=0;
            W32kSendWindowMessage(old,0x0215 /* WM_CAPTURECHANGED */,0,0);
            break;
        }
    }
    if (g_w32k[slot].Visible != visible)
        W32kSendWindowMessage(slot, W32K_WM_SHOWWINDOW, visible, 0);
    if (g_w32k[slot].Kind == W32K_KIND_CHILD) {
        if (g_w32k[slot].Visible==visible) return;
        BOOLEAN was_drawn=W32kOnScreen(slot);
        g_w32k[slot].Visible = visible;
        if (visible) W32kInvalidateWindow(slot);
        if (!was_drawn && !W32kOnScreen(slot)) return;
        INT32 sx, sy; W32kScreenPosition(slot, &sx, &sy);
        W32kComposeRect(sx, sy, (INT32)g_w32k[slot].W, (INT32)g_w32k[slot].H);
        return;
    }
    if (!visible) W32kEndTransition(slot);
    if (command == 2 || command == 6 || command == 7) {
        W32kStartTransition(slot,FALSE);
        g_w32k[slot].Visible = TRUE;
        g_w32k[slot].Minimized = TRUE;
        if (g_w32k_active == slot) W32kSetFocus(0);
        W32kComposeRect(g_w32k[slot].X - W32K_SHADOW_MARGIN,
                        g_w32k[slot].Y - W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[slot].W + 2 * W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[slot].H + 2 * W32K_SHADOW_MARGIN);
        return;
    }
    BOOLEAN resize = (command == 3 && !g_w32k[slot].Maximized) ||
        ((command == 1 || (command == 9 && !g_w32k[slot].Minimized)) &&
         g_w32k[slot].Maximized);
    if (resize) W32kMaximizeWindow(slot,command == 3);
    if (visible) W32kStartTransition(slot,TRUE);
    g_w32k[slot].Visible = visible;
    if (visible) {
        g_w32k[slot].Minimized = FALSE;
        W32kInvalidateWindow(slot);
        W32kRaise(slot);
        if (command != 4 && command != 8 && !(g_w32k[slot].ExStyle & 0x08000000u)) {
            UINT16 focus = W32kWindowExists(g_w32k_focus) &&
                           W32kRootSlot(g_w32k_focus) == slot ? g_w32k_focus : slot;
            W32kSetFocus(KiUserWindowHandle(focus));
        }
        W32kComposeRect(g_w32k[slot].X - W32K_SHADOW_MARGIN,
                        g_w32k[slot].Y - W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[slot].W + 2 * W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[slot].H + 2 * W32K_SHADOW_MARGIN);
        if (resize) return; /* W32kMoveWindow already sent WM_SIZE. */
        INT32 cx, cy, cw, ch;
        W32kClientOrigin(slot, &cx, &cy, &cw, &ch);
        W32kSendWindowMessage(slot, W32K_WM_SIZE, g_w32k[slot].Maximized ? 2 : 0,
                              (INT64)(UINT32)((((UINT32)ch & 0xFFFF) << 16) |
                                              ((UINT32)cw & 0xFFFF)));
    } else {
        W32kComposeRect(g_w32k[slot].X - W32K_SHADOW_MARGIN,
                        g_w32k[slot].Y - W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[slot].W + 2 * W32K_SHADOW_MARGIN,
                        (INT32)g_w32k[slot].H + 2 * W32K_SHADOW_MARGIN);
        if (g_w32k_active == slot)
            W32kSetFocus(0);
    }
}

static void KiUserUpdateShellWindow(UINT16 slot)
{
    /* Notify taskbars about visible top-level application windows. */
    BOOLEAN visible = g_window_shell_ready[slot] && W32kWindowExists(slot) &&
        g_w32k[slot].Kind == W32K_KIND_TOPLEVEL && g_w32k[slot].Visible &&
        !(g_w32k[slot].ExStyle & 0x80u); /* WS_EX_TOOLWINDOW */
    if (visible == g_window_shell_visible[slot]) return;
    g_window_shell_visible[slot] = visible;
    KiUserNotifyShell(slot, visible ? 1 : 2); /* HSHELL_WINDOWCREATED/DESTROYED */
    if (visible && W32kActiveSlot() == slot)
        KiUserNotifyShell(slot, 4); /* activation can precede publication */
}

static UINT64 SvNtUserFlashTaskbar(UINT64 *arguments)
{
    UINT64 window = arguments[0];
    if (!KiUserWindowValid(window, FALSE)) return 0;
    UINT16 slot = (UINT16)window;
    if (g_window_shell_visible[slot] && W32kActiveSlot() != slot)
        KiUserNotifyShell(slot, 0x8006); /* HSHELL_FLASH */
    return 1;
}

void W32kShowWindow(UINT64 hwnd, UINT32 command)
{
    UINT64 flags = KiIrqSave();
    W32kShowWindowLocked(hwnd, command);
    UINT16 slot = (UINT16)hwnd;
    if (slot < W32K_WINDOW_SLOTS) KiUserUpdateShellWindow(slot);
    KiIrqRestore(flags);
}

BOOLEAN W32kGetRect(UINT64 hwnd, INT32 *rect, BOOLEAN client)
{
    UINT16 slot = (UINT16)(hwnd & 0xFFFF);
    if (!W32kWindowExists(slot))
        return FALSE;
    if (!rect || !MmProbeForWrite((UINT64)rect, 16))
        return FALSE;
    if (client) {
        INT32 x, y, w, h;
        W32kClientOrigin(slot, &x, &y, &w, &h);
        rect[0] = 0;
        rect[1] = 0;
        rect[2] = w;
        rect[3] = h;
        return TRUE;
    }
    UINT32 width, height;
    if (!W32kWindowRect(slot, &rect[0], &rect[1], &width, &height)) return FALSE;
    rect[2] = rect[0] + (INT32)width;
    rect[3] = rect[1] + (INT32)height;
    return TRUE;
}

static void W32kMinimizeWindow(UINT16 slot, BOOLEAN minimize)
{
    if (!W32kWindowExists(slot))
        return;
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    if (window->Minimized == minimize)
        return;
    UINT64 flags = KiIrqSave();
    W32kStartTransition(slot,!minimize);
    window->Minimized = minimize;
    W32kComposeRect(window->X - W32K_SHADOW_MARGIN, window->Y - W32K_SHADOW_MARGIN,
                    (INT32)window->W + 2 * W32K_SHADOW_MARGIN,
                    (INT32)window->H + 2 * W32K_SHADOW_MARGIN);
    if (minimize) {
        if (g_w32k_active == slot)
            W32kSetFocus(0);
    } else {
        W32kRaise(slot);
        W32kSetActive(slot);
    }
    KiIrqRestore(flags);
}

/* Public wrapper used when the frame needs to repaint after a state change. */
void W32kInvalidateFrame(UINT16 slot)
{
    W32kDamageBounds(slot);
}

/* --- input --------------------------------------------------------------- */

static UINT64 W32kMouseLParam(INT32 x, INT32 y)
{
    return (UINT64)(UINT32)(((UINT16)(y & 0xFFFF) << 16) |
                            (UINT16)(x & 0xFFFF));
}

static UINT64 W32kMouseWParam(UINT8 buttons)
{
    UINT64 wparam = 0;
    if (buttons & 1) wparam |= 0x0001; /* MK_LBUTTON */
    if (buttons & 2) wparam |= 0x0002; /* MK_RBUTTON */
    if (buttons & 4) wparam |= 0x0010; /* MK_MBUTTON */
    if (g_w32k_shift) wparam |= 0x0004;
    if (g_w32k_ctrl) wparam |= 0x0008;
    return wparam;
}

static void W32kSendWindowMessage(UINT16 slot, UINT32 message, UINT64 wparam,
                                  INT64 lparam)
{
    if (!W32kWindowExists(slot))
        return;
    UINT64 hwnd = KiUserWindowHandle(slot);
    if (!hwnd)
        return;
    KiUserEnqueueMessage(hwnd, message, wparam, lparam,
                         g_w32k_pointer_x, g_w32k_pointer_y);
}

/* Character input follows the keyboard, which reports translated characters:
 * delivering them here keeps the layout, the shift state and dead keys in one
 * place instead of re-deriving them from virtual keys. */
void W32kPostCharacter(UINT16 character)
{
    UINT16 target = W32kFocusWindow();
    if (!target)
        return;
    W32kSendWindowMessage(target, W32K_WM_CHAR, character, 1);
}

static void W32kHandleCaptionDrag(UINT16 slot)
{
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    INT32 x = window->DragOriginX + (g_w32k_pointer_x - window->DragPointerX);
    INT32 y = window->DragOriginY + (g_w32k_pointer_y - window->DragPointerY);
    INT32 limit = (INT32)GfxFramebuffer.Height - W32K_CAPTION_HEIGHT - 8;
    if (y > limit) y = limit;
    W32kMoveWindow(KiUserWindowHandle(slot), x, y, window->W, window->H);
}

static UINT64 W32kHoverTicks(UINT32 milliseconds)
{
    return ((UINT64)milliseconds + 9) / 10;
}

static void W32kPollMouseHover(UINT64 now)
{
    if (!g_w32k_hover.Window || now < g_w32k_hover.Due) return;
    UINT16 slot = W32kWindowAt(g_w32k_pointer_x, g_w32k_pointer_y);
    UINT64 hwnd = g_w32k_hover.Window;
    g_w32k_hover.Window = 0;
    if (!slot || KiUserWindowHandle(slot) != hwnd) return;
    BOOLEAN client = FALSE;
    if (W32kHitTest(slot, g_w32k_pointer_x, g_w32k_pointer_y, &client) != W32K_PART_CLIENT)
        return;
    INT32 x, y, width, height;
    W32kClientOrigin(slot, &x, &y, &width, &height);
    W32kSendWindowMessage(slot, 0x02A1 /* WM_MOUSEHOVER */,
                          W32kMouseWParam(g_w32k_pointer_buttons),
                          W32kMouseLParam(g_w32k_pointer_x - x, g_w32k_pointer_y - y));
}

static void W32kUpdateAsyncKey(UINT8 key, BOOLEAN pressed)
{
    if (pressed) {
        UINT8 state = __atomic_load_n(&g_w32k_async_keys[key], __ATOMIC_RELAXED);
        while (!(state & 0x80) &&
               !__atomic_compare_exchange_n(&g_w32k_async_keys[key], &state,
                   0xc0, FALSE, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    } else {
        __atomic_fetch_and(&g_w32k_async_keys[key], 0x40, __ATOMIC_RELAXED);
    }
}

static UINT64 SvNtUserGetAsyncKeyState(UINT64 *a)
{
    if (a[0] >= 256) return 0;
    UINT8 state = __atomic_fetch_and(&g_w32k_async_keys[a[0]], 0x80, __ATOMIC_RELAXED);
    return ((UINT32)(state & 0x80) << 8) | ((state & 0x40) >> 6);
}

static void W32kUpdatePointer(INT32 x, INT32 y, UINT8 buttons, BOOLEAN moved)
{
    UINT16 slot = g_w32k_drag ? g_w32k_drag :
                  g_w32k_capture ? g_w32k_capture : W32kWindowAt(x, y);
    BOOLEAN in_client = FALSE;
    UINT8 part = slot ? W32kHitTest(slot, x, y, &in_client) : W32K_PART_NONE;

    UINT16 hovered = W32kWindowAt(x, y);
    if (g_w32k_hover.Window) {
        if (KiUserWindowHandle(hovered) != g_w32k_hover.Window) {
            g_w32k_hover.Window = 0;
        } else if (x < g_w32k_hover.X - 2 || x > g_w32k_hover.X + 2 ||
                   y < g_w32k_hover.Y - 2 || y > g_w32k_hover.Y + 2) {
            g_w32k_hover.X = x;
            g_w32k_hover.Y = y;
            g_w32k_hover.Due = KeGetTickCount() + W32kHoverTicks(g_w32k_hover.Milliseconds);
        }
    }
    for (UINT16 other = 1; other < W32K_SLOTS; ++other) {
        if (g_w32k[other].TrackLeave && hovered != other) {
            g_w32k[other].TrackLeave = FALSE;
            W32kSendWindowMessage(other, 0x02A3, 0, 0); /* WM_MOUSELEAVE */
        }
    }
    for (UINT16 other = 1; other < W32K_SLOTS; ++other) {
        UINT8 hot = W32K_PART_NONE;
        if (other == hovered && g_w32k[other].Kind == W32K_KIND_TOPLEVEL) {
            BOOLEAN client = FALSE;
            hot = W32kHitTest(other, x, y, &client);
            if (hot < W32K_PART_MINIMIZE || hot > W32K_PART_CLOSE)
                hot = W32K_PART_NONE;
        }
        if (g_w32k[other].HotPart != hot) {
            g_w32k[other].HotPart = hot;
            if (W32kOnScreen(other)) {
                W32K_WINDOW_STATE *w=&g_w32k[other];
                INT32 width=3*W32K_BUTTON_WIDTH+W32K_BORDER;
                W32kComposeRect(w->X+(INT32)w->W-width,w->Y,width,W32K_CAPTION_HEIGHT);
            }
        }
    }

    if (moved && slot && g_w32k[slot].Dragging) {
        W32kHandleCaptionDrag(slot);
        part = W32K_PART_CAPTION;
    }
    if (moved && slot && (part == W32K_PART_CLIENT || g_w32k_capture == slot)) {
        INT32 cx, cy, cw, ch;
        W32kClientOrigin(slot, &cx, &cy, &cw, &ch);
        W32kSendWindowMessage(slot, W32K_WM_MOUSEMOVE, W32kMouseWParam(buttons),
                              W32kMouseLParam(x - cx, y - cy));
    }
}

static void W32kInputMouseLocked(INT32 x, INT32 y, UINT8 buttons)
{
    static const UINT8 mouse_keys[] = {1, 2, 4};
    UINT8 transitions = buttons ^ g_w32k_pointer_buttons;
    for (unsigned i = 0; i < sizeof(mouse_keys); ++i) {
        UINT8 bit = 1u << i;
        if (transitions & bit) W32kUpdateAsyncKey(mouse_keys[i], (buttons & bit) != 0);
    }
    BOOLEAN pressed = (buttons & 1) && !(g_w32k_pointer_buttons & 1);
    BOOLEAN released = !(buttons & 1) && (g_w32k_pointer_buttons & 1);
    if (!g_w32k_pointer_valid) {
        g_w32k_pointer_valid = TRUE;
        g_w32k_pointer_x = x;
        g_w32k_pointer_y = y;
        g_w32k_pointer_buttons = buttons;
        W32kPresentPointerArea(x, y);
        return;
    }

    INT32 old_x = g_w32k_pointer_x, old_y = g_w32k_pointer_y;
    UINT8 changed = g_w32k_pointer_buttons ^ buttons;
    g_w32k_pointer_x = x;
    g_w32k_pointer_y = y;

    UINT16 target = g_w32k_drag ? g_w32k_drag :
                    g_w32k_capture ? g_w32k_capture : W32kWindowAt(x, y);
    BOOLEAN in_client = FALSE;
    UINT8 part = target ? W32kHitTest(target, x, y, &in_client)
                        : W32K_PART_NONE;
    if (pressed && target) {
        if (g_w32k[target].Kind == W32K_KIND_TOPLEVEL &&
            part != W32K_PART_NONE && part != W32K_PART_CLIENT) {
            W32kSetZOrder(target, 0);
            if (g_w32k_active != target && !(g_w32k[target].ExStyle & 0x08000000u))
                W32kSetFocus(KiUserWindowHandle(target));
            if(part==W32K_PART_MENU){
                W32kSendWindowMessage(target,W32K_WM_SYSCOMMAND,0xf090,W32kMouseLParam(x,y));
            } else if (part == W32K_PART_CAPTION) {
                W32K_WINDOW_STATE *window = &g_w32k[target];
                window->Dragging = 1;
                g_w32k_drag = target;
                window->DragPointerX = x;
                window->DragPointerY = y;
                window->DragOriginX = window->X;
                window->DragOriginY = window->Y;
            } else if (part == W32K_PART_MINIMIZE) {
                W32kSendWindowMessage(target, W32K_WM_SYSCOMMAND,
                                      W32K_SC_MINIMIZE, 0);
                W32kMinimizeWindow(target, TRUE);
            } else if (part == W32K_PART_MAXIMIZE) {
                BOOLEAN maximize = !g_w32k[target].Maximized;
                W32kSendWindowMessage(target, W32K_WM_SYSCOMMAND,
                                      maximize ? W32K_SC_MAXIMIZE
                                               : W32K_SC_RESTORE,
                                      0);
                W32kMaximizeWindow(target, maximize);
            } else if (part == W32K_PART_CLOSE) {
                W32kSendWindowMessage(target, W32K_WM_SYSCOMMAND, W32K_SC_CLOSE,
                                      0);
            }
        }
    }

    if (released) {
        for (UINT16 slot = 1; slot < W32K_SLOTS; ++slot)
            g_w32k[slot].Dragging = 0;
        g_w32k_drag = 0;
    }

    g_w32k_pointer_buttons = buttons;

    if (target && (changed & 7) &&
        (part == W32K_PART_CLIENT || g_w32k_capture == target)) {
        INT32 cx, cy, cw, ch;
        W32kClientOrigin(target, &cx, &cy, &cw, &ch);
        /* Each button has a DOWN, UP, DBLCLK triplet. */
        for (unsigned i = 0; i < 3; ++i) {
            UINT8 bit = 1u << i;
            if (!(changed & bit)) continue;
            UINT32 msg = buttons & bit ? W32K_WM_LBUTTONDOWN : W32K_WM_LBUTTONUP;
            msg += 3*i;
            UINT64 wparam = W32kMouseWParam(buttons);
            if (buttons & bit) msg = W32kMouseDownMessage(target, msg, wparam, x, y);
            /* The receiving thread must ask the window procedure about
             * activation before changing focus or delivering button-down. */
            UINT32 activate = (buttons & bit) && !g_w32k_capture ? 0x20000u : 0;
            KiUserEnqueueMessagePrivate(KiUserWindowHandle(target), msg, wparam,
                W32kMouseLParam(x - cx, y - cy), x, y, activate, FALSE);
        }
    }

    /* Button-only packets still update hover and chrome, but do not move
     * the pointer or enqueue a second input event after the click. */
    BOOLEAN moved = x != old_x || y != old_y;
    W32kUpdatePointer(x, y, buttons, moved);
    if (moved) {
        W32kPresentPointerArea(old_x, old_y);
        W32kPresentPointerArea(x, y);
    }
}

static UINT32 g_w32k_last_input_time;

static UINT64 SvNtUserLastInputTime(UINT64 *arguments)
{
    (void)arguments;
    return __atomic_load_n(&g_w32k_last_input_time, __ATOMIC_RELAXED);
}

void W32kInputMouse(INT32 x, INT32 y, UINT8 buttons)
{
    UINT64 flags = KiIrqSave();
    __atomic_store_n(&g_w32k_last_input_time, (UINT32)(KeGetTickCount() * 10),
                     __ATOMIC_RELAXED);
    W32kInputMouseLocked(x, y, buttons);
    KiIrqRestore(flags);
}

/* Scan code to virtual key: the Set 1 make codes Windows uses. */
static UINT8 W32kVirtualKey(UINT16 scan)
{
    switch (scan) {
    case 0x01: return 0x1B;
    case 0x0C: return 0xBD; case 0x0D: return 0xBB;
    case 0x1A: return 0xDB; case 0x1B: return 0xDD;
    case 0x27: return 0xBA; case 0x28: return 0xDE;
    case 0x29: return 0xC0; case 0x2B: return 0xDC;
    case 0x33: return 0xBC; case 0x34: return 0xBE;
    case 0x35: return 0xBF;
    case 0x37: return 0x6A; case 0x4A: return 0x6D;
    case 0x4E: return 0x6B;
    case 0x3A: return 0x14;
    case 0x0E: return 0x08;
    case 0x0F: return 0x09;
    case 0x1C: return 0x0D;
    case 0x1D: return 0x11;
    case 0x2A: return 0x10;
    case 0x36: return 0x10;
    case 0x38: return 0x12;
    case 0x39: return 0x20;
    case 0x3B: return 0x70; case 0x3C: return 0x71;
    case 0x3D: return 0x72; case 0x3E: return 0x73;
    case 0x3F: return 0x74; case 0x40: return 0x75;
    case 0x41: return 0x76; case 0x42: return 0x77;
    case 0x43: return 0x78; case 0x44: return 0x79;
    case 0x57: return 0x7A; case 0x58: return 0x7B;
    case 0x47: return 0x24; case 0x48: return 0x26;
    case 0x49: return 0x21; case 0x4B: return 0x25;
    case 0x4D: return 0x27; case 0x4F: return 0x23;
    case 0x50: return 0x28; case 0x51: return 0x22;
    case 0x52: return 0x2D; case 0x53: return 0x2E;
    case 0x5B: return 0x5B; case 0x5C: return 0x5C;
    default: break;
    }
    if (scan >= 0x02 && scan <= 0x0B) {
        static const UINT8 digits[10] = {'1','2','3','4','5','6','7','8','9','0'};
        return digits[scan - 0x02];
    }
    if (scan >= 0x10 && scan <= 0x19) {
        static const UINT8 row[10] = {'Q','W','E','R','T','Y','U','I','O','P'};
        return row[scan - 0x10];
    }
    if (scan >= 0x1E && scan <= 0x26) {
        static const UINT8 row[9] = {'A','S','D','F','G','H','J','K','L'};
        return row[scan - 0x1E];
    }
    if (scan >= 0x2C && scan <= 0x32) {
        static const UINT8 row[7] = {'Z','X','C','V','B','N','M'};
        return row[scan - 0x2C];
    }
    return 0;
}

static void W32kInputWindowMouse(UINT16 root, INT32 x, INT32 y, UINT8 buttons)
{
    UINT64 flags=KiIrqSave();
    UINT16 previous=g_w32k_input_root;
    g_w32k_input_root=root;
    W32kInputMouse(x,y,buttons);
    g_w32k_input_root=previous;
    KiIrqRestore(flags);
}

void W32kInputKey(UINT16 event, UINT16 character)
{
    BOOLEAN release = (event & 0x100) != 0;
    UINT16 scan = event & 0x7F;
    UINT8 vk = W32kVirtualKey(scan);
    if ((event & 0x200) && scan == 0x35) vk = 0x6F;
    if (vk == 0x10) g_w32k_shift = !release;
    else if (vk == 0x11) g_w32k_ctrl = !release;
    else if (vk == 0x12) g_w32k_alt = !release;
    if (!vk)
        return;
    __atomic_store_n(&g_w32k_last_input_time, (UINT32)(KeGetTickCount() * 10),
                     __ATOMIC_RELAXED);
    W32kUpdateAsyncKey(vk, !release);
    UINT16 target = W32kFocusWindow();
    if (!target)
        return;
    UINT64 lparam = 1 | ((UINT64)(scan & 0xFF) << 16) |
                    ((event & 0x200) ? 1ULL << 24 : 0) |
                    (release ? 0xC0000000ULL : 0);
    /* Carry layout translation privately with the key. TranslateMessage
     * posts it only if the application has not consumed an accelerator. */
    BOOLEAN system = g_w32k_alt || vk == 0x12;
    if (g_w32k_alt) lparam |= 1ULL << 29;
    KiUserEnqueueMessagePrivate(KiUserWindowHandle(target),
        system ? (release ? 0x105 : 0x104) :
                 (release ? W32K_WM_KEYUP : W32K_WM_KEYDOWN),
        vk, (INT64)lparam, g_w32k_pointer_x, g_w32k_pointer_y,
        !release && character ? 0x10000u | character : 0, FALSE);
}

/* Keyboard ownership: once a window has focus the window manager turns raw key
 * transitions into WM_KEYDOWN/WM_KEYUP and consumes them. */
BOOLEAN W32kKeyboardOwner(void)
{
    return W32kFocusWindow() != 0;
}

/* --- services ------------------------------------------------------------ */

static BOOLEAN W32kNotifyCaptureChanged(UINT64 previous, UINT64 next, UINT64 result)
{
    if (!previous || previous == next) return FALSE;
    PKTHREAD caller = KeGetCurrentThread();
    UINT16 slot = (UINT16)previous;
    UINT64 proc = KiWindowProcOf(previous);
    if (caller && proc && g_window_owner[slot] == caller->ThreadId &&
        KiStartUserCallback(proc, previous, 0x0215 /* WM_CAPTURECHANGED */, 0,
                            next, CB_CONT_CAPTURE, previous, 0x0215, result))
        return TRUE;
    W32kSendWindowMessage(slot, 0x0215, 0, (INT64)next);
    return FALSE;
}

static UINT64 NtUserSetCapture(UINT64 *a)
{
    UINT64 next = a[0], previous = KiUserWindowHandle(g_w32k_capture);
    if (next && !KiUserWindowValid(next, TRUE)) return 0;
    g_w32k_capture = (UINT16)next;
    if (W32kNotifyCaptureChanged(previous, next, previous)) return 0;
    return previous;
}

static UINT64 NtUserReleaseCapture(UINT64 *a)
{
    (void)a;
    UINT64 previous = KiUserWindowHandle(g_w32k_capture);
    PKTHREAD caller = KeGetCurrentThread();
    if (!previous || !caller || g_window_owner[(UINT16)previous] != caller->ThreadId)
        return 0;
    g_w32k_capture = 0;
    if (W32kNotifyCaptureChanged(previous, 0, 1)) return 0;
    return 1;
}

static UINT64 SvNtUserGetCapture(UINT64 *a)
{
    (void)a;
    PKTHREAD caller = KeGetCurrentThread();
    UINT16 slot = g_w32k_capture;
    return caller && slot && g_window_owner[slot] == caller->ThreadId
        ? KiUserWindowHandle(slot) : 0;
}

static UINT64 NtUserSetFocus(UINT64 *a)
{
    if (a[0] && !KiUserWindowValid(a[0], TRUE))
        return 0;
    UINT64 previous = KiUserWindowHandle(W32kFocusWindow());
    W32kSetFocus(a[0]);
    return previous;
}

static UINT64 NtUserGetFocus(UINT64 *a)
{
    (void)a;
    PKTHREAD caller = KeGetCurrentThread();
    UINT16 focus = W32kFocusWindow();
    return caller && focus && g_window_owner[focus] == caller->ThreadId ? KiUserWindowHandle(focus) : 0;
}

static UINT64 NtUserWindowFromPoint(UINT64 *a)
{
    /* (POINT pt) by value on x64: x in a[0], y in a[1]. */
    UINT16 slot = W32kWindowAt((INT32)a[0], (INT32)a[1]);
    return KiUserWindowHandle(slot);
}

static void W32kSetStyle(UINT16 slot, UINT32 style)
{
    if(!W32kWindowExists(slot))return;
    BOOLEAN was_visible=g_w32k[slot].Visible;
    UINT32 changed=g_w32k[slot].Style^style;
    g_w32k[slot].Style=style;
    if (changed & (WS_CAPTION|WS_SYSMENU|0x00070000u)) {
        W32kDamageBounds(slot);
        W32kInvalidateWindow(slot);
    }
    if(was_visible!=((style&WS_VISIBLE_)!=0))W32kShowWindow(KiUserWindowHandle(slot),(style&WS_VISIBLE_)?5:0);
}

/* SetParent changes containment, not WS_CHILD/WS_POPUP. Preserve the window's
 * screen position by converting its origin into the new parent's client space,
 * matching win32u's SetParent/SetWindowPos coordinate handling. */
static UINT64 SvNtUserSetParent(UINT64 *a)
{
    UINT64 child = a[0], parent = a[1];
    if (parent == SV_DESKTOP_HWND) parent = 0;
    if (!KiUserWindowValid(child, TRUE) ||
        (parent && !KiUserWindowValid(parent, FALSE)) ||
        !MmProbeForWrite(a[2], sizeof(UINT64)))
        return 1400; /* ERROR_INVALID_WINDOW_HANDLE */

    UINT16 slot = (UINT16)child, parent_slot = (UINT16)parent;
    UINT64 flags = KiIrqSave();
    W32K_WINDOW_STATE *window = &g_w32k[slot];
    if ((window->Kind != W32K_KIND_CHILD && window->Kind != W32K_KIND_TOPLEVEL) ||
        W32kMessageOnly(parent_slot)) {
        KiIrqRestore(flags);
        return 50; /* ERROR_NOT_SUPPORTED */
    }
    for (UINT16 ancestor = parent_slot; ancestor; ancestor = W32kWindowParent(ancestor)) {
        if (ancestor == slot) {
            KiIrqRestore(flags);
            return 87; /* ERROR_INVALID_PARAMETER */
        }
    }

    UINT64 record = PROCESS_USER_OBJECT_ARENA_VA + (UINT64)slot * 0x200;
    if (!MmProbeForWrite(record + WND_PARENT_OFF, sizeof(UINT64))) {
        KiIrqRestore(flags);
        return 1400;
    }
    UINT16 old_parent = window->Parent;
    *(UINT64 *)a[2] = old_parent ? KiUserWindowHandle(old_parent) : SV_DESKTOP_HWND;
    if (old_parent != parent_slot) {
        INT32 screen_x, screen_y, parent_x = 0, parent_y = 0;
        W32kScreenPosition(slot, &screen_x, &screen_y);
        if (parent_slot) {
            INT32 client_width, client_height;
            W32kClientOrigin(parent_slot, &parent_x, &parent_y,
                             &client_width, &client_height);
        }
        window->Parent = parent_slot;
        window->Kind = parent_slot ? W32K_KIND_CHILD : W32K_KIND_TOPLEVEL;
        window->X = screen_x - parent_x;
        window->Y = screen_y - parent_y;
        *(UINT64 *)(record + WND_PARENT_OFF) = parent;
        W32kRaise(slot);
        /* Descendants may have validated their initial paint while the old
         * parent was hidden. Redraw every visible member of the moved tree. */
        for (UINT16 candidate = 1; candidate < W32K_SLOTS; ++candidate) {
            for (UINT16 ancestor = candidate;
                 W32kWindowExists(ancestor) && g_w32k[ancestor].Visible;
                 ancestor = g_w32k[ancestor].Parent) {
                if (ancestor == slot) {
                    W32kInvalidateWindow(candidate);
                    break;
                }
            }
        }
        W32kScreenCompose();
    }
    KiIrqRestore(flags);
    return 0;
}

/* Keep the generation in the registered HWND. Window teardown withdraws
 * the registration even on process exit without WM_DESTROY. */
static UINT64 SvNtUserGetShellWindow(UINT64 *a)
{
    (void)a;
    UINT64 hwnd = __atomic_load_n(&g_user_shell_hwnd, __ATOMIC_ACQUIRE);
    return KiUserWindowValid(hwnd, FALSE) ? hwnd : 0;
}

static UINT64 SvNtUserSetShellWindow(UINT64 *a)
{
    UINT64 hwnd = a[0], empty = 0;
    UINT16 slot = (UINT16)hwnd;
    PKTHREAD caller = KeGetCurrentThread();
    if (!caller || !KiUserWindowValid(hwnd, TRUE) ||
        g_window_owner[slot] != caller->ThreadId || g_window_destroying[slot] ||
        !W32kWindowExists(slot) || g_w32k[slot].Parent ||
        g_w32k[slot].Kind == W32K_KIND_MESSAGE ||
        (g_w32k[slot].ExStyle & 8 /* WS_EX_TOPMOST */)) return FALSE;
    return __atomic_compare_exchange_n(&g_user_shell_hwnd, &empty, hwnd, FALSE,
                                       __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

static UINT64 SvNtUserGetDesktopWindow(UINT64 *a)
{
    (void)a;
    return GfxAvailable() ? SV_DESKTOP_HWND : 0;
}

static UINT64 desktop_rect(UINT64 address)
{
    if (!GfxAvailable() || !MmProbeForWrite(address, 4 * sizeof(INT32)))
        return 0;
    INT32 *rect = (INT32 *)address;
    rect[0] = rect[1] = 0;
    rect[2] = (INT32)GfxFramebuffer.Width;
    rect[3] = (INT32)GfxFramebuffer.Height;
    return 1;
}

static UINT64 NtUserGetWindowRect(UINT64 *a)
{
    if (a[0] == SV_DESKTOP_HWND) return desktop_rect(a[1]);
    if (!KiUserWindowValid(a[0], FALSE))
        return 0;
    return W32kGetRect(a[0], (INT32 *)a[1], FALSE) ? 1 : 0;
}

/* Private client contract: source HWND, target HWND, POINT array, count. */
static UINT64 NtUserMapWindowPoints(UINT64 *a)
{
    UINT64 from = a[0] == SV_DESKTOP_HWND ? 0 : a[0];
    UINT64 to = a[1] == SV_DESKTOP_HWND ? 0 : a[1];
    if ((from && !KiUserWindowValid(from, TRUE)) ||
        (to && !KiUserWindowValid(to, TRUE)) || a[3]>65536 ||
        !MmProbeForWrite(a[2], a[3]*8)) return 0;
    INT32 sx=0,sy=0,tx=0,ty=0,w,h;
    if(from)W32kClientOrigin((UINT16)from,&sx,&sy,&w,&h);
    if(to)W32kClientOrigin((UINT16)to,&tx,&ty,&w,&h);
    INT32 dx=sx-tx,dy=sy-ty;INT32 *p=(INT32*)a[2];
    for(UINT64 i=0;i<a[3];i++){p[i*2]+=dx;p[i*2+1]+=dy;}
    return (UINT32)((UINT16)dx|((UINT32)(UINT16)dy<<16));
}

static UINT64 SvNtUserIsIconic(UINT64 *a)
{
    return KiUserWindowValid(a[0], FALSE) && g_w32k[(UINT16)a[0]].Minimized;
}

/* Public read-only window metadata is visible across processes. Never read
 * the target process's user arena: its retained kernel state owns these bits. */
static UINT64 SvNtUserQueryWindowState(UINT64 *a)
{
    if (a[0]==SV_DESKTOP_HWND) return GfxAvailable() ? 3 : 0;
    if (!KiUserWindowValid(a[0],FALSE)) return 0;
    UINT64 irq=KiIrqSave();
    UINT16 slot=(UINT16)a[0], ancestor=slot;
    UINT64 result=1 | (g_w32k[slot].Minimized ? 4 : 0) |
                      (g_w32k[slot].Maximized ? 8 : 0);
    BOOLEAN visible=TRUE;
    unsigned depth=0;
    for (; ancestor && depth<W32K_SLOTS; depth++) {
        if (!W32kWindowExists(ancestor) || !g_w32k[ancestor].Visible) { visible=FALSE; break; }
        ancestor=g_w32k[ancestor].Parent;
    }
    if (ancestor && depth==W32K_SLOTS) visible=FALSE;
    if (g_window_destroying[slot]) result|=16;
    if (visible) result|=2;
    KiIrqRestore(irq);
    return result;
}

static UINT64 SvNtUserSetCursorPos(UINT64 *a)
{
    if (!GfxAvailable()) return 0;
    UINT64 flags = KiIrqSave();
    INT32 x = (INT32)a[0], y = (INT32)a[1];
    UINT8 buttons = HalMouseWarp(&x, &y);
    W32kInputMouseLocked(x, y, g_w32k_pointer_valid ? g_w32k_pointer_buttons : buttons);
    KiIrqRestore(flags);
    return 1;
}

static UINT64 SvNtUserGetCursorPos(UINT64 *a)
{
    INT32 *point = (INT32 *)a[0];
    if (!MmProbeForWrite(a[0], 2 * sizeof(*point))) return 0;
    UINT64 flags = KiIrqSave();
    INT32 x = g_w32k_pointer_x, y = g_w32k_pointer_y;
    KiIrqRestore(flags);
    point[0] = x;
    point[1] = y;
    return 1;
}

static UINT64 SvNtUserGetCursorInfo(UINT64 *a)
{
    struct { UINT32 Size, Flags; UINT64 Cursor; INT32 X,Y; } *info = (void *)a[0];
    if (!MmProbeForWrite(a[0],sizeof(*info)) || info->Size != sizeof(*info)) return 0;
    PKTHREAD caller = KeGetCurrentThread();
    USER_MSG_QUEUE *queue = caller ? KiUserQueueForThread(caller->ThreadId) : NULL;
    if (!queue) return 0;
    UINT64 flags = KiIrqSave();
    info->Flags = queue->CursorCount >= 0;
    info->Cursor = queue->Cursor;
    info->X = g_w32k_pointer_x;
    info->Y = g_w32k_pointer_y;
    KiIrqRestore(flags);
    return 1;
}

static UINT64 child_window_from_point(UINT64 *a, UINT32 options)
{
    if ((options & ~7u) || !KiUserWindowValid(a[0], TRUE)) return 0;
    UINT16 parent = (UINT16)a[0];
    INT32 x = (INT32)a[1], y = (INT32)a[2];
    UINT64 flags = KiIrqSave();
    INT32 sx, sy, width, height;
    W32kClientOrigin(parent, &sx, &sy, &width, &height);
    UINT64 result = 0;
    if (x >= 0 && y >= 0 && x < width && y < height) {
        result = a[0];
        for (UINT16 slot = g_w32k_top; slot; slot = g_w32k[slot].ZPrev) {
            const W32K_WINDOW_STATE *child = &g_w32k[slot];
            if (child->Parent != parent || child->Kind != W32K_KIND_CHILD)
                continue;
            if (((options & 1u) && !child->Visible) ||
                ((options & 2u) && (child->Style & 0x08000000u)) ||
                ((options & 4u) && (child->ExStyle & 0x00000020u)))
                continue;
            INT64 dx = (INT64)x - child->X, dy = (INT64)y - child->Y;
            if (dx >= 0 && dy >= 0 && dx < child->W && dy < child->H) {
                result = KiUserWindowHandle(slot);
                break;
            }
        }
    }
    KiIrqRestore(flags);
    return result;
}

static UINT64 SvNtUserChildWindowFromPoint(UINT64 *a)
{
    return child_window_from_point(a, 0);
}

static UINT64 SvNtUserChildWindowFromPointEx(UINT64 *a)
{
    return child_window_from_point(a, (UINT32)a[3]);
}

static UINT64 NtUserGetClientRect(UINT64 *a)
{
    if (a[0] == SV_DESKTOP_HWND) return desktop_rect(a[1]);
    if (!KiUserWindowValid(a[0], TRUE))
        return 0;
    return W32kGetRect(a[0], (INT32 *)a[1], TRUE) ? 1 : 0;
}

static UINT64 NtUserSetWindowText(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE))
        return 0;
    const WCHAR *text = (const WCHAR *)a[1];
    WCHAR local[W32K_TITLE_CHARS];
    UINT32 i = 0;
    if (text && MmProbeForRead((UINT64)text, sizeof(WCHAR))) {
        for (; i < W32K_TITLE_CHARS - 1; ++i) {
            if (!MmProbeForRead((UINT64)(text + i), sizeof(WCHAR)))
                break;
            local[i] = text[i];
            if (!local[i])
                break;
        }
    }
    local[i] = 0;
    W32kSetWindowText(a[0], local);
    return 1;
}

static UINT64 NtUserGetWindowText(UINT64 *a)
{
    UINT16 slot = (UINT16)(a[0] & 0xFFFF);
    if (!KiUserWindowValid(a[0], FALSE) || !W32kWindowExists(slot))
        return 0;
    WCHAR *out = (WCHAR *)a[1];
    UINT32 capacity = (UINT32)a[2];
    if (!out || !capacity || !MmProbeForWrite((UINT64)out,
                                              (UINT64)capacity * sizeof(WCHAR)))
        return 0;
    UINT32 i = 0;
    for (; i + 1 < capacity && g_w32k[slot].Title[i]; ++i)
        out[i] = g_w32k[slot].Title[i];
    out[i] = 0;
    return i;
}

/* Public TRACKMOUSEEVENT layout on x64. Hover timers remain unsupported;
 * leave tracking belongs to each HWND and is armed again after delivery. */
static UINT64 NtUserTrackMouseEvent(UINT64 *a)
{
    enum { Hover = 1, Leave = 2, Query = 0x40000000u, Cancel = 0x80000000u };
    UINT8 *event = (UINT8 *)a[0];
    if (!event || !MmProbeForRead(a[0], 24) || *(UINT32 *)event != 24) return 0;
    UINT32 requested = *(UINT32 *)(event + 4);
    UINT64 hwnd = *(UINT64 *)(event + 8);
    UINT32 milliseconds = *(UINT32 *)(event + 16);
    if (requested & Query) {
        if (!MmProbeForWrite(a[0], 24)) return 0;
        UINT32 state = 0;
        PKTHREAD thread = KeGetCurrentThread();
        UINT64 flags = KiIrqSave();
        UINT16 slot = g_w32k_hover.Window ? (UINT16)g_w32k_hover.Window :
                      W32kWindowAt(g_w32k_pointer_x, g_w32k_pointer_y);
        if (slot && thread && g_window_owner[slot] == thread->ThreadId) {
            if (g_w32k[slot].TrackLeave) state |= Leave;
            if (g_w32k_hover.Window == KiUserWindowHandle(slot)) state |= Hover;
        }
        *(UINT32 *)(event + 4) = state;
        *(UINT64 *)(event + 8) = state ? KiUserWindowHandle(slot) : 0;
        *(UINT32 *)(event + 16) = state & Hover ? g_w32k_hover.Milliseconds : 0;
        KiIrqRestore(flags);
        return 1;
    }
    if (!KiUserWindowValid(hwnd, TRUE) || !(requested & (Hover | Leave)) ||
        (requested & ~(Cancel | Hover | Leave)))
        return 0;
    UINT16 slot = (UINT16)hwnd;
    UINT64 flags = KiIrqSave();
    if (requested & Cancel) {
        if (requested & Leave) g_w32k[slot].TrackLeave = FALSE;
        if ((requested & Hover) && g_w32k_hover.Window == hwnd) g_w32k_hover.Window = 0;
    } else if (W32kWindowAt(g_w32k_pointer_x, g_w32k_pointer_y) != slot) {
        if (requested & Leave) W32kSendWindowMessage(slot, 0x02A3 /* WM_MOUSELEAVE */, 0, 0);
    } else {
        if (requested & Leave) g_w32k[slot].TrackLeave = TRUE;
        if (requested & Hover) {
            if (!milliseconds || milliseconds == 0xffffffffu) milliseconds = 400;
            g_w32k_hover.Window = hwnd;
            g_w32k_hover.Milliseconds = milliseconds;
            g_w32k_hover.X = g_w32k_pointer_x;
            g_w32k_hover.Y = g_w32k_pointer_y;
            g_w32k_hover.Due = KeGetTickCount() + W32kHoverTicks(milliseconds);
        }
    }
    KiIrqRestore(flags);
    return 1;
}

void W32kSetMenuBar(UINT16 slot,const WCHAR *labels,UINT32 count,BOOLEAN present)
{
    if(!W32kWindowExists(slot)||g_w32k[slot].Kind!=W32K_KIND_TOPLEVEL)return;
    UINT64 flags=KiIrqSave();
    W32K_WINDOW_STATE *w=&g_w32k[slot];w->MenuPresent=present;
    w->MenuCount=count>16?16:count;
    memset(w->MenuLabels,0,sizeof(w->MenuLabels));
    if(labels)for(UINT32 i=0;i<w->MenuCount;i++){
        memcpy(w->MenuLabels[i],labels+i*64,126);w->MenuLabels[i][63]=0;
    }
    W32kDamageBounds(slot);KiIrqRestore(flags);
}
static UINT64 NtUserMenuBar(UINT64 *a)
{
    if(!KiUserWindowValid(a[0],TRUE))return 0;
    UINT16 slot=(UINT16)a[0];
    if(a[1]==0)return g_window_menus[slot];
    if(a[1]!=1&&a[1]!=2)return 0;
    if(a[4]>16||(a[4]&&!MmProbeForRead(a[3],a[4]*128)))return 0;
    if(a[1]==1)g_window_menus[slot]=a[2];
    W32kSetMenuBar(slot,(const WCHAR*)a[3],(UINT32)a[4],g_window_menus[slot]!=0);
    return 1;
}

/* GW_* traversal follows sibling Z-order, not allocation-slot order. */
static BOOLEAN KiCaptureFindName(UINT64 address, WCHAR *out, UINT32 capacity, UINT16 *atom)
{
    if (!MmProbeForRead(address,sizeof(UNICODE_STRING))) return FALSE;
    UNICODE_STRING name = *(const UNICODE_STRING *)address;
    if (atom && (UINT64)name.Buffer <= 0xffff && !name.Length) {
        *atom = (UINT16)(UINT64)name.Buffer;
        return *atom != 0;
    }
    if ((name.Length & 1) || name.Length > name.MaximumLength ||
        name.Length/2 >= capacity) return FALSE;
    if (name.Length) {
        if (!MmProbeForRead((UINT64)name.Buffer,name.Length)) return FALSE;
        memcpy(out,name.Buffer,name.Length);
    }
    out[name.Length/2] = 0;
    return TRUE;
}

/* Search the desktop's kernel window list, including windows owned by
 * other processes. Never enter a foreign window procedure to read a title. */
static UINT64 NtUserFindWindowEx(UINT64 *a)
{
    WCHAR name[32], title[W32K_TITLE_CHARS];
    UINT16 atom = 0;
    if (a[2] && !KiCaptureFindName(a[2],name,32,&atom)) return 0;
    if (a[3] && !KiCaptureFindName(a[3],title,W32K_TITLE_CHARS,NULL)) return 0;
    UINT64 parent = a[0], after = a[1];
    BOOLEAN only_messages = parent == (UINT64)-3;
    BOOLEAN include_messages = !parent || only_messages;
    if (parent == SV_DESKTOP_HWND || only_messages) parent = 0;
    if (parent && !KiUserWindowValid(parent,FALSE)) return 0;
    if (parent && W32kMessageOnly((UINT16)parent)) only_messages = include_messages = TRUE;
    if (after && !KiUserWindowValid(after,FALSE)) return 0;

    for (unsigned pass = only_messages; pass <= include_messages; ++pass) {
        UINT16 slot = pass ? 1 : g_w32k_top;
        for (UINT32 depth=0; slot && slot<W32K_SLOTS && depth<W32K_SLOTS; ++depth) {
            UINT16 current = slot;
            W32K_WINDOW_STATE *w = &g_w32k[current];
            slot = pass ? current+1 : w->ZPrev;
            if (!W32kWindowExists(current) || (w->Kind == W32K_KIND_MESSAGE) != pass ||
                w->Parent != (UINT16)parent || g_window_destroying[current]) continue;
            UINT64 hwnd = KiUserWindowHandle(current);
            if (!hwnd) continue;
            if (after) {
                if (hwnd == after) after = 0;
                continue;
            }
            USER_CLASS_LOCAL *cls = g_window_classes[current];
            if (a[2] && (!cls || (atom ? cls->Atom != atom : !KiWideEqual(cls->Name,name)))) continue;
            if (a[3] && !KiWideEqual(w->Title,title)) continue;
            return hwnd;
        }
    }
    return 0;
}

static UINT64 NtUserWindowRelation(UINT64 *a)
{
    /* GetTopWindow(NULL) starts at the desktop's top-level children. */
    if((a[0] || a[1]!=5) && !KiUserWindowValid(a[0],FALSE))return 0;
    UINT16 slot=(UINT16)a[0],parent=g_w32k[slot].Parent;
    UINT32 command=(UINT32)a[1];
    if(command==4){
        if(g_w32k[slot].Style&WS_CHILD)return 0;
        UINT64 owner=g_w32k[slot].Owner;
        return owner&&KiUserWindowValid(owner,FALSE)?owner:0;
    }
    UINT16 candidate=0;
    if(command==5){parent=slot;candidate=g_w32k_top;}
    else if(command==0||command==1)candidate=g_w32k_top;
    else if(command==2)candidate=g_w32k[slot].ZPrev;
    else if(command==3)candidate=g_w32k[slot].ZNext;
    else return 0;
    UINT16 result=0;
    for(UINT32 depth=0;candidate&&depth<W32K_SLOTS;depth++){
        if(g_w32k[candidate].Parent==parent){result=candidate;if(command!=1)break;}
        candidate=command==3?g_w32k[candidate].ZNext:g_w32k[candidate].ZPrev;
    }
    return result?KiUserWindowHandle(result):0;
}

void W32kScreenSetStatic(UINT16 slot,BOOLEAN is_static){if(W32kWindowExists(slot))g_w32k[slot].IsStatic=is_static;}

static UINT64 SvNtUserSetForegroundWindow(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], FALSE)) return 0;
    UINT16 root = W32kRootSlot((UINT16)a[0]);
    if (!root || !g_w32k[root].Visible || (g_w32k[root].ExStyle & 0x08000000u)) return 0;
    W32kSetZOrder(root, 0);
    W32kSetFocus(KiUserWindowHandle(root));
    return W32kActiveSlot() == root;
}

static UINT64 SvNtUserSetNonClientTheme(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    UINT16 slot = (UINT16)a[0];
    UINT32 mask = (UINT32)a[2] & 15u;
    UINT64 irq = KiIrqSave();
    UINT32 old = g_w32k[slot].NonClientThemeFlags;
    UINT32 flags = (old & ~mask) | ((UINT32)a[1] & mask);
    g_w32k[slot].NonClientThemeFlags = flags;
    if (flags != old) W32kInvalidateFrame(slot);
    KiIrqRestore(irq);
    return 1;
}
