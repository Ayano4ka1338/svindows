#ifndef SV_DISPLAY_H
#define SV_DISPLAY_H
#include "../../../kernel/include/abi/DisplayIdentity.h"

/* The boot framebuffer is the only display adapter and cannot be hotplugged.
 * Keep the same session-local identifier across processes and APIs. */
typedef struct { DWORD low, high; } SV_DISPLAY_LUID;
#define SV_DISPLAY_ADAPTER ((SV_DISPLAY_LUID){1, 0})
#define SV_DISPLAY_KMT_TYPE 0x6u /* DisplaySupported | SoftwareDevice */
#define SV_DISPLAY_NAME L"\\\\.\\DISPLAY1"
typedef struct { DWORD numerator, denominator; } SV_RATE;
typedef struct { DWORD width, height; } SV_EXTENT;
typedef struct {
    SV_DISPLAY_LUID adapter;
    DWORD id, mode, flags;
} SV_SOURCE_PATH;
typedef struct {
    SV_DISPLAY_LUID adapter;
    DWORD id, mode, technology, rotation, scaling;
    SV_RATE refresh;
    DWORD scanline, available, flags;
} SV_TARGET_PATH;
typedef struct { SV_SOURCE_PATH source; SV_TARGET_PATH target; DWORD flags; } SV_PATH;
#define SV_MONITOR_INTERFACE L"\\\\?\\DISPLAY#Default_Monitor#0000#{E6F07B5F-EE97-4A90-B076-33F57BF4EAA7}"
typedef struct {
    unsigned long long pixel_rate;
    SV_RATE horizontal, vertical;
    SV_EXTENT active, total;
    DWORD standard, scanline;
} SV_SIGNAL;
typedef struct { DWORD type, size; SV_DISPLAY_LUID adapter; DWORD id; } SV_DISPLAY_PACKET;
typedef struct { SV_DISPLAY_PACKET header; WCHAR name[32]; } SV_SOURCE_NAME;
typedef struct {
    SV_DISPLAY_PACKET header;
    DWORD flags, technology;
    unsigned short manufacturer, product;
    DWORD connector;
    WCHAR friendly[64], path[128];
} SV_TARGET_NAME;
typedef struct { SV_DISPLAY_PACKET header; DWORD width, height; SV_SIGNAL signal; } SV_PREFERRED_MODE;
typedef struct { SV_DISPLAY_PACKET header; WCHAR path[128]; } SV_ADAPTER_NAME;
_Static_assert(sizeof(SV_SOURCE_NAME)==84 && sizeof(SV_TARGET_NAME)==420 &&
               sizeof(SV_PREFERRED_MODE)==80 && sizeof(SV_ADAPTER_NAME)==276, "DisplayConfig ABI");
typedef struct {
    DWORD type, id;
    SV_DISPLAY_LUID adapter;
    union {
        struct { DWORD width, height, format; LONG x, y; } source;
        SV_SIGNAL target;
    };
} SV_MODE;
typedef struct { DWORD handle; SV_DISPLAY_LUID adapter; DWORD source; } SV_OPEN_ADAPTER;
typedef struct { WCHAR name[32]; SV_OPEN_ADAPTER result; } SV_OPEN_DISPLAY;
#define SV_DISPLAY_INTERFACE L"\\\\?\\ROOT#DISPLAY#0000#{1CA05180-A699-450A-9A0C-DE4FBE3DDD89}"
typedef struct { const WCHAR *name; DWORD handle; SV_DISPLAY_LUID adapter; } SV_OPEN_DEVICE;
_Static_assert(__builtin_offsetof(SV_OPEN_DEVICE,adapter) == 12, "KMT device name ABI");
typedef struct { HDC dc; SV_OPEN_ADAPTER result; } SV_OPEN_DC;
typedef struct { SV_DISPLAY_LUID adapter; DWORD handle; } SV_OPEN_LUID;
typedef struct {
    union { DWORD adapter; void *adapter_ptr; };
    DWORD flags, device;
    void *commands;
    DWORD command_bytes;
    void *allocations;
    DWORD allocation_count;
    void *patches;
    DWORD patch_count;
} SV_CREATE_DEVICE;
_Static_assert(sizeof(SV_CREATE_DEVICE)==64 && __builtin_offsetof(SV_CREATE_DEVICE,device)==12,
               "KMT device ABI");
typedef struct { DWORD device; const DWORD *types, *sources; DWORD count; } SV_SOURCE_OWNER;
typedef struct { DWORD handle, type; void *data; DWORD size; } SV_ADAPTER_QUERY;
_Static_assert(sizeof(SV_PATH) == 72 && sizeof(SV_MODE) == 64, "Windows 7 display paths");
_Static_assert(sizeof(SV_OPEN_DISPLAY) == 80 && sizeof(SV_OPEN_DC) == 24, "KMT adapter ABI");

/* Windows 7 x64 D3DKMT structures. The v2 descriptors align their
 * fence unions on an eight-byte boundary. */
typedef struct {
    DWORD device, node, affinity, flags;
    void *private_data;
    DWORD private_size, client, context;
    void *commands;
    DWORD command_bytes;
    void *allocations;
    DWORD allocation_count;
    void *patches;
    DWORD patch_count;
} SV_CREATE_CONTEXT;
typedef struct { DWORD context; int priority; } SV_CONTEXT_PRIORITY;
typedef struct { DWORD device, type, data[16], object; } SV_CREATE_SYNC;
typedef struct {
    DWORD device;
    struct {
        DWORD type, flags;
        union {
            DWORD data[16];
            unsigned long long fence;
            HANDLE event;
        };
        DWORD shared;
    } info;
    DWORD object;
} SV_CREATE_SYNC2;
typedef struct { DWORD context, count, objects[32]; } SV_WAIT_SYNC;
typedef struct { SV_WAIT_SYNC list; unsigned long long fence[8]; } SV_WAIT_SYNC2;
typedef struct { SV_WAIT_SYNC list; DWORD flags; } SV_SIGNAL_SYNC;
typedef struct {
    SV_SIGNAL_SYNC signal;
    DWORD broadcast_count, broadcast[64];
    unsigned long long fence[8];
} SV_SIGNAL_SYNC2;
_Static_assert(sizeof(SV_CREATE_CONTEXT)==88 && __builtin_offsetof(SV_CREATE_CONTEXT,context)==32,
               "KMT context ABI");
_Static_assert(__builtin_offsetof(SV_CREATE_SYNC,object)==72 &&
               __builtin_offsetof(SV_CREATE_SYNC2,object)==88, "KMT sync ABI");
_Static_assert(__builtin_offsetof(SV_WAIT_SYNC2,fence)==136 &&
               __builtin_offsetof(SV_SIGNAL_SYNC2,fence)==400, "KMT fence ABI");

/* Win7 D3DKMT and D3DDDI descriptors, including native x64 padding. */
typedef struct {
    DWORD allocation;
    void *memory, *driver;
    DWORD driver_bytes, source, flags;
} SV_ALLOCATION_INFO;
typedef struct {
    SV_ALLOCATION_INFO base;
    unsigned long long gpu_address, reserved[6];
} SV_ALLOCATION_INFO2;
typedef struct {
    DWORD device, resource, share;
    const void *runtime;
    DWORD runtime_bytes;
    const void *driver;
    DWORD driver_bytes, count;
    union { SV_ALLOCATION_INFO *info; SV_ALLOCATION_INFO2 *info2; };
    DWORD flags;
    HANDLE runtime_resource;
} SV_CREATE_ALLOCATION;
typedef struct {
    DWORD device, resource;
    const DWORD *handles;
    DWORD count;
} SV_ALLOCATION_LIST;
typedef struct { SV_ALLOCATION_LIST list; DWORD *values; } SV_ALLOCATION_VALUES;
typedef struct {
    DWORD device, allocation, driver, count;
    const DWORD *pages;
    void *data;
    DWORD flags;
    unsigned long long gpu_address;
} SV_LOCK_ALLOCATION;
typedef struct { DWORD device, count; const DWORD *handles; } SV_UNLOCK_ALLOCATION;
typedef struct { DWORD handle, flags; } SV_RENDER_ALLOCATION;
typedef struct { DWORD index, slot, driver, offset, patch, split; } SV_RENDER_PATCH;
typedef struct {
    DWORD context, offset, length, allocation_count, patch_count;
    void *commands;
    DWORD command_bytes;
    SV_RENDER_ALLOCATION *allocations;
    DWORD allocation_capacity;
    SV_RENDER_PATCH *patches;
    DWORD patch_capacity, flags;
    unsigned long long history;
    DWORD broadcast_count, broadcast[64], queued;
    unsigned long long gpu_address;
    void *driver;
    DWORD driver_bytes;
} SV_RENDER;
_Static_assert(sizeof(SV_ALLOCATION_INFO)==40 && sizeof(SV_ALLOCATION_INFO2)==96 &&
               sizeof(SV_CREATE_ALLOCATION)==72, "Win7 allocation ABI");
_Static_assert(sizeof(SV_LOCK_ALLOCATION)==48 && sizeof(SV_UNLOCK_ALLOCATION)==16 &&
               __builtin_offsetof(SV_ALLOCATION_VALUES,values)==24, "Win7 lock and list ABI");
_Static_assert(__builtin_offsetof(SV_RENDER,flags)==68 &&
               __builtin_offsetof(SV_RENDER,queued)==340, "Win7 render ABI");
#endif
