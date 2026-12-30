/* Read-only enumeration of the boot display adapter. A device set owns
 * its interface tokens until SetupDiDestroyDeviceInfoList. */
typedef unsigned int DWORD;
typedef int LONG;
typedef unsigned short WCHAR;
typedef void *HDC, *HANDLE;
typedef unsigned long long ULONG_PTR;
#include "SvDisplay.h"
#define API __declspec(dllexport)
__declspec(dllimport) void SetLastError(DWORD);
typedef struct { DWORD a; WCHAR b,c; unsigned char d[8]; } GUID;
typedef struct { DWORD size; GUID guid; DWORD flags; ULONG_PTR token; } INTERFACE;
typedef struct { DWORD size; GUID guid; DWORD instance; ULONG_PTR token; } DEVICE;
typedef struct { DWORD size; WCHAR path[1]; } DETAIL;
static const GUID display = {0x1ca05180,0xa699,0x450a,{0x9a,0x0c,0xde,0x4f,0xbe,0x3d,0xdd,0x89}};
static const GUID display_class = {0x4d36e968,0xe325,0x11ce,{0xbf,0xc1,8,0,0x2b,0xe1,3,0x18}};
static ULONG_PTR slots[64], generation;
static int fail(DWORD error) { SetLastError(error); return 0; }
static int same_guid(const GUID *a,const GUID *b)
{
    if (!a || !b) return 0;
    for (unsigned i=0;i<sizeof(*a);++i)
        if (((const unsigned char *)a)[i] != ((const unsigned char *)b)[i]) return 0;
    return 1;
}
static int valid(HANDLE set)
{
    ULONG_PTR id = (ULONG_PTR)set;
    return id && __atomic_load_n(&slots[id & 63],__ATOMIC_ACQUIRE) == id;
}
API HANDLE SetupDiGetClassDevsW(const GUID *guid, const WCHAR *enumerator,
                                HANDLE parent, DWORD flags)
{
    (void)parent;
    if (!(flags & 16) || (flags & ~0x1fu) || (!guid && !(flags & 4))) {
        SetLastError(87);
        return (HANDLE)-1;
    }
    int match = ((flags & 4) || same_guid(guid,&display)) && (!enumerator || !*enumerator);
    ULONG_PTR serial = __atomic_add_fetch(&generation,1,__ATOMIC_RELAXED);
    for (unsigned i=0;i<64;i++) {
        ULONG_PTR id = (serial << 7) | (match << 6) | i, empty = 0;
        if (__atomic_compare_exchange_n(&slots[i],&empty,id,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED))
            return (HANDLE)id;
    }
    SetLastError(8);
    return (HANDLE)-1;
}
API int SetupDiDestroyDeviceInfoList(HANDLE set)
{
    ULONG_PTR id = (ULONG_PTR)set;
    if (!id || !__atomic_compare_exchange_n(&slots[id & 63],&id,0,0,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))
        return fail(6);
    return 1;
}
API int SetupDiEnumDeviceInterfaces(HANDLE set, const DEVICE *device, const GUID *guid,
                                     DWORD index, INTERFACE *out)
{
    if (!valid(set)) return fail(6);
    if (!guid || !out || out->size != sizeof(*out) ||
        (device && (device->size != sizeof(*device) || device->token != (ULONG_PTR)set)))
        return fail(87);
    if (index || !((ULONG_PTR)set & 64) || !same_guid(guid,&display)) return fail(259);
    *out = (INTERFACE){sizeof(*out),display,1,(ULONG_PTR)set};
    return 1;
}
API int SetupDiGetDeviceInterfaceDetailW(HANDLE set, const INTERFACE *iface,
                                         DETAIL *out, DWORD capacity, DWORD *required, DEVICE *device)
{
    static const WCHAR path[] = SV_DISPLAY_INTERFACE;
    DWORD size = __builtin_offsetof(DETAIL,path) + sizeof(path);
    if (!valid(set)) return fail(6);
    if (!iface || iface->size != sizeof(*iface) || iface->token != (ULONG_PTR)set ||
        !same_guid(&iface->guid,&display) || !((ULONG_PTR)set & 64) ||
        (device && device->size != sizeof(*device)) || (!out && capacity)) return fail(87);
    if (required) *required = size;
    if (device) *device = (DEVICE){sizeof(*device),display_class,1,(ULONG_PTR)set};
    if (!out || capacity < size) return fail(122);
    if (out->size != 8) return fail(1784);
    WCHAR *dst = (WCHAR *)&out->path[0];
    for (unsigned i=0;i<sizeof(path)/sizeof(*path);++i) dst[i] = path[i];
    return 1;
}

typedef struct { GUID format; DWORD pid; } PROPERTY_KEY;
API int SetupDiGetDevicePropertyW(HANDLE set, const DEVICE *device, const PROPERTY_KEY *key,
                                   DWORD *type, void *buffer, DWORD size, DWORD *required, DWORD flags)
{
    static const GUID properties = {0xa45c254e,0xdf1c,0x4efd,{0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0}};
    static const WCHAR description[] = L"" SV_FRAMEBUFFER_DESCRIPTION;
    static const WCHAR hardware[] = L"ROOT\\DISPLAY\0";
    static const WCHAR class_name[] = L"Display";
    static const WCHAR manufacturer[] = L"Svindows";
    if (!valid(set)) return fail(6);
    if (!device || device->size != sizeof(*device) || device->token != (ULONG_PTR)set ||
        !key || !type || flags || (!buffer && size)) return fail(87);
    if (!same_guid(&key->format,&properties)) return fail(1168);
    const void *value;
    DWORD length, kind = 18; /* DEVPROP_TYPE_STRING */
    switch (key->pid) {
    case 2: value=description; length=sizeof(description); break;
    case 3: value=hardware; length=sizeof(hardware); kind=0x2012; break;
    case 9: value=class_name; length=sizeof(class_name); break;
    case 10: value=&display_class; length=sizeof(display_class); kind=13; break;
    case 13: value=manufacturer; length=sizeof(manufacturer); break;
    default: return fail(1168);
    }
    *type = kind;
    if (required) *required = length;
    if (!buffer || size < length) return fail(122);
    for (DWORD i=0;i<length;++i) ((unsigned char *)buffer)[i] = ((const unsigned char *)value)[i];
    return 1;
}
