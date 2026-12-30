/* System-memory allocations. pSystemMem belongs to the caller.
 * A driver-specific surface description is required for GPU memory. */
__declspec(dllimport) LONG NtQueryVirtualMemory(HANDLE,const void *,DWORD,void *,UINT64,UINT64 *);
#define KMT_NO_MEMORY ((LONG)0xc000009a)
#define KMT_BUSY ((LONG)0x80000011)
#define KMT_ALLOCATION_COUNT 256u
typedef struct {
    DWORD id, device, resource, priority, locks;
    void *memory;
    HANDLE lease;
    BOOL mapped;
} KMT_ALLOCATION;
typedef struct { HANDLE lease, section; DWORD share, bytes; } KMT_SHARE;
__declspec(dllimport) LONG SvNtGdiShareSection(DWORD,UINT64,void *,DWORD,KMT_SHARE *);
__declspec(dllimport) LONG NtMapViewOfSection(HANDLE,HANDLE,void **,UINT64,UINT64,INT64 *,UINT64 *,DWORD,DWORD,DWORD);
__declspec(dllimport) LONG NtUnmapViewOfSection(HANDLE,void *);

static void release_allocation_locked(KMT_ALLOCATION *a)
{
    if (a->mapped) NtUnmapViewOfSection((HANDLE)-1,a->memory);
    if (a->lease) NtClose(a->lease);
    *a = (KMT_ALLOCATION){0};
}
static KMT_ALLOCATION kmt_allocations[KMT_ALLOCATION_COUNT];
static DWORD allocation_serial, resource_serial;

static BOOL system_memory_available(const void *ptr)
{
    struct {
        void *base, *allocation;
        DWORD initial, partition;
        UINT64 bytes;
        DWORD state, protect, type, reserved;
    } info;
    return ptr && !((UINT64)ptr & 4095) &&
        NtQueryVirtualMemory((HANDLE)-1,ptr,0,&info,sizeof(info),NULL) >= 0 &&
        info.state == 0x1000 && !(info.protect & 0x100) && (info.protect & 0x44);
}

static KMT_ALLOCATION *allocation_locked(DWORD device, DWORD id)
{
    KMT_ALLOCATION *a = &kmt_allocations[id & (KMT_ALLOCATION_COUNT-1)];
    return id && a->id == id && a->device == device ? a : NULL;
}

static void free_device_allocations_locked(DWORD device)
{
    for (unsigned i=0; i<KMT_ALLOCATION_COUNT; ++i)
        if (kmt_allocations[i].device == device) release_allocation_locked(&kmt_allocations[i]);
}

static LONG create_allocations(SV_CREATE_ALLOCATION *r, BOOL v2)
{
    if (!r || !r->count || !r->info || (r->runtime_bytes && !r->runtime) ||
        (r->driver_bytes && !r->driver) || (r->flags & (8u|32u)) ||
        ((r->flags & 2) && !(r->flags & 1))) return KMT_INVALID;
    BOOL share = r->flags == 7; /* CreateResource | CreateShared | NonSecure */
    if ((share ? r->count != 1 : (r->flags & ~1u)) || r->driver_bytes || r->resource) return KMT_UNSUPPORTED;
    DWORD count = r->count, device = r->device;
    if (count > KMT_ALLOCATION_COUNT) return KMT_NO_MEMORY;
    void *memory[KMT_ALLOCATION_COUNT];
    for (DWORD i=0; i<count; ++i) {
        SV_ALLOCATION_INFO *info = v2 ? &r->info2[i].base : &r->info[i];
        if (info->flags || info->driver_bytes || !info->memory) return KMT_UNSUPPORTED;
        memory[i] = info->memory;
        if (!system_memory_available(memory[i])) return KMT_INVALID;
    }
    lock_adapters();
    if (!lookup_device_locked(device)) {
        unlock_adapters();
        return KMT_BAD_HANDLE;
    }
    DWORD free_count = 0;
    for (unsigned i=0; i<KMT_ALLOCATION_COUNT; ++i) free_count += !kmt_allocations[i].id;
    if (free_count < count) {
        unlock_adapters();
        return KMT_NO_MEMORY;
    }
    KMT_SHARE shared = {0};
    if (share) {
        LONG status = SvNtGdiShareSection(0,(UINT64)memory[0],(void *)r->runtime,
                                           r->runtime_bytes,&shared);
        if (status < 0) { unlock_adapters(); return status; }
    }
    /* No handles are published until the whole batch can be committed. */
    DWORD resource = r->flags & 1 ? 0xf0000000u | (++resource_serial & 0xfffffffu) : 0;
    for (DWORD i=0, slot=0; i<count; ++i,++slot) {
        while (kmt_allocations[slot].id) ++slot;
        DWORD id = 0xe0000000u | ((++allocation_serial << 8) & 0xfffff00u) | slot;
        kmt_allocations[slot] = (KMT_ALLOCATION){id,device,resource,0x78000000u,0,memory[i],shared.lease,FALSE};
        if (v2) {
            r->info2[i].base.allocation = id;
            r->info2[i].gpu_address = 0;
        } else r->info[i].allocation = id;
    }
    r->resource = resource;
    r->share = shared.share;
    unlock_adapters();
    return 0;
}

GDI32_API LONG D3DKMTCreateAllocation(SV_CREATE_ALLOCATION *r)
{ return create_allocations(r,FALSE); }
GDI32_API LONG D3DKMTCreateAllocation2(SV_CREATE_ALLOCATION *r)
{ return create_allocations(r,TRUE); }

GDI32_API LONG D3DKMTLock(SV_LOCK_ALLOCATION *r)
{
    if (!r || (r->flags & 3)==3 || (r->flags & ~0x7ffu)) return KMT_INVALID;
    if (r->count || r->driver || (r->flags & (0x40|0x80|0x200))) return KMT_UNSUPPORTED;
    lock_adapters();
    KMT_ALLOCATION *a = allocation_locked(r->device,r->allocation);
    LONG status = KMT_BAD_HANDLE;
    if (a) {
        if (!system_memory_available(a->memory)) status = KMT_INVALID;
        else if (a->locks == 0xffffffffu) status = KMT_BUSY;
        else {
            ++a->locks;
            r->data = a->memory;
            r->gpu_address = 0;
            status = 0;
        }
    }
    unlock_adapters();
    return status;
}

enum kmt_operation { KMT_RELEASE, KMT_UNLOCK, KMT_RESIDENCY, KMT_PRIORITY };
static LONG allocation_operation(const SV_ALLOCATION_LIST *list, DWORD *values,
                                 enum kmt_operation op)
{
    if (!list || (list->resource ? (list->count || list->handles) :
        (!list->count || !list->handles || list->count > KMT_ALLOCATION_COUNT)))
        return KMT_INVALID;
    DWORD device = list->device, resource = list->resource;
    KMT_ALLOCATION *selected[KMT_ALLOCATION_COUNT];
    DWORD n = 0;
    lock_adapters();
    LONG status = KMT_BAD_HANDLE;
    if (!lookup_device_locked(device)) goto done;
    if (resource) {
        for (DWORD i=0; i<KMT_ALLOCATION_COUNT; ++i) {
            KMT_ALLOCATION *a = &kmt_allocations[i];
            if (a->device == device && a->resource == resource) selected[n++] = a;
        }
        if (!n) goto done;
    } else {
        DWORD count = list->count;
        if (count > KMT_ALLOCATION_COUNT) goto done;
        for (; n<count; ++n) {
            KMT_ALLOCATION *a = allocation_locked(device,list->handles[n]);
            if (!a) goto done;
            if (op == KMT_UNLOCK || op == KMT_RELEASE)
                for (DWORD j=0; j<n; ++j)
                    if (selected[j] == a) { status = KMT_INVALID; goto done; }
            selected[n] = a;
        }
    }
    for (DWORD i=0; i<n; ++i) {
        if (op == KMT_UNLOCK && !selected[i]->locks) { status = KMT_INVALID; goto done; }
        if (op == KMT_RELEASE && selected[i]->locks) { status = KMT_BUSY; goto done; }
    }
    if (op == KMT_RESIDENCY && resource) values[0] = 2;
    for (DWORD i=0; i<n; ++i) {
        KMT_ALLOCATION *a = selected[i];
        switch (op) {
        case KMT_RELEASE: release_allocation_locked(a); break;
        case KMT_UNLOCK: --a->locks; break;
        case KMT_PRIORITY: a->priority = values[resource ? 0 : i]; break;
        case KMT_RESIDENCY:
            if (!system_memory_available(a->memory)) values[resource ? 0 : i] = 3;
            else if (!resource) values[i] = 2;
            break;
        }
    }
    status = 0;
done:
    unlock_adapters();
    return status;
}

GDI32_API LONG D3DKMTUnlock(const SV_UNLOCK_ALLOCATION *r)
{
    if (!r) return KMT_INVALID;
    SV_ALLOCATION_LIST list = {r->device,0,r->handles,r->count};
    return allocation_operation(&list,NULL,KMT_UNLOCK);
}
GDI32_API LONG D3DKMTDestroyAllocation(const SV_ALLOCATION_LIST *r)
{ return allocation_operation(r,NULL,KMT_RELEASE); }
GDI32_API LONG D3DKMTQueryAllocationResidency(SV_ALLOCATION_VALUES *r)
{ return r && r->values ? allocation_operation(&r->list,r->values,KMT_RESIDENCY) : KMT_INVALID; }
GDI32_API LONG D3DKMTSetAllocationPriority(const SV_ALLOCATION_VALUES *r)
{ return r && r->values ? allocation_operation(&r->list,r->values,KMT_PRIORITY) : KMT_INVALID; }

typedef struct {
    DWORD device, share;
    void *runtime;
    DWORD bytes, total_driver, resource_driver, count;
} KMT_QUERY_RESOURCE;
typedef struct { DWORD adapter, share; void *data; DWORD bytes; } KMT_RUNTIME_DATA;
typedef struct {
    DWORD allocation;
    void *driver;
    DWORD bytes;
} KMT_OPEN_INFO;
typedef struct { KMT_OPEN_INFO base; UINT64 gpu, reserved[6]; } KMT_OPEN_INFO2;
typedef struct {
    DWORD device, share, count;
    union { KMT_OPEN_INFO *info; KMT_OPEN_INFO2 *info2; };
    void *runtime;
    DWORD bytes;
    void *driver;
    DWORD driver_bytes;
    void *total;
    DWORD total_bytes, resource;
} KMT_OPEN_RESOURCE;
_Static_assert(sizeof(KMT_OPEN_RESOURCE)==72 && sizeof(KMT_OPEN_INFO2)==80, "Win7 open ABI");

GDI32_API LONG D3DKMTQueryResourceInfo(KMT_QUERY_RESOURCE *r)
{
    if (!r) return KMT_INVALID;
    lock_adapters();
    BOOL valid = lookup_device_locked(r->device) != NULL;
    unlock_adapters();
    if (!valid) return KMT_BAD_HANDLE;
    KMT_SHARE share;
    LONG status = SvNtGdiShareSection(1,r->share,r->runtime,r->bytes,&share);
    if (status < 0) return status;
    r->bytes = share.bytes;
    r->total_driver = r->resource_driver = 0;
    r->count = 1;
    return 0;
}

GDI32_API LONG D3DKMTGetRuntimeData(const KMT_RUNTIME_DATA *r)
{
    if (!r || !r->data) return KMT_INVALID;
    if (!valid_adapter(r->adapter)) return KMT_BAD_HANDLE;
    KMT_SHARE share;
    return SvNtGdiShareSection(1,r->share,r->data,r->bytes,&share);
}

static LONG open_resource(KMT_OPEN_RESOURCE *r, BOOL v2)
{
    if (!r || r->count != 1 || !r->info || (r->bytes && !r->runtime)) return KMT_INVALID;
    KMT_SHARE share;
    LONG status = SvNtGdiShareSection(2,r->share,r->runtime,r->bytes,&share);
    if (status < 0) return status;
    void *view = NULL;
    UINT64 size = 0;
    status = NtMapViewOfSection(share.section,(HANDLE)-1,&view,0,0,NULL,&size,2,0,4);
    NtClose(share.section);
    if (status < 0) { NtClose(share.lease); return status; }
    SV_ALLOCATION_INFO info = {.memory=view};
    SV_CREATE_ALLOCATION create = {.device=r->device,.count=1,.info=&info,.flags=1};
    status = create_allocations(&create,FALSE);
    if (status >= 0) {
        lock_adapters();
        KMT_ALLOCATION *a = allocation_locked(create.device,info.allocation);
        if (a) {
            a->mapped = TRUE;
            a->lease = share.lease;
            r->resource = create.resource;
            r->total_bytes = 0;
            *r->info = (KMT_OPEN_INFO){info.allocation,NULL,0};
            if (v2) r->info2->gpu = 0;
        } else status = KMT_BAD_HANDLE;
        unlock_adapters();
    }
    if (status < 0) {
        NtUnmapViewOfSection((HANDLE)-1,view);
        NtClose(share.lease);
    }
    return status;
}
GDI32_API LONG D3DKMTOpenResource(KMT_OPEN_RESOURCE *r)
{ return open_resource(r,FALSE); }
GDI32_API LONG D3DKMTOpenResource2(KMT_OPEN_RESOURCE *r)
{ return open_resource(r,TRUE); }
