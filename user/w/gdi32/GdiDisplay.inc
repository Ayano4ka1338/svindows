#include "SvDisplay.h"

/* Process-local KMT handles. The event belongs to the open adapter and
 * signals DX presents only. A GDI paint does not enqueue a DX token. */
__declspec(dllimport) LONG NtCreateEvent(HANDLE *, DWORD, void *, DWORD, BOOL);
__declspec(dllimport) LONG NtClose(HANDLE);
__declspec(dllimport) LONG NtDuplicateObject(HANDLE, HANDLE, HANDLE, HANDLE *, DWORD, DWORD, DWORD);

#define KMT_INVALID ((LONG)0xc000000d)
#define KMT_BAD_HANDLE ((LONG)0xc0000008)
#define KMT_UNSUPPORTED ((LONG)0xc00000bb)
typedef struct { DWORD id; HANDLE ready; } SV_KMT_ADAPTER;
static SV_KMT_ADAPTER adapters[32];
static DWORD adapter_generation;
static volatile DWORD adapter_lock;

static void lock_adapters(void)
{
    while (__atomic_exchange_n(&adapter_lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
}
static void unlock_adapters(void)
{ __atomic_store_n(&adapter_lock, 0, __ATOMIC_RELEASE); }

static BOOL valid_adapter(DWORD id)
{
    lock_adapters();
    BOOL valid = id && adapters[id & 31].id == id;
    unlock_adapters();
    return valid;
}

static LONG open_display_adapter(SV_OPEN_ADAPTER *result)
{
    HANDLE event;
    LONG status = NtCreateEvent(&event, 0x1f0003, NULL, 0, FALSE);
    if (status < 0) return status;
    lock_adapters();
    for (DWORD i = 0; i < 32; ++i) {
        if (adapters[i].id) continue;
        DWORD id;
        do { id = ((++adapter_generation << 5) & 0x7fffffffu) | i; } while (!id);
        adapters[i] = (SV_KMT_ADAPTER){id,event};
        unlock_adapters();
        *result = (SV_OPEN_ADAPTER){id, SV_DISPLAY_ADAPTER, 0};
        return 0;
    }
    unlock_adapters();
    NtClose(event);
    return (LONG)0xc000009a;
}

/* KMT devices are handles for display operations. Creating one does not
 * allocate a command queue, a 3D context, or a render target. */
#define KMT_DEFAULT_PRESENT_LIMIT 3u
typedef struct { DWORD id, adapter; BOOL shared; DWORD present_limit; } SV_KMT_DEVICE;
static SV_KMT_DEVICE devices[64];
static DWORD device_generation;

static SV_KMT_DEVICE *lookup_device_locked(DWORD id)
{
    SV_KMT_DEVICE *slot = &devices[id & 63];
    return id && slot->id == id ? slot : NULL;
}

GDI32_API LONG D3DKMTOpenAdapterFromLuid(SV_OPEN_LUID *desc)
{
    if (!desc || desc->adapter.low != SV_DISPLAY_ADAPTER.low ||
        desc->adapter.high != SV_DISPLAY_ADAPTER.high) return KMT_INVALID;
    SV_OPEN_ADAPTER opened;
    LONG status = open_display_adapter(&opened);
    if (!status) desc->handle = opened.handle;
    return status;
}

GDI32_API LONG D3DKMTCreateDevice(SV_CREATE_DEVICE *desc)
{
    if (!desc || desc->flags & ~7u) return KMT_INVALID;
    if (desc->flags & 5u) return KMT_UNSUPPORTED;
    DWORD adapter = desc->adapter;
    lock_adapters();
    if (!adapter || adapters[adapter & 31].id != adapter) {
        unlock_adapters();
        return KMT_INVALID;
    }
    for (DWORD i=0;i<64;i++) {
        if (devices[i].id) continue;
        DWORD id = 0x80000000u | ((++device_generation << 6) & 0x1fffffffu) | i;
        devices[i] = (SV_KMT_DEVICE){id,adapter,FALSE,KMT_DEFAULT_PRESENT_LIMIT};
        unlock_adapters();
        desc->device = id;
        desc->commands = desc->allocations = desc->patches = NULL;
        desc->command_bytes = desc->allocation_count = desc->patch_count = 0;
        return 0;
    }
    unlock_adapters();
    return (LONG)0xc000009a;
}

#include "GdiAllocation.inc"
#include "GdiContext.inc"
#include "GdiKeyedMutex.inc"
#include "GdiPresent.inc"

GDI32_API LONG D3DKMTDestroyDevice(const DWORD *handle)
{
    if (!handle) return KMT_INVALID;
    DWORD id = *handle;
    lock_adapters();
    SV_KMT_DEVICE *device = lookup_device_locked(id);
    if (device) {
        free_device_queues_locked(id);
        free_device_allocations_locked(id);
        *device = (SV_KMT_DEVICE){0};
    }
    unlock_adapters();
    return device ? 0 : KMT_INVALID;
}

/* The limit belongs to the device, even when no presents are pending.
 * The Win7 ABI uses just the first DWORD of the queued-limit union. */
typedef struct { DWORD device, type, limit; } SV_QUEUED_LIMIT;
GDI32_API LONG D3DKMTSetQueuedLimit(SV_QUEUED_LIMIT *request)
{
    if (!request || (request->type != 1 && request->type != 2)) return KMT_INVALID;
    DWORD id = request->device, type = request->type;
    DWORD limit = type == 1 ? request->limit : 0;
    lock_adapters();
    SV_KMT_DEVICE *device = lookup_device_locked(id);
    if (!device) {
        unlock_adapters();
        return KMT_BAD_HANDLE;
    }
    if (type == 1) device->present_limit = limit ? limit : KMT_DEFAULT_PRESENT_LIMIT;
    else limit = device->present_limit;
    unlock_adapters();
    if (type == 2) request->limit = limit;
    return 0;
}

static LONG device_status(DWORD id, DWORD adapter)
{
    lock_adapters();
    SV_KMT_DEVICE *device = lookup_device_locked(id);
    BOOL valid = device && (!adapter || adapter == device->adapter);
    unlock_adapters();
    return valid ? 0 : KMT_BAD_HANDLE;
}

static BOOL same_display_name(const WCHAR *name, const WCHAR *display)
{
    if (!name) return FALSE;
    for (UINT i = 0;; ++i) {
        WCHAR c = name[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c != display[i]) return FALSE;
        if (!c) return TRUE;
    }
}

static BOOL primary_display_name(const WCHAR *name)
{
    return same_display_name(name,SV_DISPLAY_NAME);
}

GDI32_API LONG D3DKMTOpenAdapterFromDeviceName(SV_OPEN_DEVICE *desc)
{
    if (!desc || !desc->name) return KMT_INVALID;
    if (!same_display_name(desc->name,SV_DISPLAY_INTERFACE) &&
        !primary_display_name(desc->name)) return (LONG)0xc000000e;
    SV_OPEN_ADAPTER opened;
    LONG status = open_display_adapter(&opened);
    if (!status) {
        desc->handle = opened.handle;
        desc->adapter = opened.adapter;
    }
    return status;
}

GDI32_API HDC CreateICW(const WCHAR *driver, const WCHAR *device,
                        const WCHAR *output, const void *mode)
{
    if (device && *device && !primary_display_name(device) && !display_driver(device))
        return NULL;
    if (primary_display_name(driver) || (!driver && primary_display_name(device)))
        driver = L"DISPLAY";
    return CreateDCW(driver, device, output, mode);
}

GDI32_API LONG D3DKMTOpenAdapterFromGdiDisplayName(SV_OPEN_DISPLAY *desc)
{
    if (!desc || !primary_display_name(desc->name)) return KMT_INVALID;
    return open_display_adapter(&desc->result);
}

GDI32_API LONG D3DKMTOpenAdapterFromHdc(SV_OPEN_DC *desc)
{
    if (!desc || GetDeviceCaps(desc->dc, 2) != 1) return KMT_INVALID;
    return open_display_adapter(&desc->result);
}

GDI32_API LONG D3DKMTCloseAdapter(const DWORD *handle)
{
    if (!handle || !*handle) return KMT_INVALID;
    DWORD id = *handle;
    lock_adapters();
    SV_KMT_ADAPTER *slot = &adapters[id & 31];
    if (slot->id != id) { unlock_adapters(); return KMT_BAD_HANDLE; }
    HANDLE event = slot->ready;
    *slot = (SV_KMT_ADAPTER){0};
    unlock_adapters();
    return NtClose(event);
}

GDI32_API LONG D3DKMTGetPresentQueueEvent(DWORD id, HANDLE *event)
{
    if (!event) return KMT_INVALID;
    lock_adapters();
    SV_KMT_ADAPTER *slot = &adapters[id & 31];
    LONG status = id && slot->id == id ?
        NtDuplicateObject((HANDLE)-1, slot->ready, (HANDLE)-1, event, 0x100000, 0, 0) :
        KMT_BAD_HANDLE;
    unlock_adapters();
    return status;
}

typedef struct {
    DWORD id, capacity, written;
    void *tokens;
    DWORD count;
} SV_PRESENT_HISTORY;

GDI32_API LONG D3DKMTGetPresentHistory(SV_PRESENT_HISTORY *history)
{
    if (!history || (history->capacity && !history->tokens)) return KMT_INVALID;
    if (!valid_adapter(history->id)) return KMT_BAD_HANDLE;
    /* This display-only backend has no GPU presentation engine. */
    history->written = history->count = 0;
    return 0;
}

typedef struct {
    DWORD width, height, format, hz;
    SV_RATE refresh;
    DWORD scanline, rotation, scaling, flags[2];
} SV_KMT_MODE;
_Static_assert(sizeof(SV_KMT_MODE) == 44, "Win7 D3DKMT_DISPLAYMODE");
typedef struct { DWORD adapter, source; SV_KMT_MODE *modes; DWORD count; } SV_KMT_MODES;

static LONG framebuffer_mode(SV_KMT_MODE *mode)
{
    HDC dc = CreateICW(L"DISPLAY",NULL,NULL,NULL);
    if (!dc) return (LONG)0xc000009a;
    DWORD width = GetDeviceCaps(dc,8), height = GetDeviceCaps(dc,10);
    DeleteDC(dc);
    if (!width || !height) return (LONG)0xc000000e;
    *mode = (SV_KMT_MODE){width,height,22,60,{60,1},1,1,1,{0,0}};
    return 0;
}

GDI32_API LONG D3DKMTQueryAdapterInfo(SV_ADAPTER_QUERY *query)
{
    if (!query || !query->data) return KMT_INVALID;
    if (!valid_adapter(query->handle)) return KMT_BAD_HANDLE;
    switch (query->type) {
    case 1: /* KMTQAITYPE_UMDRIVERNAME */
    case 2: /* KMTQAITYPE_UMOPENGLINFO */
    case 13: /* KMTQAITYPE_DRIVERVERSION */
        return KMT_UNSUPPORTED;
    case 3: /* KMTQAITYPE_GETSEGMENTSIZE, no GPU memory segments */
        if (query->size < 3 * sizeof(UINT64)) return KMT_INVALID;
        for (int i = 0; i < 3; ++i) ((UINT64 *)query->data)[i] = 0;
        return 0;
    case 8: { /* KMTQAITYPE_ADAPTERREGISTRYINFO: four MAX_PATH strings */
        static const WCHAR *const fields[] = {L"" SV_FRAMEBUFFER_DESCRIPTION,L"Integrated",
                                              L"Software display",L""};
        if (query->size < 4 * 260 * sizeof(WCHAR)) return KMT_INVALID;
        for (unsigned i=0;i<4;i++) {
            WCHAR *field = (WCHAR *)query->data + 260*i;
            unsigned n=0;
            do { field[n] = fields[i][n]; } while (fields[i][n++]);
        }
        return 0;
    }
    case 9: { /* KMTQAITYPE_CURRENTDISPLAYMODE */
        typedef struct { DWORD source; SV_KMT_MODE mode; } CURRENT_MODE;
        CURRENT_MODE *current = query->data;
        if (query->size < sizeof(*current) || current->source) return KMT_INVALID;
        return framebuffer_mode(&current->mode);
    }
    case 11: /* KMTQAITYPE_CHECKDRIVERUPDATESTATUS */
    case 15: /* KMTQAITYPE_ADAPTERTYPE */
        if (query->size < sizeof(DWORD)) return KMT_INVALID;
        *(DWORD *)query->data = query->type == 15 ? SV_DISPLAY_KMT_TYPE : 0u;
        return 0;
    default: return KMT_UNSUPPORTED;
    }
}

/* One immutable adapter and one display mode for the lifetime of this boot. */
DWORD DrvQueryAdapterPopulationUniqueness(void) { return SV_DISPLAY_ADAPTER.low; }
GDI32_API DWORD GdiEntry13(void)
{
    HDC dc = CreateICW(L"DISPLAY", NULL, NULL, NULL);
    if (!dc) return 0;
    DWORD mode = ((DWORD)GetDeviceCaps(dc, 8) << 16) | (DWORD)GetDeviceCaps(dc, 10);
    DeleteDC(dc);
    return mode;
}

__declspec(dllimport) void RtlSetLastWin32Error(DWORD);

BOOL DwmHLsurfSetUpdatedId(HANDLE surface, DWORD *id)
{ return SvNtGdiRedirectedSurface(surface, 2, 0, id) != 0; }

BOOL DwmGetSurfaceData(HANDLE surface, DWORD *data)
{ return SvNtGdiRedirectedSurface(surface, 3, 0, data) != 0; }

BOOL DwmHLSurfSetSignalOnDirty(HANDLE surface, HANDLE event, UINT64 cookie, DWORD enabled)
{
    if (event) { RtlSetLastWin32Error(50); return FALSE; }
    return SvNtGdiRedirectedSurface(surface, 5, enabled, (DWORD *)cookie) != 0;
}

BOOL DwmGetRedirectionStyle(HANDLE surface, DWORD *style)
{ return SvNtGdiRedirectedSurface(surface, 6, 0, style) != 0; }

BOOL DwmGetNotificationTokens(DWORD bytes, DWORD *count, void *tokens)
{
    if (!count || (bytes && !tokens)) { RtlSetLastWin32Error(87); return FALSE; }
    *count = 0;
    if (SvNtGdiRedirectedSurface(tokens, 9, bytes, count)) return TRUE;
    RtlSetLastWin32Error(*count > bytes / 32 ? 122 : 5);
    return FALSE;
}

__declspec(dllimport) UINT64 SvNtGdiRendering(HDC, DWORD);
GDI32_API BOOL BeginGdiRendering(HDC dc, BOOL discard)
{
    /* Retaining the old contents is legal when the caller can discard them. */
    (void)discard;
    return SvNtGdiRendering(dc,1) != 0;
}

GDI32_API BOOL EndGdiRendering(HDC dc, BOOL sync, DWORD *changed)
{
    (void)sync; /* Software presents complete synchronously. */
    UINT64 result = SvNtGdiRendering(dc,0);
    if (result && changed) *changed = result == 2;
    return result != 0;
}

typedef struct {
    DWORD adapter, source, width, height, format;
    void *methods;
    DWORD count;
} SV_MULTISAMPLE_LIST;
_Static_assert(sizeof(SV_MULTISAMPLE_LIST) == 40 &&
               __builtin_offsetof(SV_MULTISAMPLE_LIST, count) == 32, "KMT multisample ABI");

GDI32_API LONG D3DKMTGetMultisampleMethodList(SV_MULTISAMPLE_LIST *list)
{
    if (!list || list->source || !list->width || !list->height || !list->format)
        return KMT_INVALID;
    if (!valid_adapter(list->adapter)) return KMT_BAD_HANDLE;
    /* The display surface is single-sampled. There are no MSAA modes
     * to copy for either a size query or a caller-supplied array. */
    list->count = 0;
    return 0;
}

GDI32_API LONG D3DKMTGetDisplayModeList(SV_KMT_MODES *list)
{
    if (!list || list->source) return KMT_INVALID;
    if (!valid_adapter(list->adapter)) return KMT_BAD_HANDLE;
    if (list->modes && !list->count) { list->count = 1; return (LONG)0xc0000023; }
    if (list->modes) {
        LONG status = framebuffer_mode(list->modes);
        if (status) return status;
    }
    list->count = 1;
    return 0;
}

typedef struct {
    void *memory;
    DWORD format, width, height, pitch;
    HDC device;
    void *palette;
    HDC dc;
    HBITMAP bitmap;
} SV_MEMORY_DC;
typedef struct { HDC dc; HBITMAP bitmap; } SV_MEMORY_PAIR;

GDI32_API LONG D3DKMTCreateDCFromMemory(SV_MEMORY_DC *desc)
{
    if (!desc || !desc->memory || !desc->width || !desc->height ||
        desc->width > 4096 || desc->height > 2160 || desc->pitch & 3 ||
        (UINT64)desc->pitch * desc->height > 0xffffffffu ||
        (desc->device && !GetDeviceCaps(desc->device,2))) return KMT_INVALID;
    if (desc->format != 21 && desc->format != 22) return KMT_UNSUPPORTED;
    if (desc->pitch < 4 * desc->width) return KMT_INVALID;
    HDC dc = CreateCompatibleDC(desc->device);
    if (!dc) return (LONG)0xc000009a;
    HBITMAP bitmap = CreateCompatibleBitmap(desc->device,desc->width,desc->height);
    BITMAP_DIMENSIONS *entry = bitmap ? bitmap_dimensions(bitmap) : NULL;
    if (!entry) goto fail;
    entry->Bits = desc->memory;
    entry->BorrowedBits = TRUE;
    entry->DibSection = TRUE;
    entry->DibTopDown = TRUE;
    entry->DibBitsPixel = 32;
    entry->DibStride = desc->pitch;
    entry->DibImageSize = desc->pitch * desc->height;
    if (desc->pitch != desc->width * 4) {
        /* Only the packed transfer buffer belongs to GDI. */
        void *base = NULL;
        UINT64 bytes = (UINT64)desc->width * desc->height * 4;
        if (NtAllocateVirtualMemory((HANDLE)-1,&base,0,&bytes,0x3000,4) < 0) goto fail;
        entry->RgbBits = base;
    }
    if (!SelectObject(dc,bitmap) || selected_dib(dc) != entry) goto fail;
    sv_flush_dib(dc);
    desc->dc = dc;
    desc->bitmap = bitmap;
    return 0;
fail:
    DeleteDC(dc);
    if (bitmap) DeleteObject(bitmap);
    return (LONG)0xc000009a;
}

GDI32_API LONG D3DKMTDestroyDCFromMemory(const SV_MEMORY_PAIR *desc)
{
    if (!desc) return KMT_INVALID;
    BITMAP_DIMENSIONS *entry = selected_dib(desc->dc);
    if (!entry || !entry->BorrowedBits || entry->Handle != desc->bitmap) return KMT_BAD_HANDLE;
    if (!DeleteDC(desc->dc) || !DeleteObject(desc->bitmap)) return KMT_BAD_HANDLE;
    return 0;
}

typedef struct { DWORD adapter, source; } SV_KMT_SOURCE;
typedef struct { DWORD adapter, device, source; } SV_KMT_VBLANK;

/* The boot framebuffer has one permanently attached, always-on monitor.
 * The shared framebuffer does not support exclusive display modes. */
GDI32_API LONG D3DKMTCheckMonitorPowerState(const SV_KMT_SOURCE *desc)
{
    if (!desc || desc->source) return KMT_INVALID;
    return valid_adapter(desc->adapter) ? 0 : KMT_BAD_HANDLE;
}
GDI32_API LONG D3DKMTCheckVidPnExclusiveOwnership(const SV_KMT_SOURCE *desc)
{
    if (!desc) return KMT_INVALID;
    if (!valid_adapter(desc->adapter)) return KMT_BAD_HANDLE;
    return desc->source ? (LONG)0xc01e0304 : 0;
}

/* Model the configured 60 Hz refresh on the system tick timeline. Derive
 * the deadline from the clock, so waits from different processes agree. */
__declspec(dllimport) LONG NtDelayExecution(BOOL, const long long *);
static UINT64 display_clock_ms(void)
{
    const volatile DWORD *tick = (const volatile DWORD *)0x7ffe0320;
    DWORD high, low;
    do { high = tick[1]; low = tick[0]; } while (high != tick[2]);
    UINT64 ticks = ((UINT64)high << 32) | low;
    DWORD scale = *(const volatile DWORD *)0x7ffe0004;
    return ticks * (scale >> 24) + ((ticks * (scale & 0xffffff)) >> 24);
}

GDI32_API LONG D3DKMTWaitForVerticalBlankEvent(const SV_KMT_VBLANK *desc)
{
    if (!desc || desc->source) return KMT_INVALID;
    if (!valid_adapter(desc->adapter) || (desc->device && device_status(desc->device,desc->adapter)))
        return KMT_BAD_HANDLE;
    UINT64 now = display_clock_ms();
    UINT64 deadline = ((now * 60 / 1000 + 1) * 1000 + 59) / 60;
    do {
        long long interval = -(long long)(deadline - now) * 10000;
        LONG status = NtDelayExecution(FALSE,&interval);
        if (status) return status;
        now = display_clock_ms();
    } while (now < deadline);
    return 0;
}

typedef struct { DWORD device, type, execution; } SV_DEVICE_STATE;
GDI32_API LONG D3DKMTGetDeviceState(SV_DEVICE_STATE *desc)
{
    if (!desc) return KMT_INVALID;
    if (device_status(desc->device,0)) return KMT_BAD_HANDLE;
    if (desc->type != 1) return KMT_UNSUPPORTED;
    desc->execution = 1; /* D3DKMT_DEVICEEXECUTION_ACTIVE */
    return 0;
}

GDI32_API LONG D3DKMTSetVidPnSourceOwner(const SV_SOURCE_OWNER *desc)
{
    if (!desc || desc->count > 1 || (desc->count &&
        (!desc->types || !desc->sources || desc->sources[0]))) return KMT_INVALID;
    DWORD type = desc->count ? desc->types[0] : 0;
    if (type > 4) return KMT_INVALID;
    if (type > 1) return KMT_UNSUPPORTED;
    DWORD id = desc->device;
    lock_adapters();
    SV_KMT_DEVICE *device = lookup_device_locked(id);
    if (device) device->shared = type == 1;
    unlock_adapters();
    return device ? 0 : KMT_BAD_HANDLE;
}

/* Mode switches require a primary allocation and hardware gamma control
 * requires a programmable output. Neither is exposed by the boot display. */
static LONG unsupported_device_operation(const DWORD *device)
{
    if (!device) return KMT_INVALID;
    return device_status(*device,0) ? KMT_BAD_HANDLE : KMT_UNSUPPORTED;
}
GDI32_API LONG D3DKMTSetDisplayMode(const DWORD *device)
{ return unsupported_device_operation(device); }
GDI32_API LONG D3DKMTSetGammaRamp(const DWORD *device)
{ return unsupported_device_operation(device); }

/* A gamma ramp is a device capability. Do not silently accept a ramp
 * on the boot framebuffer, which has no programmable output LUT. */
GDI32_API BOOL SetDeviceGammaRamp(HDC dc, const void *ramp)
{
    if (GetObjectType(dc) != 3) { RtlSetLastWin32Error(6); return FALSE; }
    if (!ramp) { RtlSetLastWin32Error(87); return FALSE; }
    RtlSetLastWin32Error(50); /* ERROR_NOT_SUPPORTED */
    return FALSE;
}

typedef struct { DWORD resource, pid; } SV_RESOURCE_ACCESS;
GDI32_API LONG D3DKMTCheckSharedResourceAccess(const SV_RESOURCE_ACCESS *request)
{
    if (!request || !request->pid || !request->resource) return KMT_INVALID;
    return KMT_BAD_HANDLE;
}
