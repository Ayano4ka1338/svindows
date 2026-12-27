/* Svindows has a classic, non-composited desktop. Keep DWM's private
 * ordinal space separate from USER32, even when effects are unavailable. */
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
    *out = 0;
    return 0;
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

long DwmGetWindowAttribute(void *window, DWORD id, void *value, DWORD size)
{
    if (!IsWindow(window)) return BAD_WINDOW;
    if (!value) return INVALID;
    if (id == 1 && size == sizeof(int)) return DwmIsCompositionEnabled(value);
    if (id == 9 && size == sizeof(RECT)) return GetWindowRect(window, value) ? 0 : BAD_WINDOW;
    return DISABLED;
}
long DwmSetWindowAttribute(void *window, DWORD id, const void *value, DWORD size)
{
    if (!id || !value || !size) return INVALID;
    return IsWindow(window) ? DISABLED : BAD_WINDOW;
}
long DwmExtendFrameIntoClientArea(void *window, const RECT *margins)
{
    if (!margins) return INVALID;
    return IsWindow(window) ? DISABLED : BAD_WINDOW;
}
long DwmEnableBlurBehindWindow(void *window, const void *blur)
{
    if (!blur) return INVALID;
    return IsWindow(window) ? DISABLED : BAD_WINDOW;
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
