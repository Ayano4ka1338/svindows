/* Each segment is a sequence of 16-byte aligned headers and payloads.
 * Walk only within the recorded extent, even if a block size is damaged. */
typedef struct _HEAP_SEGMENT {
    struct _HEAP_SEGMENT *next;
    SIZE_T length;
} HEAP_SEGMENT;

typedef struct {
    SIZE_T size, used;
} BLOCK;

#define HEAP_FREE_SIZE ((SIZE_T)-1)
#define HEAP_MIN_SEGMENT 0x10000u

typedef struct {
    HEAP_SEGMENT *segments;
    DWORD flags;
    DWORD reserved;
} HEAP;

_Static_assert(sizeof(HEAP) % 16 == 0, "heap header alignment");
_Static_assert(sizeof(HEAP_SEGMENT) % 16 == 0, "segment alignment");
_Static_assert(sizeof(BLOCK) % 16 == 0, "block alignment");

/* Keep the lock outside the mapping so a waiter can check for destruction
 * before dereferencing the handle. Each heap has its own serialization. */
typedef struct {
    HEAP *heap;
    unsigned busy;
} HEAP_SLOT;

static HEAP_SLOT heap_slots[64];
static HEAP *g_process_heap;
static unsigned heap_initializing;
extern NTSTATUS NtYieldExecution(void);

static void heap_enter(unsigned *busy)
{
    while (__atomic_exchange_n(busy, 1, __ATOMIC_ACQUIRE))
        NtYieldExecution();
}

static void heap_leave(unsigned *busy)
{
    __atomic_store_n(busy, 0, __ATOMIC_RELEASE);
}

static HEAP_SLOT *heap_acquire(HEAP *heap)
{
    if (heap) {
        for (unsigned i = 0; i < sizeof(heap_slots)/sizeof(heap_slots[0]); ++i) {
            HEAP_SLOT *slot = &heap_slots[i];
            if (__atomic_load_n(&slot->heap, __ATOMIC_ACQUIRE) != heap) continue;
            heap_enter(&slot->busy);
            if (__atomic_load_n(&slot->heap, __ATOMIC_ACQUIRE) == heap) return slot;
            heap_leave(&slot->busy);
        }
    }
    SetLastError(6);
    return 0;
}

static SIZE_T heap_aligned(SIZE_T bytes)
{
    if (bytes > (SIZE_T)-1 - 15 - sizeof(HEAP) - sizeof(HEAP_SEGMENT) - sizeof(BLOCK))
        return 0;
    return bytes ? (bytes + 15) & ~(SIZE_T)15 : 16;
}

static BLOCK *heap_init_segment(HEAP *heap, HEAP_SEGMENT *seg, SIZE_T capacity)
{
    seg->next = heap->segments;
    seg->length = sizeof(BLOCK) + capacity;
    BLOCK *b = (BLOCK *)(seg + 1);
    b->size = capacity;
    b->used = HEAP_FREE_SIZE;
    heap->segments = seg;
    return b;
}

static NTSTATUS heap_unmap(void *base)
{
    ULONGLONG size = 0;
    return NtFreeVirtualMemory(NT_INVALID_HANDLE, &base, &size, 0x8000);
}

__declspec(dllexport) HANDLE HeapCreate(DWORD flags, SIZE_T initial, SIZE_T max)
{
    (void)max;
    SIZE_T capacity = heap_aligned(initial ? initial : HEAP_MIN_SEGMENT);
    if (!capacity) return 0;
    HEAP *h = nt_alloc(sizeof(*h) + sizeof(HEAP_SEGMENT) + sizeof(BLOCK) + capacity);
    if (!h) return 0;
    h->segments = 0;
    h->flags = flags;
    heap_init_segment(h, (HEAP_SEGMENT *)(h + 1), capacity);
    for (unsigned i = 0; i < sizeof(heap_slots)/sizeof(heap_slots[0]); ++i) {
        HEAP *empty = 0;
        if (__atomic_compare_exchange_n(&heap_slots[i].heap, &empty, h, 0,
                                         __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            return h;
    }
    heap_unmap(h);
    SetLastError(8);
    return 0;
}

__declspec(dllexport) HANDLE GetProcessHeap(void)
{
    HEAP *heap = __atomic_load_n(&g_process_heap, __ATOMIC_ACQUIRE);
    if (heap) return heap;
    heap_enter(&heap_initializing);
    heap = __atomic_load_n(&g_process_heap, __ATOMIC_RELAXED);
    if (!heap) {
        heap = HeapCreate(0, HEAP_MIN_SEGMENT, 0);
        NtCurrentPeb()->ProcessHeap = heap;
        __atomic_store_n(&g_process_heap, heap, __ATOMIC_RELEASE);
    }
    heap_leave(&heap_initializing);
    return heap;
}

__declspec(dllexport) BOOL HeapDestroy(HANDLE heap)
{
    HEAP *h = heap;
    if (h == __atomic_load_n(&g_process_heap, __ATOMIC_ACQUIRE)) {
        SetLastError(87);
        return 0;
    }
    HEAP_SLOT *slot = heap_acquire(h);
    if (!slot) return 0;
    NTSTATUS status = 0;
    while (h->segments != (HEAP_SEGMENT *)(h + 1)) {
        HEAP_SEGMENT *next = h->segments->next;
        status = heap_unmap(h->segments);
        if (!NT_SUCCESS(status)) break;
        h->segments = next;
    }
    if (NT_SUCCESS(status)) status = heap_unmap(h);
    if (NT_SUCCESS(status)) __atomic_store_n(&slot->heap, 0, __ATOMIC_RELEASE);
    heap_leave(&slot->busy);
    if (!NT_SUCCESS(status)) SetLastError(ntstatus_to_win32(status));
    return NT_SUCCESS(status);
}

static BOOL heap_block_valid(const BLOCK *b, const char *end)
{
    SIZE_T left = end - (const char *)b;
    return left >= sizeof(*b) && b->size && !(b->size & 15) &&
           b->size <= left - sizeof(*b) &&
           (b->used == HEAP_FREE_SIZE || b->used <= b->size);
}

static BLOCK *heap_next(BLOCK *b)
{
    return (BLOCK *)((char *)(b + 1) + b->size);
}

/* Caller holds the slot through lookup and any changes to the block. */
static BLOCK *heap_find(HEAP *h, const void *ptr, const char **limit)
{
    for (HEAP_SEGMENT *seg = h->segments; seg; seg = seg->next) {
        char *start = (char *)(seg + 1), *end = start + seg->length;
        if ((ULONGLONG)ptr - (ULONGLONG)start >= seg->length) continue;
        for (BLOCK *b = (BLOCK *)start; (char *)b < end; b = heap_next(b)) {
            if (!heap_block_valid(b, end)) return 0;
            if (b + 1 != ptr) continue;
            if (limit) *limit = end;
            return b->used == HEAP_FREE_SIZE ? 0 : b;
        }
        break;
    }
    return 0;
}

static void heap_split(BLOCK *b, SIZE_T wanted, SIZE_T bytes)
{
    if (b->size - wanted >= sizeof(BLOCK) + 16) {
        BLOCK *tail = (BLOCK *)((char *)(b + 1) + wanted);
        tail->size = b->size - wanted - sizeof(*tail);
        tail->used = HEAP_FREE_SIZE;
        b->size = wanted;
    }
    b->used = bytes;
}

static void heap_join_free(BLOCK *b, const char *end, SIZE_T wanted)
{
    while (b->size < wanted) {
        BLOCK *next = heap_next(b);
        if ((char *)next == end || !heap_block_valid(next, end) || next->used != HEAP_FREE_SIZE)
            break;
        b->size += sizeof(*next) + next->size;
    }
}

static void *heap_alloc_locked(HEAP *h, SIZE_T wanted, SIZE_T bytes)
{
    for (HEAP_SEGMENT *seg = h->segments; seg; seg = seg->next) {
        char *start = (char *)(seg + 1), *end = start + seg->length;
        for (BLOCK *b = (BLOCK *)start; (char *)b < end; b = heap_next(b)) {
            if (!heap_block_valid(b, end)) return 0;
            if (b->used != HEAP_FREE_SIZE) continue;
            heap_join_free(b, end, wanted);
            if (b->size < wanted) continue;
            heap_split(b, wanted, bytes);
            return b + 1;
        }
    }
    SIZE_T capacity = wanted < HEAP_MIN_SEGMENT ? HEAP_MIN_SEGMENT : wanted;
    HEAP_SEGMENT *seg = nt_alloc(sizeof(*seg) + sizeof(BLOCK) + capacity);
    if (!seg) return 0;
    BLOCK *b = heap_init_segment(h, seg, capacity);
    heap_split(b, wanted, bytes);
    return b + 1;
}

__declspec(dllexport) LPVOID HeapAlloc(HANDLE heap, DWORD flags, SIZE_T bytes)
{
    SIZE_T wanted = heap_aligned(bytes);
    if (!wanted) return 0;
    HEAP_SLOT *slot = heap_acquire(heap);
    if (!slot) return 0;
    void *p = heap_alloc_locked(heap, wanted, bytes);
    if (p && (flags & HEAP_ZERO_MEMORY)) memset(p, 0, bytes);
    heap_leave(&slot->busy);
    return p;
}

__declspec(dllexport) BOOL HeapFree(HANDLE heap, DWORD flags, LPVOID ptr)
{
    (void)flags;
    if (!ptr) return 1;
    HEAP_SLOT *slot = heap_acquire(heap);
    if (!slot) return 0;
    BLOCK *b = heap_find(heap, ptr, 0);
    if (b) b->used = HEAP_FREE_SIZE;
    heap_leave(&slot->busy);
    if (!b) SetLastError(6);
    return b != 0;
}

__declspec(dllexport) SIZE_T HeapSize(HANDLE heap, DWORD flags, const void *ptr)
{
    (void)flags;
    HEAP_SLOT *slot = heap_acquire(heap);
    if (!slot) return (SIZE_T)-1;
    BLOCK *b = heap_find(heap, ptr, 0);
    SIZE_T result = b ? b->used : (SIZE_T)-1;
    heap_leave(&slot->busy);
    if (!b) SetLastError(6);
    return result;
}

__declspec(dllexport) BOOL HeapValidate(HANDLE heap, DWORD flags, const void *ptr)
{
    (void)flags;
    HEAP *h = heap;
    HEAP_SLOT *slot = heap_acquire(h);
    if (!slot) return 0;
    BOOL valid = 1;
    if (ptr) valid = heap_find(h, ptr, 0) != 0;
    else for (HEAP_SEGMENT *seg = h->segments; valid && seg; seg = seg->next) {
        char *start = (char *)(seg + 1), *end = start + seg->length;
        for (BLOCK *b = (BLOCK *)start; (char *)b < end; b = heap_next(b))
            if (!heap_block_valid(b, end)) { valid = 0; break; }
    }
    heap_leave(&slot->busy);
    return valid;
}

__declspec(dllexport) LPVOID HeapReAlloc(HANDLE heap, DWORD flags, LPVOID ptr, SIZE_T bytes)
{
    SIZE_T wanted = heap_aligned(bytes);
    if (!wanted) return 0;
    HEAP_SLOT *slot = heap_acquire(heap);
    if (!slot) return 0;
    const char *end;
    BLOCK *b = heap_find(heap, ptr, &end);
    void *result = 0;
    if (b) {
        SIZE_T old = b->used;
        heap_join_free(b, end, wanted);
        if (wanted <= b->size) {
            heap_split(b, wanted, bytes);
            result = ptr;
        } else if (!(flags & 0x10)) { /* HEAP_REALLOC_IN_PLACE_ONLY */
            result = heap_alloc_locked(heap, wanted, bytes);
            if (result) {
                memcpy(result, ptr, old);
                b->used = HEAP_FREE_SIZE;
            }
        }
        if (result && (flags & HEAP_ZERO_MEMORY) && bytes > old)
            memset((char *)result + old, 0, bytes - old);
    } else SetLastError(6);
    heap_leave(&slot->busy);
    return result;
}
