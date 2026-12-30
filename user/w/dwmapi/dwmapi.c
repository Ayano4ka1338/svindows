/* Query the interactive session, including changes made by another process. */
__declspec(dllimport) unsigned long long SvNtUserRedirection(unsigned);
typedef unsigned long DWORD;
typedef struct { long left, top, right, bottom; } RECT;
__declspec(dllimport) int IsWindow(void *);
__declspec(dllimport) int GetWindowRect(void *, RECT *);
__declspec(dllimport) DWORD GetSysColor(int);
#define DISABLED ((long)0x80263001u)
#define INVALID ((long)0x80070057u)
#define BAD_WINDOW ((long)0x80070578u)

long DwmIsCompositionEnabled(int *out)
{
    if (!out) return INVALID;
    *out = SvNtUserRedirection(0) != 0;
    return 0;
}
long DwmFlush(void)
{
    return SvNtUserRedirection(3) ? 0 : DISABLED;
}
int DwmDefWindowProc(void *window, unsigned msg, unsigned long long wp, long long lp, long long *out)
{
    (void)window; (void)msg; (void)wp; (void)lp;
    if (out) *out = 0;
    return 0;
}

long DwmGetColorizationColor(DWORD *color, int *opaque)
{
    if (!color || !opaque) return INVALID;
    DWORD rgb = GetSysColor(2);
    *color = 0xff000000u | ((rgb & 255) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 255);
    *opaque = 1;
    return 0;
}

long DwmpGetColorizationParameters(DWORD *params)
{
    if (!params) return INVALID;
    int opaque;
    DwmGetColorizationColor(params, &opaque);
    params[1] = params[0];
    params[2] = 100;
    params[3] = params[4] = params[5] = 0;
    params[6] = opaque;
    return 0;
}

typedef struct { DWORD attribute; void *data; DWORD size; } COMPOSITION_DATA;
__declspec(dllimport) int GetWindowCompositionAttribute(void *, COMPOSITION_DATA *);
__declspec(dllimport) int SetWindowCompositionAttribute(void *, const COMPOSITION_DATA *);

static long window_attribute(void *window, DWORD id, void *value, DWORD size, int write)
{
    /* DWMWA_DISALLOW_PEEK and EXCLUDED_FROM_PEEK use different WCA ids. */
    static const unsigned char attributes[] = {0,1,2,3,4,5,6,7,8,9,10,14,17};
    if (!IsWindow(window)) return BAD_WINDOW;
    if (!value || !id || id >= sizeof(attributes)) return INVALID;
    COMPOSITION_DATA data = {attributes[id], value, size};
    if (write ? SetWindowCompositionAttribute(window, &data) :
                GetWindowCompositionAttribute(window, &data)) return 0;
    return INVALID;
}

long DwmGetWindowAttribute(void *window, DWORD id, void *value, DWORD size)
{ return window_attribute(window, id, value, size, 0); }

long DwmSetWindowAttribute(void *window, DWORD id, const void *value, DWORD size)
{ return window_attribute(window, id, (void *)value, size, 1); }

long DwmExtendFrameIntoClientArea(void *window, const RECT *margins)
{
    if (!margins) return INVALID;
    if (!IsWindow(window)) return BAD_WINDOW;
    return SvNtUserRedirection(0) ? (long)0x80004001u /* E_NOTIMPL */ : DISABLED;
}
long DwmEnableBlurBehindWindow(void *window, const void *blur)
{
    if (!blur) return INVALID;
    if (!IsWindow(window)) return BAD_WINDOW;
    return SvNtUserRedirection(0) ? (long)0x80004001u /* E_NOTIMPL */ : DISABLED;
}
long DwmRegisterThumbnail(void *dest, void *src, void **out)
{
    if (!out) return INVALID;
    *out = 0;
    if (!IsWindow(dest) || !IsWindow(src)) return BAD_WINDOW;
    return DISABLED;
}
long DwmpRegisterThumbnail(void *dest, void *src, int flags, int type, void **out)
{
    (void)flags; (void)type;
    return DwmRegisterThumbnail(dest, src, out);
}
long DwmUnregisterThumbnail(void *handle) { return handle ? DISABLED : INVALID; }
long DwmQueryThumbnailSourceSize(void *handle, void *out)
{ return handle && out ? DISABLED : INVALID; }
long DwmpQueryThumbnailType(void *handle, DWORD *type)
{ return handle && type ? DISABLED : INVALID; }
long DwmUpdateThumbnailProperties(void *handle, const void *properties)
{ return handle && properties ? DISABLED : INVALID; }
long DwmpStartOrStopFlip3D(void) { return DISABLED; }
long DwmpActivateLivePreview(int enable, void *src, void *dest, DWORD flags)
{
    (void)src; (void)dest; (void)flags;
    return enable ? DISABLED : 0;
}

/* The framebuffer backend has no shareable DXGI resources. */
static long shared_surface_status(void *hwnd)
{
    if (!IsWindow(hwnd)) return BAD_WINDOW;
    return SvNtUserRedirection(0) ? (long)0x887a0004u : DISABLED;
}

long DwmpDxGetWindowSharedSurface(void *hwnd, unsigned long long luid, DWORD reserved,
                                  DWORD flags, void **out, unsigned long long *update)
{
    (void)luid; (void)flags;
    if (reserved || !out || !update) return INVALID;
    *out = 0;
    *update = 0;
    return shared_surface_status(hwnd);
}

long DwmpDxUpdateWindowSharedSurface(void *hwnd, unsigned long long update,
                                     DWORD flags, DWORD reserved, const RECT *dirty)
{
    (void)update; (void)flags; (void)dirty;
    return reserved ? INVALID : shared_surface_status(hwnd);
}
