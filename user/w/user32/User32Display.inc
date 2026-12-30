#include "SvDisplay.h"

USER32_API LONG GetDisplayConfigBufferSizes(DWORD flags, DWORD *paths, DWORD *modes)
{
    if (!paths || !modes) return 87;
    *paths = 0;
    if (flags != 1 && flags != 2 && flags != 4) return 87;
    if (GetSystemMetrics(SM_CXSCREEN) <= 0 || GetSystemMetrics(SM_CYSCREEN) <= 0)
        return 50;
    *paths = 1;
    *modes = 2;
    return 0;
}

USER32_API LONG QueryDisplayConfig(DWORD flags, DWORD *paths, SV_PATH *path,
                                    DWORD *modes, SV_MODE *mode, DWORD *topology)
{
    if (!paths || !modes || !path || !mode || !*paths || !*modes ||
        ((flags == 4) != (topology != NULL))) return 87;
    DWORD np, nm;
    LONG error = GetDisplayConfigBufferSizes(flags, &np, &nm);
    if (error) return error;
    if (*paths < np || *modes < nm) return 122;
    SV_DEVMODEW current;
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsW(NULL, (DWORD)-1, &current)) return 50;
    DWORD width = current.dmPelsWidth, height = current.dmPelsHeight;
    /* The virtual monitor scans the active area without blanking. */
    SV_RATE refresh = {60,1};
    *path = (SV_PATH){
        {SV_DISPLAY_ADAPTER,0,0,1},
        {SV_DISPLAY_ADAPTER,0,1,0x80000000u,1,1,refresh,1,1,1}, 1
    };
    mode[0] = (SV_MODE){1,0,SV_DISPLAY_ADAPTER,.source={width,height,4,0,0}};
    mode[1] = (SV_MODE){2,0,SV_DISPLAY_ADAPTER,.target={
        (UINT64)width*height*60, {height*60,1}, refresh, {width,height}, {width,height}, 0,1
    }};
    if (topology) *topology = 1;
    *paths = np;
    *modes = nm;
    return 0;
}

/* Resolve the same adapter and endpoint identifiers as QueryDisplayConfig.
 * The only mode of the boot framebuffer is also its preferred mode. */
USER32_API LONG DisplayConfigGetDeviceInfo(SV_DISPLAY_PACKET *packet)
{
    if (!packet || packet->size < sizeof(*packet)) return 87;
    if (packet->adapter.low != SV_DISPLAY_ADAPTER.low ||
        packet->adapter.high != SV_DISPLAY_ADAPTER.high ||
        (packet->type != 4 && packet->id != 0)) return 87;
    switch (packet->type) {
    case 1: {
        SV_SOURCE_NAME *source = (SV_SOURCE_NAME *)packet;
        if (packet->size < sizeof(*source)) return 87;
        display_copy(source->name, SV_DISPLAY_NAME);
        return 0;
    }
    case 2: {
        SV_TARGET_NAME *target = (SV_TARGET_NAME *)packet;
        if (packet->size < sizeof(*target)) return 87;
        target->flags = 0; /* No EDID on the virtual monitor. */
        target->manufacturer = target->product = target->connector = 0;
        target->technology = 0x80000000u;
        display_copy(target->friendly, L"" SV_MONITOR_DESCRIPTION);
        display_copy(target->path, SV_MONITOR_INTERFACE);
        return 0;
    }
    case 3: {
        SV_PREFERRED_MODE *preferred = (SV_PREFERRED_MODE *)packet;
        if (packet->size < sizeof(*preferred)) return 87;
        SV_PATH path;
        SV_MODE modes[2];
        DWORD np = 1, nm = 2;
        LONG status = QueryDisplayConfig(2, &np, &path, &nm, modes, NULL);
        if (status) return status;
        preferred->signal = modes[path.target.mode].target;
        preferred->width = preferred->signal.active.width;
        preferred->height = preferred->signal.active.height;
        return 0;
    }
    case 4: {
        SV_ADAPTER_NAME *adapter = (SV_ADAPTER_NAME *)packet;
        if (packet->size < sizeof(*adapter)) return 87;
        display_copy(adapter->path, SV_DISPLAY_INTERFACE);
        return 0;
    }
    default: return 50;
    }
}

typedef struct {
    DWORD cb;
    char name[32], description[128];
    DWORD state;
    char id[128], key[128];
} SV_DISPLAY_DEVICEA;

USER32_API BOOL EnumDisplayDevicesA(const char *device, DWORD index,
                                   SV_DISPLAY_DEVICEA *out, DWORD flags)
{
    WCHAR name[32];
    if (!out || out->cb < 4) return FALSE;
    if (device) {
        UINT i = 0;
        while (i < 31 && device[i]) { name[i] = (BYTE)device[i]; ++i; }
        if (device[i]) return FALSE;
        name[i] = 0;
    }
    SV_DISPLAY_DEVICEW wide;
    wide.cb = sizeof(wide);
    if (!EnumDisplayDevicesW(device ? name : NULL,index,&wide,flags)) return FALSE;
#define COPY_DISPLAY_FIELD(dst,src) do { \
    if (out->cb >= __builtin_offsetof(SV_DISPLAY_DEVICEA,dst) + sizeof(out->dst)) \
        for (UINT i = 0; i < sizeof(out->dst); ++i) \
            if (!(out->dst[i] = (char)wide.src[i])) break; \
} while (0)
    COPY_DISPLAY_FIELD(name,DeviceName);
    COPY_DISPLAY_FIELD(description,DeviceString);
    COPY_DISPLAY_FIELD(id,DeviceID);
    COPY_DISPLAY_FIELD(key,DeviceKey);
#undef COPY_DISPLAY_FIELD
    if (out->cb >= __builtin_offsetof(SV_DISPLAY_DEVICEA,id)) out->state = wide.StateFlags;
    return TRUE;
}

USER32_API BOOL SetWindowRgnEx(HWND hwnd, HRGN region, DWORD flags)
{
    if (flags & ~1u) { SetLastError(87); return FALSE; }
    return SetWindowRgn(hwnd,region,(flags & 1) != 0);
}

USER32_API BOOL GetWindowMinimizeRect(HWND hwnd, RECT *rect)
{
    if (!rect || !IsWindow(hwnd)) return FALSE;
    if (SvNtUserComposition(hwnd,5,(UINT_PTR)rect,0)) return TRUE;
    RECT window;
    if (!GetWindowRect(hwnd,&window)) return FALSE;
    LONG x = window.left + (window.right - window.left) / 2;
    LONG y = GetSystemMetrics(SM_CYSCREEN) - 1;
    *rect = (RECT){x,y,x+1,y+1};
    return TRUE;
}

USER32_API LONG ChangeDisplaySettingsExW(const WCHAR *name, const SV_DEVMODEW *mode,
                                         HWND hwnd, DWORD flags, void *params)
{
    if (hwnd || params) return -5;
    if (flags & ~0xd000003fu) return -4;
    SV_DEVMODEW current;
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsW(name, (DWORD)-1, &current)) return -2;
    if (!mode) return 0;
    if (mode->dmSize < __builtin_offsetof(SV_DEVMODEW, trailing)) return -5;
    DWORD fields = mode->dmFields;
    if (((fields & 0x20) && (mode->dmPosition.x || mode->dmPosition.y)) ||
        ((fields & 0x80) && mode->dmDisplayOrientation) ||
        ((fields & 0x40000) && mode->dmBitsPerPel != current.dmBitsPerPel) ||
        ((fields & 0x80000) && mode->dmPelsWidth != current.dmPelsWidth) ||
        ((fields & 0x100000) && mode->dmPelsHeight != current.dmPelsHeight) ||
        ((fields & 0x200000) && mode->dmDisplayFlags) ||
        ((fields & 0x400000) && mode->dmDisplayFrequency > 1 &&
         mode->dmDisplayFrequency != current.dmDisplayFrequency)) return -2;
    return 0;
}

USER32_API LONG ChangeDisplaySettingsA(const BYTE *mode, DWORD flags)
{
    if (!mode) return ChangeDisplaySettingsExW(NULL,NULL,NULL,flags,NULL);
    SV_DEVMODEW wide;
    if (*(const WORD *)(mode + 36) < 124) return -5;
    /* Both fixed-length names are 32 bytes shorter in DEVMODEA. */
    for (UINT i = 64; i < 102; ++i) ((BYTE *)&wide)[i] = mode[i-32];
    for (UINT i = 166; i < 188; ++i) ((BYTE *)&wide)[i] = mode[i-64];
    wide.dmSize = sizeof(wide);
    return ChangeDisplaySettingsExW(NULL,&wide,NULL,flags,NULL);
}

/* No DX shared allocation can be bound on a display-only adapter. */
static BOOL sfm_lookup_chain(const UINT64 *id)
{
    SetLastError(!id ? 87 : !SvNtUserRedirection(4) ? 5 : 6);
    return FALSE;
}
USER32_API BOOL SfmDxOpenSwapChain(const UINT64 *id, DWORD *count, void *buffers, UINT64 *token)
{ (void)count; (void)buffers; (void)token; return sfm_lookup_chain(id); }
USER32_API BOOL SfmDxReleaseSwapChain(const UINT64 *id, DWORD flags)
{ (void)flags; return sfm_lookup_chain(id); }
USER32_API BOOL SfmDxSetSwapChainBindingStatus(const UINT64 *id, DWORD status)
{ (void)status; return sfm_lookup_chain(id); }
USER32_API BOOL SfmDxQuerySwapChainBindingStatus(const UINT64 *id, BOOL *bound, void *info)
{ (void)bound; (void)info; return sfm_lookup_chain(id); }
USER32_API BOOL SfmDxSetSwapChainStats(const UINT64 *id, const void *stats)
{ (void)stats; return sfm_lookup_chain(id); }
USER32_API BOOL SfmDxReportPendingBindingsToDwm(void)
{
    if (!SvNtUserRedirection(4)) { SetLastError(5); return FALSE; }
    return SvNtUserRedirection(3) != 0;
}
