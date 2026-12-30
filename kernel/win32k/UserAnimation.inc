/* Capture the actual window tree before changing its state. Keep window
 * geometry and message dispatch independent of the intermediate frames. */
typedef struct {
    UINT16 slot;
    BOOLEAN restoring;
    UINT64 started;
    UINT32 *pixels, stride;
    INT32 x, y, width, height, target_x, target_y, target_w, target_h;
    UINT32 progress;
} W32K_TRANSITION;
static W32K_TRANSITION transition;
enum { W32K_ANIMATION_TICKS = 18 };

static void W32kPaintTransition(INT32 x, INT32 y, INT32 width, INT32 height)
{
    W32K_TRANSITION *t=&transition;
    INT32 p=(INT32)t->progress;
    INT32 w=t->width-(t->width-t->target_w)*p/1024;
    INT32 h=t->height-(t->height-t->target_h)*p/1024;
    INT32 left=t->x+(t->target_x-t->x)*p/1024;
    INT32 top=t->y+(t->target_y-t->y)*p/1024;
    INT32 right=left+w, bottom=top+h;
    if (right>x+width) right=x+width;
    if (bottom>y+height) bottom=y+height;
    if (x<left) x=left;
    if (y<top) y=top;
    for (INT32 row=y;row<bottom;++row) {
        UINT32 *dst=g_w32k_composite+row*g_w32k_composite_w;
        const UINT32 *src=t->pixels+(t->y+(row-top)*t->height/h)*t->stride+t->x;
        for (INT32 col=x;col<right;++col)
            dst[col]=src[(col-left)*t->width/w];
    }
}

static void W32kTransitionDamage(const W32K_TRANSITION *t)
{
    INT32 x=t->x<t->target_x ? t->x : t->target_x;
    INT32 y=t->y<t->target_y ? t->y : t->target_y;
    INT32 right=t->x+t->width, bottom=t->y+t->height;
    if (right<t->target_x+t->target_w) right=t->target_x+t->target_w;
    if (bottom<t->target_y+t->target_h) bottom=t->target_y+t->target_h;
    W32kComposeRect(x-W32K_SHADOW_MARGIN,y-W32K_SHADOW_MARGIN,
                    right-x+2*W32K_SHADOW_MARGIN,bottom-y+2*W32K_SHADOW_MARGIN);
}

/* Detach only while no painter can still be sampling the bitmap.
 * Recomposition takes the same lock, so perform it after releasing it. */
static UINT32 *W32kDetachTransitionLocked(void)
{
    UINT32 *pixels = transition.pixels;
    transition = (W32K_TRANSITION){0};
    return pixels;
}

static void W32kEndTransition(UINT16 slot)
{
    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    UINT32 *pixels = transition.slot == slot ? W32kDetachTransitionLocked() : NULL;
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
    if (pixels) {
        ExFreePool(pixels);
        W32kScreenCompose();
    }
}

void W32kAdvanceAnimations(void)
{
    UINT64 irq = KiIrqSave();
    W32kFlushRedirection();
    W32K_TRANSITION damage = {0};
    UINT32 *retired = NULL;
    UINT64 flags = KiAcquireRawSpinLock(&g_w32k_raster_lock);
    if (transition.slot) {
        UINT64 elapsed = KeGetTickCount() - transition.started;
        if (elapsed >= W32K_ANIMATION_TICKS) {
            retired = W32kDetachTransitionLocked();
        } else {
            UINT32 time = (UINT32)elapsed * 1024 / W32K_ANIMATION_TICKS;
            UINT32 p = time * time * (3072 - 2*time) / (1024*1024);
            if (transition.restoring) p = 1024 - p;
            if (transition.progress != p) {
                transition.progress = p;
                damage = transition;
            }
        }
    }
    KiReleaseRawSpinLock(&g_w32k_raster_lock, flags);
    if (retired) {
        ExFreePool(retired);
        W32kScreenCompose();
    } else if (damage.slot) {
        W32kTransitionDamage(&damage);
    }
    KiIrqRestore(irq);
}
