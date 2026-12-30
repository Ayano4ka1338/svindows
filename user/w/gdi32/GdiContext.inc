/* Process-local Win7 context streams, serialized by adapter_lock. The
 * framebuffer can run synchronization packets on a null-rendering context.
 * It has no driver command format and cannot accept rendering contexts. */
__declspec(dllimport) LONG NtSetEvent(HANDLE, LONG *);
enum { SYNC_MUTEX = 1, SYNC_SEMAPHORE, SYNC_FENCE, SYNC_EVENT };

typedef struct {
    DWORD id, device, refs, type, maximum;
    UINT64 value;
    HANDLE event;
} KMT_SYNC;

typedef struct KMT_PACKET {
    struct KMT_PACKET *next;
    DWORD count;
    BOOL signal;
    UINT64 fence;
    KMT_SYNC *objects[32];
} KMT_PACKET;

typedef struct {
    void *commands;
    SV_RENDER_ALLOCATION *allocations;
    SV_RENDER_PATCH *patches;
    DWORD bytes, entries, locations;
} KMT_BUFFERS;

/* Keep all three spans in one reservation. Commit a resize only after
 * the complete replacement is available. */
static LONG allocate_buffers(KMT_BUFFERS *out, DWORD bytes, DWORD entries, DWORD locations)
{
    if (!bytes || !entries || !locations) return KMT_INVALID;
    UINT64 aligned = ((UINT64)bytes + 7) & ~7ull;
    UINT64 size = aligned + (UINT64)entries*sizeof(SV_RENDER_ALLOCATION) +
                  (UINT64)locations*sizeof(SV_RENDER_PATCH);
    if (size > 0xffffffffu) return KMT_NO_MEMORY;
    void *base = NULL;
    LONG status = NtAllocateVirtualMemory((HANDLE)-1,&base,0,&size,0x3000,4);
    if (status < 0) return status;
    SV_RENDER_ALLOCATION *list = (void *)((UINT8 *)base + aligned);
    *out = (KMT_BUFFERS){base,list,(void *)(list + entries),bytes,entries,locations};
    return 0;
}

static void release_buffers(KMT_BUFFERS *b)
{
    UINT64 bytes = 0;
    NtFreeVirtualMemory((HANDLE)-1,&b->commands,&bytes,0x8000);
}

typedef struct {
    DWORD id, device;
    int priority;
    KMT_BUFFERS buffers;
    KMT_PACKET *head, *tail;
} KMT_CONTEXT;

static KMT_CONTEXT contexts[64];
static KMT_SYNC sync_objects[128];
static KMT_PACKET packets[256];
static DWORD context_generation, sync_generation;

static KMT_CONTEXT *context_locked(DWORD id)
{
    KMT_CONTEXT *c = &contexts[id & 63];
    return id && c->id == id ? c : NULL;
}

static void release_sync_locked(KMT_SYNC *s)
{
    if (--s->refs) return;
    if (s->event) NtClose(s->event);
    *s = (KMT_SYNC){0};
}

static void pop_packet_locked(KMT_CONTEXT *c)
{
    KMT_PACKET *p = c->head;
    c->head = p->next;
    if (!c->head) c->tail = NULL;
    for (DWORD i=0; i<p->count; ++i) release_sync_locked(p->objects[i]);
    p->count = 0;
}

static void free_context_locked(KMT_CONTEXT *c)
{
    while (c->head) pop_packet_locked(c);
    release_buffers(&c->buffers);
    *c = (KMT_CONTEXT){0};
}

static void free_device_queues_locked(DWORD device)
{
    for (unsigned i=0; i<64; ++i)
        if (contexts[i].device == device) free_context_locked(&contexts[i]);
    for (unsigned i=0; i<128; ++i)
        if (sync_objects[i].device == device && sync_objects[i].id)
            release_sync_locked(&sync_objects[i]);
}

GDI32_API LONG D3DKMTCreateContext(SV_CREATE_CONTEXT *r)
{
    if (!r || r->node || r->affinity > 1 || (r->flags & ~3u) ||
        (r->private_size && !r->private_data)) return KMT_INVALID;
    DWORD device = r->device;
    lock_adapters();
    LONG status = KMT_BAD_HANDLE;
    if (lookup_device_locked(device)) {
        status = KMT_UNSUPPORTED;
        if (r->flags == 1 && !r->private_size) {
            status = KMT_NO_MEMORY;
            for (DWORD i=0; i<64; ++i) {
                if (contexts[i].id) continue;
                DWORD id = 0xa0000000u | ((++context_generation << 6) & 0x1fffffffu) | i;
                KMT_CONTEXT *c = &contexts[i];
                status = allocate_buffers(&c->buffers,4096,64,128);
                if (status < 0) break;
                c->id = id;
                c->device = device;
                r->context = id;
                r->commands = c->buffers.commands;
                r->command_bytes = c->buffers.bytes;
                r->allocations = c->buffers.allocations;
                r->allocation_count = c->buffers.entries;
                r->patches = c->buffers.patches;
                r->patch_count = c->buffers.locations;
                break;
            }
        }
    }
    unlock_adapters();
    return status;
}

GDI32_API LONG D3DKMTDestroyContext(const DWORD *handle)
{
    if (!handle) return KMT_INVALID;
    lock_adapters();
    KMT_CONTEXT *c = context_locked(*handle);
    if (c) free_context_locked(c);
    unlock_adapters();
    return c ? 0 : KMT_BAD_HANDLE;
}

GDI32_API LONG D3DKMTGetContextSchedulingPriority(SV_CONTEXT_PRIORITY *r)
{
    if (!r) return KMT_INVALID;
    lock_adapters();
    KMT_CONTEXT *c = context_locked(r->context);
    if (c) r->priority = c->priority;
    unlock_adapters();
    return c ? 0 : KMT_BAD_HANDLE;
}

GDI32_API LONG D3DKMTSetContextSchedulingPriority(const SV_CONTEXT_PRIORITY *r)
{
    if (!r || r->priority < -7 || r->priority > 7) return KMT_INVALID;
    lock_adapters();
    KMT_CONTEXT *c = context_locked(r->context);
    if (c) c->priority = r->priority;
    unlock_adapters();
    return c ? 0 : KMT_BAD_HANDLE;
}

static LONG create_sync(DWORD device, DWORD type, const DWORD *data, DWORD *out)
{
    KMT_SYNC s = {.device=device, .refs=1, .type=type};
    switch (type) {
    case SYNC_MUTEX:
        s.maximum = 1;
        s.value = !data[0];
        break;
    case SYNC_SEMAPHORE:
        s.maximum = data[0];
        s.value = data[1];
        if (!s.maximum || s.value > s.maximum) return KMT_INVALID;
        break;
    case SYNC_FENCE:
        memcpy(&s.value, data, sizeof(s.value));
        break;
    case SYNC_EVENT: {
        HANDLE event;
        memcpy(&event,data,sizeof(event));
        if (!event) return KMT_BAD_HANDLE;
        LONG status = NtDuplicateObject((HANDLE)-1,event,(HANDLE)-1,&s.event,2,0,0);
        if (status < 0) return status;
        break;
    }
    default: return KMT_INVALID;
    }
    lock_adapters();
    LONG status = KMT_BAD_HANDLE;
    if (lookup_device_locked(device)) {
        status = KMT_NO_MEMORY;
        for (DWORD i=0; i<128; ++i) {
            if (sync_objects[i].refs) continue;
            s.id = 0xc0000000u | ((++sync_generation << 7) & 0x1fffffffu) | i;
            sync_objects[i] = s;
            *out = s.id;
            status = 0;
            break;
        }
    }
    unlock_adapters();
    if (status && s.event) NtClose(s.event);
    return status;
}

GDI32_API LONG D3DKMTCreateSynchronizationObject(SV_CREATE_SYNC *r)
{
    if (!r || r->type > SYNC_SEMAPHORE) return KMT_INVALID;
    return create_sync(r->device,r->type,r->data,&r->object);
}

GDI32_API LONG D3DKMTCreateSynchronizationObject2(SV_CREATE_SYNC2 *r)
{
    if (!r) return KMT_INVALID;
    if (r->info.flags) return KMT_UNSUPPORTED;
    LONG status = create_sync(r->device,r->info.type,r->info.data,&r->object);
    if (!status) r->info.shared = 0;
    return status;
}

GDI32_API LONG D3DKMTDestroySynchronizationObject(const DWORD *handle)
{
    if (!handle || !*handle) return KMT_INVALID;
    DWORD id = *handle;
    lock_adapters();
    KMT_SYNC *s = &sync_objects[id & 127];
    LONG status = KMT_BAD_HANDLE;
    if (s->id == id) {
        s->id = 0; /* queued packets retain their own references */
        release_sync_locked(s);
        status = 0;
    }
    unlock_adapters();
    return status;
}

/* A wait suspends only its stream. Check the entire set before consuming
 * any semaphore so a blocked wait cannot take tokens from another stream. */
static BOOL packet_ready(const KMT_PACKET *p)
{
    if (p->signal) return TRUE;
    for (DWORD i=0; i<p->count; ++i) {
        KMT_SYNC *s = p->objects[i];
        if (s->type == SYNC_FENCE ? s->value != p->fence : !s->value) return FALSE;
    }
    return TRUE;
}

static void run_packets_locked(void)
{
    for (;;) {
        KMT_CONTEXT *best = NULL;
        for (unsigned i=0; i<64; ++i) {
            KMT_CONTEXT *c = &contexts[i];
            if (c->head && (!best || c->priority > best->priority) && packet_ready(c->head))
                best = c;
        }
        if (!best) return;
        KMT_PACKET *p = best->head;
        for (DWORD i=0; i<p->count; ++i) {
            KMT_SYNC *s = p->objects[i];
            if (s->type == SYNC_EVENT) NtSetEvent(s->event,NULL);
            else if (s->type == SYNC_FENCE) {
                if (p->signal) s->value = p->fence;
            } else if (!p->signal) --s->value;
            else if (s->value < s->maximum) ++s->value;
        }
        pop_packet_locked(best);
    }
}

static LONG enqueue_locked(const SV_WAIT_SYNC *r, BOOL signal, BOOL v2, UINT64 fence, BOOL immediate)
{
    KMT_CONTEXT *c = context_locked(r->context);
    if (!c) return KMT_BAD_HANDLE;
    DWORD count = r->count;
    if (!count || count > 32) return KMT_INVALID;
    KMT_PACKET *p = NULL;
    for (unsigned i=0; i<256; ++i)
        if (!packets[i].count) { p = &packets[i]; break; }
    if (!p) return KMT_NO_MEMORY;
    for (DWORD i=0; i<count; ++i) {
        DWORD id = r->objects[i];
        KMT_SYNC *s = &sync_objects[id & 127];
        if (!id || s->id != id || s->device != c->device) return KMT_BAD_HANDLE;
        if ((!v2 && s->type > SYNC_SEMAPHORE) || (!signal && s->type == SYNC_EVENT) ||
            (s->type == SYNC_FENCE && count != 1)) return KMT_INVALID;
        for (DWORD j=0; j<i; ++j) if (s == p->objects[j]) return KMT_INVALID;
        p->objects[i] = s;
    }
    for (DWORD i=0; i<count; ++i) ++p->objects[i]->refs;
    p->count = count;
    p->signal = signal;
    p->fence = fence;
    p->next = immediate ? c->head : NULL;
    if (immediate || !c->tail) c->head = p;
    else c->tail->next = p;
    if (!immediate || !c->tail) c->tail = p;
    run_packets_locked();
    return 0;
}

static LONG submit_sync(const SV_WAIT_SYNC *r, BOOL signal, BOOL v2, UINT64 fence, DWORD flags)
{
    if (!r) return KMT_INVALID;
    if (flags & ~1u) return KMT_UNSUPPORTED;
    lock_adapters();
    LONG status = enqueue_locked(r,signal,v2,fence,flags & 1);
    unlock_adapters();
    return status;
}

GDI32_API LONG D3DKMTWaitForSynchronizationObject(const SV_WAIT_SYNC *r)
{ return submit_sync(r,FALSE,FALSE,0,0); }
GDI32_API LONG D3DKMTWaitForSynchronizationObject2(const SV_WAIT_SYNC2 *r)
{ return r ? submit_sync(&r->list,FALSE,TRUE,r->fence[0],0) : KMT_INVALID; }
GDI32_API LONG D3DKMTSignalSynchronizationObject(const SV_SIGNAL_SYNC *r)
{ return r ? submit_sync(&r->list,TRUE,FALSE,0,r->flags) : KMT_INVALID; }
GDI32_API LONG D3DKMTSignalSynchronizationObject2(const SV_SIGNAL_SYNC2 *r)
{
    if (!r) return KMT_INVALID;
    if (r->broadcast_count) return KMT_UNSUPPORTED;
    return submit_sync(&r->signal.list,TRUE,TRUE,r->fence[0],r->signal.flags);
}

/* Only NullRendering contexts exist on this adapter. Validate references
 * and recycle the submission buffers without executing GPU instructions. */
GDI32_API LONG D3DKMTRender(SV_RENDER *r)
{
    if (!r) return KMT_INVALID;
    if ((r->flags & ~15u) || r->broadcast_count || r->driver_bytes) return KMT_UNSUPPORTED;
    lock_adapters();
    KMT_CONTEXT *c = context_locked(r->context);
    LONG status = KMT_BAD_HANDLE;
    if (!c) goto done;
    KMT_BUFFERS *b = &c->buffers;
    status = KMT_INVALID;
    if (r->offset > b->bytes || r->length > b->bytes - r->offset ||
        r->allocation_count > b->entries || r->patch_count > b->locations) goto done;
    for (DWORD i=0; i<r->allocation_count; ++i) {
        SV_RENDER_ALLOCATION a = b->allocations[i];
        if (a.flags & ~3u) goto done;
        if (a.handle && !allocation_locked(c->device,a.handle)) {
            status = KMT_BAD_HANDLE;
            goto done;
        }
    }
    for (DWORD i=0; i<r->patch_count; ++i) {
        SV_RENDER_PATCH *p = &b->patches[i];
        if (p->index >= r->allocation_count || p->patch >= r->length) goto done;
    }
    if (r->flags & 7) {
        KMT_BUFFERS next;
        status = allocate_buffers(&next, r->flags & 1 ? r->command_bytes : b->bytes,
                                  r->flags & 2 ? r->allocation_capacity : b->entries,
                                  r->flags & 4 ? r->patch_capacity : b->locations);
        if (status < 0) goto done;
        release_buffers(b);
        *b = next;
    }
    r->commands = b->commands;
    r->command_bytes = b->bytes;
    r->allocations = b->allocations;
    r->allocation_capacity = b->entries;
    r->patches = b->patches;
    r->patch_capacity = b->locations;
    r->queued = 0;
    r->gpu_address = 0;
    status = 0;
done:
    unlock_adapters();
    return status;
}
