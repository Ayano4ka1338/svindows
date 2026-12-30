/* Windows 7 D3DKMT keyed mutex ABI. */
typedef struct { DWORD share, local; } KMT_OPEN_MUTEX;
typedef struct { UINT64 initial; KMT_OPEN_MUTEX handles; } KMT_CREATE_MUTEX;
typedef struct { DWORD local; UINT64 key; const INT64 *timeout; UINT64 fence; } KMT_ACQUIRE_MUTEX;
typedef struct { DWORD local; UINT64 key, fence; } KMT_RELEASE_MUTEX;
_Static_assert(sizeof(KMT_CREATE_MUTEX)==16 && sizeof(KMT_ACQUIRE_MUTEX)==32 &&
               sizeof(KMT_RELEASE_MUTEX)==24, "Win7 keyed mutex ABI");
__declspec(dllimport) LONG SvNtGdiKeyedMutex(DWORD,DWORD,UINT64,UINT64,const INT64 *);

GDI32_API LONG D3DKMTCreateKeyedMutex(KMT_CREATE_MUTEX *r)
{
    return r ? SvNtGdiKeyedMutex(0,0,r->initial,(UINT64)&r->handles,NULL) : KMT_INVALID;
}
GDI32_API LONG D3DKMTOpenKeyedMutex(KMT_OPEN_MUTEX *r)
{
    return r ? SvNtGdiKeyedMutex(1,r->share,0,(UINT64)r,NULL) : KMT_INVALID;
}
GDI32_API LONG D3DKMTDestroyKeyedMutex(const DWORD *local)
{
    return local ? SvNtGdiKeyedMutex(2,*local,0,0,NULL) : KMT_INVALID;
}
GDI32_API LONG D3DKMTAcquireKeyedMutex(KMT_ACQUIRE_MUTEX *r)
{
    return r ? SvNtGdiKeyedMutex(3,r->local,r->key,(UINT64)&r->fence,r->timeout) : KMT_INVALID;
}
GDI32_API LONG D3DKMTReleaseKeyedMutex(const KMT_RELEASE_MUTEX *r)
{
    return r ? SvNtGdiKeyedMutex(4,r->local,r->key,r->fence,NULL) : KMT_INVALID;
}
