/* One-dimensional automation arrays of fixed-size scalar values. The
 * descriptor has a hidden VARTYPE DWORD immediately before cDims. */
typedef struct { DWORD count; long lower; } SA_BOUND;
typedef struct {
    unsigned short dimensions, features;
    DWORD size, locks;
    void *data;
    SA_BOUND bound;
} SA_VECTOR;
#define SA_INVALID ((HRESULT)0x80070057u)
#define SA_LOCKED ((HRESULT)0x8002000du)
#define SA_INDEX ((HRESULT)0x8002000bu)
#define SA_NOMEM ((HRESULT)0x8007000eu)

static DWORD sa_size(unsigned short type)
{
    switch (type) {
    case 16: case 17: return 1;
    case 2: case 11: case 18: return 2;
    case 3: case 4: case 10: case 19: case 22: case 23: return 4;
    case 5: case 6: case 7: case 20: case 21: return 8;
    default: return 0;
    }
}

__declspec(dllexport) HRESULT SafeArrayAllocDescriptor(UINT dims, void **out)
{
    if (!out) return SA_INVALID;
    *out = 0;
    if (dims != 1) return SA_INVALID;
    BYTE *block = GlobalAlloc(0x40, 16 + sizeof(SA_VECTOR));
    if (!block) return SA_NOMEM;
    SA_VECTOR *v = (SA_VECTOR *)(block + 16);
    v->dimensions = 1;
    *out = v;
    return 0;
}

__declspec(dllexport) HRESULT SafeArrayAllocData(SA_VECTOR *v)
{
    if (!v || v->dimensions != 1 || !v->size || v->data) return SA_INVALID;
    SIZE_T bytes = (SIZE_T)v->bound.count * v->size;
    v->data = GlobalAlloc(0x40, bytes ? bytes : 1);
    return v->data ? 0 : SA_NOMEM;
}

__declspec(dllexport) HRESULT SafeArrayDestroyDescriptor(SA_VECTOR *v)
{
    if (!v) return 0;
    if (v->locks) return SA_LOCKED;
    if (!(v->features & 1)) GlobalFree((BYTE *)v - 16);
    return 0;
}

__declspec(dllexport) HRESULT SafeArrayDestroyData(SA_VECTOR *v)
{
    if (!v) return 0;
    if (v->locks) return SA_LOCKED;
    if (v->features & 0xf00) return (HRESULT)0x80004001u;
    if (v->data && !(v->features & 7)) GlobalFree(v->data);
    v->data = 0;
    return 0;
}

__declspec(dllexport) HRESULT SafeArrayDestroy(SA_VECTOR *v)
{
    HRESULT hr = SafeArrayDestroyData(v);
    return hr < 0 ? hr : SafeArrayDestroyDescriptor(v);
}

__declspec(dllexport) void *SafeArrayCreateVector(unsigned short type, long lower, UINT count)
{
    SA_VECTOR *v;
    DWORD size = sa_size(type);
    if (!size || SafeArrayAllocDescriptor(1, (void **)&v) < 0) return 0;
    ((DWORD *)v)[-1] = type;
    v->features = 0x80 | 0x10; /* HAVEVARTYPE | FIXEDSIZE */
    v->bound = (SA_BOUND){count, lower};
    v->size = size;
    if (SafeArrayAllocData(v) < 0) { SafeArrayDestroyDescriptor(v); return 0; }
    return v;
}

__declspec(dllexport) void *SafeArrayCreate(unsigned short type, UINT dims, const SA_BOUND *b)
{
    return dims == 1 && b ? SafeArrayCreateVector(type, b->lower, b->count) : 0;
}

__declspec(dllexport) HRESULT SafeArrayLock(SA_VECTOR *v)
{
    if (!v) return SA_INVALID;
    if (__sync_add_and_fetch(&v->locks,1) <= 0xffff) return 0;
    __sync_sub_and_fetch(&v->locks,1);
    return (HRESULT)0x8000ffffu;
}

__declspec(dllexport) HRESULT SafeArrayUnlock(SA_VECTOR *v)
{
    if (!v) return SA_INVALID;
    DWORD n;
    do {
        n = __atomic_load_n(&v->locks,__ATOMIC_ACQUIRE);
        if (!n) return (HRESULT)0x8000ffffu;
    } while (!__sync_bool_compare_and_swap(&v->locks,n,n-1));
    return 0;
}

__declspec(dllexport) HRESULT SafeArrayAccessData(SA_VECTOR *v,void **out)
{
    if (!out) return SA_INVALID;
    HRESULT hr = SafeArrayLock(v);
    *out = hr < 0 ? 0 : v->data;
    return hr;
}
__declspec(dllexport) HRESULT SafeArrayUnaccessData(SA_VECTOR *v) { return SafeArrayUnlock(v); }

__declspec(dllexport) HRESULT SafeArrayPtrOfIndex(SA_VECTOR *v,const long *idx,void **out)
{
    if (!v || !idx || !out || !v->data || v->dimensions != 1) return SA_INVALID;
    DWORD offset = (DWORD)*idx - (DWORD)v->bound.lower;
    if (*idx < v->bound.lower || offset >= v->bound.count) return SA_INDEX;
    *out = (BYTE *)v->data + (SIZE_T)offset * v->size;
    return 0;
}
static HRESULT sa_element(SA_VECTOR *v,const long *idx,BYTE *value,int put)
{
    BYTE *data;
    if (!value || !v || (v->features & 0xf00)) return SA_INVALID;
    HRESULT hr = SafeArrayPtrOfIndex(v,idx,(void **)&data);
    if (hr < 0) return hr;
    for (DWORD i=0;i<v->size;++i) {
        if (put) data[i]=value[i];
        else value[i]=data[i];
    }
    return 0;
}
__declspec(dllexport) HRESULT SafeArrayGetElement(SA_VECTOR *v,const long *idx,void *value)
{ return sa_element(v,idx,value,0); }
__declspec(dllexport) HRESULT SafeArrayPutElement(SA_VECTOR *v,const long *idx,void *value)
{ return sa_element(v,idx,value,1); }
__declspec(dllexport) HRESULT SafeArrayCopy(SA_VECTOR *v,void **out)
{
    if (!out) return SA_INVALID;
    *out = 0;
    if (!v) return 0;
    if (v->dimensions != 1 || !(v->features & 0x80) || !v->data) return SA_INVALID;
    unsigned short type = (unsigned short)((DWORD *)v)[-1];
    if (!v->size || sa_size(type) != v->size) return SA_INVALID;
    SA_VECTOR *copy = SafeArrayCreateVector(type,v->bound.lower,v->bound.count);
    if (!copy) return SA_NOMEM;
    for (SIZE_T i=0;i<(SIZE_T)v->bound.count*v->size;++i)
        ((BYTE *)copy->data)[i]=((BYTE *)v->data)[i];
    *out = copy;
    return 0;
}
__declspec(dllexport) HRESULT SafeArrayRedim(SA_VECTOR *v,const SA_BOUND *bound)
{ (void)v; (void)bound; return (HRESULT)0x80004001u; }
__declspec(dllexport) UINT SafeArrayGetDim(SA_VECTOR *v) { return v ? v->dimensions : 0; }
__declspec(dllexport) UINT SafeArrayGetElemsize(SA_VECTOR *v) { return v ? v->size : 0; }
__declspec(dllexport) HRESULT SafeArrayGetLBound(SA_VECTOR *v,UINT dim,long *bound)
{
    if (!v || !bound) return SA_INVALID;
    if (dim != 1 || v->dimensions != 1) return SA_INDEX;
    *bound = v->bound.lower;
    return 0;
}
__declspec(dllexport) HRESULT SafeArrayGetUBound(SA_VECTOR *v,UINT dim,long *bound)
{
    HRESULT hr = SafeArrayGetLBound(v,dim,bound);
    if (hr >= 0) *bound = (long)((DWORD)*bound + v->bound.count - 1);
    return hr;
}
