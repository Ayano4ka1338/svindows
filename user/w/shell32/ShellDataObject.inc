typedef struct {
    USHORT Format;
    void *TargetDevice;
    DWORD Aspect;
    LONG Index;
    DWORD Tymed;
} SHELL_FORMAT;
typedef struct { DWORD Tymed; HANDLE Memory; void *Release; } SHELL_MEDIUM;

typedef struct SHELL_DATA_OBJECT SHELL_DATA_OBJECT;
typedef struct {
    HRESULT (*Query)(SHELL_DATA_OBJECT *, const SHELL_GUID *, void **);
    DWORD (*AddRef)(SHELL_DATA_OBJECT *);
    DWORD (*Release)(SHELL_DATA_OBJECT *);
    HRESULT (*GetData)(SHELL_DATA_OBJECT *, const SHELL_FORMAT *, SHELL_MEDIUM *);
    HRESULT (*GetDataHere)(SHELL_DATA_OBJECT *, const SHELL_FORMAT *, SHELL_MEDIUM *);
    HRESULT (*QueryGetData)(SHELL_DATA_OBJECT *, const SHELL_FORMAT *);
    HRESULT (*GetCanonicalFormatEtc)(SHELL_DATA_OBJECT *, const SHELL_FORMAT *, SHELL_FORMAT *);
    HRESULT (*SetData)(SHELL_DATA_OBJECT *, const SHELL_FORMAT *, SHELL_MEDIUM *, BOOL);
    HRESULT (*EnumFormatEtc)(SHELL_DATA_OBJECT *, DWORD, void **);
    HRESULT (*DAdvise)(SHELL_DATA_OBJECT *, const SHELL_FORMAT *, DWORD, void *, DWORD *);
    HRESULT (*DUnadvise)(SHELL_DATA_OBJECT *, DWORD);
    HRESULT (*EnumDAdvise)(SHELL_DATA_OBJECT *, void **);
} SHELL_DATA_METHODS;
struct SHELL_DATA_OBJECT {
    const SHELL_DATA_METHODS *Methods;
    DWORD References, Size;
    USHORT Format;
    DWORD IdList[];
};

__declspec(dllimport) HANDLE GlobalAlloc(UINT, unsigned long long);
__declspec(dllimport) UINT RegisterClipboardFormatW(const WCHAR *);

static const SHELL_GUID iid_data_object = {0x0000010e,0,0,{0xc0,0,0,0,0,0,0,0x46}};

static DWORD shell_data_addref(SHELL_DATA_OBJECT *object)
{ return __atomic_add_fetch(&object->References, 1, __ATOMIC_RELAXED); }

static DWORD shell_data_release(SHELL_DATA_OBJECT *object)
{
    DWORD count = __atomic_sub_fetch(&object->References, 1, __ATOMIC_ACQ_REL);
    if (!count) CoTaskMemFree(object);
    return count;
}

static HRESULT shell_data_query(SHELL_DATA_OBJECT *object, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!equal_guid(iid, &iid_unknown) && !equal_guid(iid, &iid_data_object))
        return SHELL_E_NOINTERFACE;
    shell_data_addref(object);
    *out = object;
    return S_OK;
}

static HRESULT shell_data_format(SHELL_DATA_OBJECT *object, const SHELL_FORMAT *format)
{
    if (!format) return SHELL_E_POINTER;
    if (format->Format != object->Format) return (HRESULT)0x80040064u;
    if (format->Aspect != 1) return (HRESULT)0x8004006bu;
    if (format->Index != -1) return (HRESULT)0x80040068u;
    if (!(format->Tymed & 1)) return (HRESULT)0x80040069u;
    return S_OK;
}

static HRESULT shell_data_get(SHELL_DATA_OBJECT *object, const SHELL_FORMAT *format,
    SHELL_MEDIUM *medium)
{
    if (!medium) return SHELL_E_POINTER;
    *medium = (SHELL_MEDIUM){0, NULL, NULL};
    HRESULT status = shell_data_format(object, format);
    if (status < 0) return status;
    HANDLE memory = GlobalAlloc(2 /* GMEM_MOVEABLE */, object->Size);
    if (!memory) return (HRESULT)0x8007000eu;
    unsigned char *dst = GlobalLock(memory);
    if (!dst) {
        GlobalFree(memory);
        return E_FAIL;
    }
    const unsigned char *src = (const unsigned char *)object->IdList;
    for (DWORD i = 0; i < object->Size; ++i) dst[i] = src[i];
    GlobalUnlock(memory);
    *medium = (SHELL_MEDIUM){1, memory, NULL};
    return S_OK;
}

static HRESULT shell_data_get_here(SHELL_DATA_OBJECT *object, const SHELL_FORMAT *format,
    SHELL_MEDIUM *medium)
{
    (void)object; (void)format; (void)medium;
    return SHELL_E_NOTIMPL;
}

static HRESULT shell_data_canonical(SHELL_DATA_OBJECT *object, const SHELL_FORMAT *format,
    SHELL_FORMAT *out)
{
    (void)object; (void)format;
    if (!out) return SHELL_E_POINTER;
    out->TargetDevice = NULL;
    return (HRESULT)0x00040130u; /* DATA_S_SAMEFORMATETC */
}

static HRESULT shell_data_set(SHELL_DATA_OBJECT *object, const SHELL_FORMAT *format,
    SHELL_MEDIUM *medium, BOOL release)
{
    (void)object; (void)format; (void)medium; (void)release;
    return SHELL_E_NOTIMPL;
}

static HRESULT shell_data_enum_advice(SHELL_DATA_OBJECT *object, void **out)
{
    (void)object;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    return (HRESULT)0x80040003u;
}

#include "ShellFormatEnum.inc"

static HRESULT shell_data_enum(SHELL_DATA_OBJECT *object, DWORD direction, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (direction != 1) return SHELL_E_NOTIMPL;
    SHELL_FORMAT format = {object->Format, NULL, 1, -1, 1};
    return SHCreateStdEnumFmtEtc(1, &format, (FORMAT_ENUM **)out);
}

static HRESULT shell_data_unadvise(SHELL_DATA_OBJECT *object, DWORD connection)
{
    (void)object; (void)connection;
    return (HRESULT)0x80040003u;
}

static HRESULT shell_data_advise(SHELL_DATA_OBJECT *object, const SHELL_FORMAT *format,
    DWORD flags, void *sink, DWORD *connection)
{
    (void)object; (void)format; (void)flags; (void)sink;
    if (connection) *connection = 0;
    return (HRESULT)0x80040003u;
}

static const SHELL_DATA_METHODS shell_data_methods = {
    shell_data_query, shell_data_addref, shell_data_release, shell_data_get,
    shell_data_get_here, shell_data_format, shell_data_canonical, shell_data_set,
    shell_data_enum, shell_data_advise, shell_data_unadvise, shell_data_enum_advice
};

__declspec(dllexport) HRESULT SHCreateDataObject(const FS_ITEM_ID *parent, UINT count,
    const FS_ITEM_ID *const *children, void *inner, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (inner) return SHELL_E_NOTIMPL;
    if (!iid || (count && !children)) return (HRESULT)0x80070057u;
    if (!equal_guid(iid, &iid_unknown) && !equal_guid(iid, &iid_data_object))
        return SHELL_E_NOINTERFACE;
    FS_ITEM_ID empty = {0};
    if (!parent) parent = &empty;
    unsigned long long size = ((unsigned long long)count + 2) * sizeof(DWORD);
    DWORD parent_size = ILGetSize(parent);
    if (!parent_size) return (HRESULT)0x80070057u;
    size += parent_size;
    for (UINT i = 0; i < count; ++i) {
        DWORD length = ILGetSize(children[i]);
        if (!length) return (HRESULT)0x80070057u;
        size += length;
    }
    if (size > 0xffffffffu) return (HRESULT)0x8007000eu;
    UINT format = RegisterClipboardFormatW(L"Shell IDList Array");
    if (!format) return E_FAIL;
    SHELL_DATA_OBJECT *object = CoTaskMemAlloc(sizeof(*object) + size);
    if (!object) return (HRESULT)0x8007000eu;
    object->Methods = &shell_data_methods;
    object->References = 1;
    object->Size = (DWORD)size;
    object->Format = (USHORT)format;
    object->IdList[0] = count;
    DWORD offset = (count + 2) * sizeof(DWORD);
    unsigned char *bytes = (unsigned char *)object->IdList;
    for (UINT i = 0; i <= count; ++i) {
        const FS_ITEM_ID *item = i ? children[i - 1] : parent;
        DWORD length = i ? ILGetSize(item) : parent_size;
        object->IdList[i + 1] = offset;
        const unsigned char *src = (const unsigned char *)item;
        for (DWORD j = 0; j < length; ++j) bytes[offset++] = src[j];
    }
    *out = object;
    return S_OK;
}
