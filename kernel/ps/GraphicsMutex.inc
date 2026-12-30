/* A KMT shared handle names the state, while every open creates a distinct
 * object in the caller's handle table. Ownership belongs to that open,
 * not the CPU thread that submitted the acquire. */
typedef struct _GRAPHICS_OPEN GRAPHICS_OPEN;
typedef struct _GRAPHICS_WAITER {
    KEVENT Ready;
    struct _GRAPHICS_WAITER *Next;
    GRAPHICS_OPEN *Open;
    UINT64 Key;
} GRAPHICS_WAITER;
typedef struct {
    UINT32 Share, References;
    UINT64 Key, Fence;
    GRAPHICS_OPEN *Owner;
    GRAPHICS_WAITER *Waiters;
    BOOLEAN Abandoned;
} GRAPHICS_MUTEX;
struct _GRAPHICS_OPEN {
    GRAPHICS_MUTEX *Mutex;
    UINT32 Token;
    BOOLEAN Closed;
};

static GRAPHICS_MUTEX graphics_mutexes[256];
static KSPIN_LOCK graphics_mutex_lock;
static POBJECT_TYPE graphics_open_type;
static UINT32 graphics_share_serial, graphics_open_serial;

static void GraphicsNotifyLocked(GRAPHICS_MUTEX *m)
{
    for (GRAPHICS_WAITER *w = m->Waiters; w; w = w->Next)
        if (w->Open->Closed || m->Abandoned || (!m->Owner && w->Key == m->Key))
            KeSetEvent(&w->Ready);
}

static void GraphicsClose(POBJECT object)
{
    GRAPHICS_OPEN *open = object;
    KIRQL irql;
    KeAcquireSpinLock(&graphics_mutex_lock,&irql);
    GRAPHICS_MUTEX *m = open->Mutex;
    open->Closed = TRUE;
    if (m->Owner == open) {
        m->Owner = NULL;
        m->Abandoned = TRUE;
    }
    GraphicsNotifyLocked(m);
    KeReleaseSpinLock(&graphics_mutex_lock,irql);
}

static void GraphicsDelete(POBJECT object)
{
    GRAPHICS_OPEN *open = object;
    if (!open->Mutex) return;
    KIRQL irql;
    KeAcquireSpinLock(&graphics_mutex_lock,&irql);
    if (!--open->Mutex->References) memset(open->Mutex,0,sizeof(GRAPHICS_MUTEX));
    KeReleaseSpinLock(&graphics_mutex_lock,irql);
}

static NTSTATUS GraphicsOpen(BOOLEAN create, UINT32 share, UINT64 key, UINT32 *out)
{
    if (!MmProbeForWrite((UINT64)out,2*sizeof(UINT32))) return STATUS_ACCESS_VIOLATION;
    POBJECT object;
    NTSTATUS status = ObCreateObject(graphics_open_type,sizeof(GRAPHICS_OPEN),&object);
    if (!NT_SUCCESS(status)) return status;
    GRAPHICS_OPEN *open = object;
    KIRQL irql;
    KeAcquireSpinLock(&graphics_mutex_lock,&irql);
    if (create) {
        for (UINT32 i=0; i<256; ++i) {
            GRAPHICS_MUTEX *m = &graphics_mutexes[i];
            if (m->References) continue;
            m->Share = 0x60000000u | ((++graphics_share_serial << 8) & 0x0fffff00u) | i;
            m->Key = key;
            open->Mutex = m;
            break;
        }
    } else {
        GRAPHICS_MUTEX *m = &graphics_mutexes[share & 255];
        if (share && m->Share == share) open->Mutex = m;
    }
    if (open->Mutex) {
        ++open->Mutex->References;
        open->Token = 0x50000000u | ((++graphics_open_serial << 16) & 0x0fff0000u);
    }
    KeReleaseSpinLock(&graphics_mutex_lock,irql);
    if (!open->Mutex) status = create ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_HANDLE;
    else {
        HANDLE handle;
        status = ObCreateHandle(open,GENERIC_ALL,&handle);
        if (NT_SUCCESS(status)) {
            out[0] = open->Mutex->Share;
            out[1] = open->Token | (UINT32)(ULONG_PTR)handle;
        }
    }
    ObDereferenceObject(open);
    return status;
}

static NTSTATUS GraphicsAcquire(GRAPHICS_OPEN *open, UINT64 key, UINT64 *fence,
                                const INT64 *timeout)
{
    if (!MmProbeForWrite((UINT64)fence,sizeof(*fence)) ||
        (timeout && !MmProbeForRead((UINT64)timeout,sizeof(*timeout))))
        return STATUS_ACCESS_VIOLATION;
    UINT64 start = KeGetTickCount();
    UINT64 limit = timeout ? KeDueTimeToTicks(*timeout) : ~(UINT64)0;
    GRAPHICS_MUTEX *m = open->Mutex;
    GRAPHICS_WAITER waiter;
    waiter.Open = open;
    waiter.Key = key;
    KeInitializeEvent(&waiter.Ready,FALSE,FALSE);
    NTSTATUS status;
    UINT64 value = 0;
    KIRQL irql;
    KeAcquireSpinLock(&graphics_mutex_lock,&irql);
    for (;;) {
        if (open->Closed) { status = STATUS_INVALID_HANDLE; break; }
        if (m->Abandoned) { status = STATUS_ABANDONED_WAIT_0; break; }
        if (!m->Owner && m->Key == key) {
            m->Owner = open;
            value = m->Fence;
            status = STATUS_SUCCESS;
            break;
        }
        UINT64 elapsed = KeGetTickCount() - start;
        if (elapsed >= limit) { status = STATUS_TIMEOUT; break; }
        /* Register before dropping the lock. A release racing the wait
         * leaves this private event signaled, even for an infinite wait. */
        waiter.Next = m->Waiters;
        m->Waiters = &waiter;
        KeReleaseSpinLock(&graphics_mutex_lock,irql);
        status = KeWaitForSingleObjectTimeout(&waiter.Ready.Header,
                                              timeout ? limit-elapsed : limit);
        KeAcquireSpinLock(&graphics_mutex_lock,&irql);
        GRAPHICS_WAITER **link = &m->Waiters;
        while (*link != &waiter) link = &(*link)->Next;
        *link = waiter.Next;
        if (status != STATUS_SUCCESS) break;
    }
    KeReleaseSpinLock(&graphics_mutex_lock,irql);
    if (status == STATUS_SUCCESS) *fence = value;
    return status;
}

UINT64 SvNtGdiKeyedMutex(UINT64 *a)
{
    UINT32 op = (UINT32)a[0], id = (UINT32)a[1];
    if (op < 2) return GraphicsOpen(op == 0,id,a[2],(UINT32 *)a[3]);
    HANDLE handle = (HANDLE)(ULONG_PTR)(id & 0xffffu);
    POBJECT object;
    NTSTATUS status = ObReferenceObjectByHandle(handle,0,graphics_open_type,&object);
    if (!NT_SUCCESS(status)) return STATUS_INVALID_HANDLE;
    GRAPHICS_OPEN *open = object;
    if ((id & 0xffff0000u) != open->Token) status = STATUS_INVALID_HANDLE;
    else if (op == 2)
        status = ObCloseHandleForObject(KeGetCurrentThread()->Process->HandleTable,handle,open);
    else if (op == 3)
        status = GraphicsAcquire(open,a[2],(UINT64 *)a[3],(const INT64 *)a[4]);
    else if (op == 4) {
        KIRQL irql;
        KeAcquireSpinLock(&graphics_mutex_lock,&irql);
        GRAPHICS_MUTEX *m = open->Mutex;
        if (m->Owner != open) status = STATUS_ACCESS_DENIED;
        else {
            m->Key = a[2];
            m->Fence = a[3];
            m->Owner = NULL;
            GraphicsNotifyLocked(m);
        }
        KeReleaseSpinLock(&graphics_mutex_lock,irql);
    } else status = STATUS_INVALID_PARAMETER;
    ObDereferenceObject(open);
    return status;
}
