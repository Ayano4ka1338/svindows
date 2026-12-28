#include <stddef.h>
#include <stdint.h>

typedef uint16_t USHORT;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef int32_t HRESULT;
typedef int BOOL;
typedef const uint16_t *PCWSTR;
typedef uint16_t *PWSTR;

typedef struct {
    USHORT vt, r1, r2, r3;
    union { int64_t i64; uint64_t u64; void *ptr; struct { ULONG count; void *data; } vec; } value;
} PROPVARIANT;

extern void *GetProcessHeap(void);
extern void *HeapAlloc(void *, ULONG, size_t);
extern BOOL HeapFree(void *, ULONG, void *);
extern HRESULT PropVariantCopy(PROPVARIANT *, const PROPVARIANT *);

#define VT_EMPTY 0
#define VT_I2 2
#define VT_I4 3
#define VT_UI1 17
#define VT_UI2 18
#define VT_UI4 19
#define VT_I8 20
#define VT_UI8 21
#define VT_BOOL 11
#define VT_LPWSTR 31
#define VT_VECTOR 0x1000
#define VT_ARRAY 0x2000
#define S_OK ((HRESULT)0)
#define E_INVALIDARG ((HRESULT)0x80070057u)
#define DISP_E_TYPEMISMATCH ((HRESULT)0x80020005u)

static void pv_init(PROPVARIANT *pv, USHORT vt)
{
    if (!pv) return;
    for (size_t i = 0; i < sizeof(*pv); ++i) ((uint8_t *)pv)[i] = 0;
    pv->vt = vt;
}

static int pv_i64(const PROPVARIANT *pv, int64_t *out)
{
    if (!pv || !out) return 0;
    switch (pv->vt) {
    case VT_I2: *out = (int16_t)pv->value.i64; return 1;
    case VT_I4: *out = (int32_t)pv->value.i64; return 1;
    case VT_UI1: *out = (uint8_t)pv->value.u64; return 1;
    case VT_UI2: *out = (uint16_t)pv->value.u64; return 1;
    case VT_UI4: *out = (uint32_t)pv->value.u64; return 1;
    case VT_I8: *out = pv->value.i64; return 1;
    case VT_UI8: *out = (int64_t)pv->value.u64; return 1;
    case VT_BOOL: *out = (int16_t)pv->value.i64 ? -1 : 0; return 1;
    default: return 0;
    }
}

__declspec(dllexport) HRESULT PropVariantToInt32(const PROPVARIANT *pv, LONG *out)
{
    int64_t value;
    if (!out) return E_INVALIDARG;
    if (!pv_i64(pv, &value) || value < INT32_MIN || value > INT32_MAX)
        return DISP_E_TYPEMISMATCH;
    *out = (LONG)value;
    return S_OK;
}

__declspec(dllexport) HRESULT PropVariantToUInt32(const PROPVARIANT *pv, ULONG *out)
{
    int64_t value;
    if (!out) return E_INVALIDARG;
    if (!pv_i64(pv, &value) || value < 0 || (uint64_t)value > UINT32_MAX)
        return DISP_E_TYPEMISMATCH;
    *out = (ULONG)value;
    return S_OK;
}

__declspec(dllexport) ULONG PropVariantToUInt32WithDefault(const PROPVARIANT *pv,
                                                           ULONG fallback)
{
    ULONG value;
    return PropVariantToUInt32(pv, &value) == S_OK ? value : fallback;
}

__declspec(dllexport) LONG PropVariantToInt32WithDefault(const PROPVARIANT *pv,
                                                          LONG fallback)
{
    LONG value;
    return PropVariantToInt32(pv, &value) == S_OK ? value : fallback;
}

__declspec(dllexport) HRESULT PropVariantToBoolean(const PROPVARIANT *pv, BOOL *out)
{
    int64_t value;
    if (!out) return E_INVALIDARG;
    if (!pv_i64(pv, &value)) return DISP_E_TYPEMISMATCH;
    *out = value != 0;
    return S_OK;
}

__declspec(dllexport) HRESULT PropVariantToString(const PROPVARIANT *pv,
                                                  PWSTR buffer, ULONG capacity)
{
    if (!pv || !buffer || !capacity) return E_INVALIDARG;
    if (pv->vt != VT_LPWSTR || !pv->value.ptr) { buffer[0] = 0; return DISP_E_TYPEMISMATCH; }
    PCWSTR source = (PCWSTR)pv->value.ptr;
    ULONG i = 0;
    while (i + 1 < capacity && source[i]) { buffer[i] = source[i]; ++i; }
    buffer[i] = 0;
    return source[i] ? (HRESULT)0x8007007au : S_OK;
}

__declspec(dllexport) PCWSTR PropVariantToStringWithDefault(const PROPVARIANT *pv,
                                                            PCWSTR fallback)
{
    return pv && pv->vt == VT_LPWSTR && pv->value.ptr ? (PCWSTR)pv->value.ptr : fallback;
}

typedef struct {
    USHORT dimensions, features;
    ULONG element_size, locks;
    void *data;
    struct { ULONG count; LONG lower_bound; } bounds[];
} PV_SAFE_ARRAY;

__declspec(dllexport) ULONG PropVariantGetElementCount(const PROPVARIANT *pv)
{
    if (!pv || pv->vt == VT_EMPTY) return 0;
    if (pv->vt & VT_VECTOR) return pv->value.vec.count;
    if (!(pv->vt & VT_ARRAY)) return 1;
    const PV_SAFE_ARRAY *array = pv->value.ptr;
    if (!array || !array->dimensions) return 0;
    ULONG count = 1;
    for (USHORT i = 0; i < array->dimensions; ++i) {
        ULONG length = array->bounds[i].count;
        if (!length || count > UINT32_MAX / length) return 0;
        count *= length;
    }
    return count;
}

__declspec(dllexport) HRESULT PropVariantGetUInt32Elem(const PROPVARIANT *pv,
                                                       ULONG index, ULONG *out)
{
    if (!pv || !out) return E_INVALIDARG;
    if (pv->vt == (VT_VECTOR | VT_UI4)) {
        if (index >= pv->value.vec.count || !pv->value.vec.data) return E_INVALIDARG;
        *out = ((ULONG *)pv->value.vec.data)[index];
        return S_OK;
    }
    if (index) return E_INVALIDARG;
    return PropVariantToUInt32(pv, out);
}

static PWSTR pv_dup_string(PCWSTR source)
{
    if (!source) return 0;
    size_t n = 0;
    while (source[n]) ++n;
    PWSTR copy = HeapAlloc(GetProcessHeap(), 0, (n + 1) * sizeof(uint16_t));
    if (!copy) return 0;
    for (size_t i = 0; i <= n; ++i) copy[i] = source[i];
    return copy;
}

__declspec(dllexport) HRESULT InitPropVariantFromUInt32Vector(const ULONG *values,
                                                              ULONG count,
                                                              PROPVARIANT *out)
{
    if (!out) return E_INVALIDARG;
    pv_init(out, VT_VECTOR | VT_UI4);
    out->value.vec.count = count;
    if (!count) return S_OK;
    ULONG *copy = HeapAlloc(GetProcessHeap(), 0, (size_t)count * sizeof(ULONG));
    if (!copy) { pv_init(out, VT_EMPTY); return (HRESULT)0x8007000eu; }
    if (values) for (ULONG i = 0; i < count; ++i) copy[i] = values[i];
    else for (ULONG i = 0; i < count; ++i) copy[i] = 0;
    out->value.vec.data = copy;
    return S_OK;
}

__declspec(dllexport) HRESULT InitPropVariantFromStringVector(PCWSTR *values,
                                                              ULONG count,
                                                              PROPVARIANT *out)
{
    if (!out) return E_INVALIDARG;
    pv_init(out, VT_VECTOR | VT_LPWSTR);
    out->value.vec.count = count;
    if (!count) return S_OK;
    PWSTR *copy = HeapAlloc(GetProcessHeap(), 0, (size_t)count * sizeof(PWSTR));
    if (!copy) { pv_init(out, VT_EMPTY); return (HRESULT)0x8007000eu; }
    for (ULONG i = 0; i < count; ++i) copy[i] = 0;
    for (ULONG i = 0; i < count; ++i) {
        copy[i] = pv_dup_string(values ? values[i] : 0);
        if (values && values[i] && !copy[i]) {
            for (ULONG j = 0; j < i; ++j) HeapFree(GetProcessHeap(), 0, copy[j]);
            HeapFree(GetProcessHeap(), 0, copy);
            pv_init(out, VT_EMPTY);
            return (HRESULT)0x8007000eu;
        }
    }
    out->value.vec.data = copy;
    return S_OK;
}

__declspec(dllexport) HRESULT InitPropVariantFromPropVariantVectorElem(
    const PROPVARIANT *source, ULONG index, PROPVARIANT *out)
{
    if (!source || !out) return E_INVALIDARG;
    if (!(source->vt & VT_VECTOR)) {
        if (index) return E_INVALIDARG;
        return PropVariantCopy(out, source);
    }
    USHORT base = source->vt & ~VT_VECTOR;
    if (index >= source->value.vec.count) return E_INVALIDARG;
    if (base == VT_UI4) {
        pv_init(out, VT_UI4);
        out->value.u64 = ((ULONG *)source->value.vec.data)[index];
        return S_OK;
    }
    if (base == VT_LPWSTR) {
        PWSTR *items = source->value.vec.data;
        pv_init(out, VT_LPWSTR);
        out->value.ptr = pv_dup_string(items[index]);
        return items[index] && !out->value.ptr ? (HRESULT)0x8007000eu : S_OK;
    }
    return DISP_E_TYPEMISMATCH;
}

extern HRESULT PropVariantClear(PROPVARIANT *);
extern void *CoTaskMemAlloc(size_t);
#define VT_BSTR 8
#define E_OUTOFMEMORY ((HRESULT)0x8007000eu)

HRESULT PropVariantToInt64(const PROPVARIANT *pv, int64_t *out)
{
    if (!pv || !out) return E_INVALIDARG;
    if (pv->vt == VT_UI8 && pv->value.u64 > INT64_MAX) return (HRESULT)0x8002000au;
    return pv_i64(pv, out) ? S_OK : DISP_E_TYPEMISMATCH;
}

HRESULT PropVariantToUInt64(const PROPVARIANT *pv, uint64_t *out)
{
    if (!pv || !out) return E_INVALIDARG;
    if (pv->vt == VT_UI8) { *out = pv->value.u64; return S_OK; }
    int64_t value;
    if (!pv_i64(pv, &value)) return DISP_E_TYPEMISMATCH;
    if (value < 0) return (HRESULT)0x8002000au;
    *out = (uint64_t)value;
    return S_OK;
}

BOOL VariantToBooleanWithDefault(const PROPVARIANT *pv, BOOL fallback)
{
    BOOL value;
    return PropVariantToBoolean(pv, &value) == S_OK ? value : fallback;
}

LONG VariantToInt32WithDefault(const PROPVARIANT *pv, LONG fallback)
{ return PropVariantToInt32WithDefault(pv, fallback); }

PCWSTR VariantToStringWithDefault(const PROPVARIANT *pv, PCWSTR fallback)
{ return pv && pv->vt == VT_BSTR && pv->value.ptr ? pv->value.ptr : fallback; }

HRESULT PropVariantToStringAlloc(const PROPVARIANT *pv, PWSTR *out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!pv) return E_INVALIDARG;
    uint16_t number[24];
    PCWSTR source;
    if (pv->vt == VT_BSTR || pv->vt == VT_LPWSTR) source = pv->value.ptr;
    else if (pv->vt == VT_EMPTY) source = NULL;
    else if (pv->vt == VT_BOOL) source = (PCWSTR)((int16_t)pv->value.i64 ? L"True" : L"False");
    else {
        int64_t value;
        if (!pv_i64(pv, &value)) return DISP_E_TYPEMISMATCH;
        int negative = pv->vt != VT_UI8 && value < 0;
        uint64_t magnitude = negative ? 0 - (uint64_t)value : (uint64_t)value;
        unsigned n = 23;
        number[n] = 0;
        do { number[--n] = '0' + magnitude % 10; magnitude /= 10; } while (magnitude);
        if (negative) number[--n] = '-';
        source = number + n;
    }
    size_t length = 0;
    while (source && source[length]) ++length;
    PWSTR copy = CoTaskMemAlloc((length + 1) * sizeof(*copy));
    if (!copy) return E_OUTOFMEMORY;
    for (size_t i = 0; i < length; ++i) copy[i] = source[i];
    copy[length] = 0;
    *out = copy;
    return S_OK;
}

HRESULT VariantToStringAlloc(const PROPVARIANT *pv, PWSTR *out)
{ return PropVariantToStringAlloc(pv, out); }

#include "PropertyStore.inc"

__declspec(dllimport) void *SafeArrayCreateVector(USHORT, LONG, ULONG);
__declspec(dllimport) HRESULT SafeArrayAccessData(void *, void **);
__declspec(dllimport) HRESULT SafeArrayUnaccessData(void *);
__declspec(dllimport) HRESULT SafeArrayDestroy(void *);
__declspec(dllimport) HRESULT SafeArrayGetLBound(void *, ULONG, LONG *);
__declspec(dllimport) HRESULT SafeArrayGetUBound(void *, ULONG, LONG *);
__declspec(dllimport) ULONG SafeArrayGetElemsize(void *);

/* Automation uses a SAFEARRAY, property stores use a counted byte vector. */
HRESULT InitVariantFromBuffer(const void *src, ULONG bytes, PROPVARIANT *out)
{
    if (!out || (!src && bytes)) return E_INVALIDARG;
    pv_init(out, VT_EMPTY);
    void *array = SafeArrayCreateVector(VT_UI1, 0, bytes);
    if (!array) return (HRESULT)0x8007000eu;
    void *dst;
    HRESULT hr = SafeArrayAccessData(array, &dst);
    if (hr < 0) { SafeArrayDestroy(array); return hr; }
    for (ULONG i=0;i<bytes;++i) ((uint8_t *)dst)[i]=((const uint8_t *)src)[i];
    SafeArrayUnaccessData(array);
    out->vt = VT_ARRAY | VT_UI1;
    out->value.ptr = array;
    return S_OK;
}

HRESULT VariantToBuffer(const PROPVARIANT *value, void *dst, ULONG bytes)
{
    if (!value || (!dst && bytes)) return E_INVALIDARG;
    if (value->vt != (VT_ARRAY | VT_UI1)) return DISP_E_TYPEMISMATCH;
    LONG lower, upper;
    void *array = value->value.ptr, *src;
    if (SafeArrayGetElemsize(array) != 1 || SafeArrayGetLBound(array,1,&lower) < 0 ||
        SafeArrayGetUBound(array,1,&upper) < 0 || (int64_t)upper-lower+1 < bytes)
        return E_INVALIDARG;
    HRESULT hr = SafeArrayAccessData(array,&src);
    if (hr < 0) return hr;
    for (ULONG i=0;i<bytes;++i) ((uint8_t *)dst)[i]=((const uint8_t *)src)[i];
    return SafeArrayUnaccessData(array);
}

HRESULT InitPropVariantFromBuffer(const void *src, ULONG bytes, PROPVARIANT *out)
{
    if (!out || (!src && bytes)) return E_INVALIDARG;
    pv_init(out, VT_EMPTY);
    uint8_t *copy = CoTaskMemAlloc(bytes ? bytes : 1);
    if (!copy) return (HRESULT)0x8007000eu;
    for (ULONG i=0;i<bytes;++i) copy[i]=((const uint8_t *)src)[i];
    out->vt = VT_VECTOR | VT_UI1;
    out->value.vec.count = bytes;
    out->value.vec.data = copy;
    return S_OK;
}

HRESULT PropVariantToBuffer(const PROPVARIANT *value, void *dst, ULONG bytes)
{
    if (!value || (!dst && bytes)) return E_INVALIDARG;
    if (value->vt != (VT_VECTOR | VT_UI1) && value->vt != 65 /* VT_BLOB */)
        return DISP_E_TYPEMISMATCH;
    if (value->value.vec.count < bytes || (!value->value.vec.data && bytes)) return E_INVALIDARG;
    for (ULONG i=0;i<bytes;++i) ((uint8_t *)dst)[i]=((uint8_t *)value->value.vec.data)[i];
    return S_OK;
}
