/* Native x64 critical sections, shared by ntdll and kernel32 wrappers. */
typedef struct _RTL_CRITICAL_SECTION_NT {
    void *DebugInfo;          /* 0x00 */
    LONG LockCount;           /* 0x08 */
    LONG RecursionCount;      /* 0x0C */
    HANDLE OwningThread;      /* 0x10 */
    HANDLE LockSemaphore;     /* 0x18 */
    ULONGLONG SpinCount;      /* 0x20 */
} RTL_CRITICAL_SECTION_NT;
_Static_assert(sizeof(RTL_CRITICAL_SECTION_NT) == 40,
               "Win64 critical section layout must be 40 bytes");

NTSTATUS RtlInitializeCriticalSection(void *cs)
{
    RTL_CRITICAL_SECTION_NT *c = (RTL_CRITICAL_SECTION_NT *)cs;
    c->DebugInfo = 0;
    c->LockCount = -1;
    c->RecursionCount = 0;
    c->OwningThread = 0;
    c->LockSemaphore = 0;
    c->SpinCount = 0;
    return STATUS_SUCCESS;
}

NTSTATUS RtlInitializeCriticalSectionAndSpinCount(void *cs, ULONG count)
{
    NTSTATUS st = RtlInitializeCriticalSection(cs);
    ((RTL_CRITICAL_SECTION_NT *)cs)->SpinCount = count;
    return st;
}

ULONG RtlSetCriticalSectionSpinCount(void *cs, ULONG count)
{
    RTL_CRITICAL_SECTION_NT *section = cs;
    return (ULONG)__atomic_exchange_n(&section->SpinCount, count, __ATOMIC_RELAXED);
}

NTSTATUS RtlEnterCriticalSection(void *cs)
{
    RTL_CRITICAL_SECTION_NT *c = (RTL_CRITICAL_SECTION_NT *)cs;
    ULONGLONG tid = read_teb_qword(0x48); /* ClientId.UniqueThread */
    if (__atomic_load_n(&c->OwningThread, __ATOMIC_RELAXED) == (HANDLE)tid) {
        c->RecursionCount++;
        return STATUS_SUCCESS;
    }
    for (;;) {
        /* A few native DLLs in this environment reach a statically
         * zero-filled critical section before their CRT initializer has
         * called InitializeCriticalSection. Claim the zero state once, then
         * publish it as an ordinary unlocked section. -3 is our private
         * initialization sentinel; -2 below marks a thread acquiring it. */
        if (__atomic_load_n(&c->LockCount, __ATOMIC_ACQUIRE) == 0 &&
            !c->DebugInfo && !c->RecursionCount && !c->OwningThread &&
            !c->LockSemaphore && !c->SpinCount &&
            __sync_bool_compare_and_swap(&c->LockCount, 0, -3)) {
            __atomic_store_n(&c->LockCount, -1, __ATOMIC_RELEASE);
        }
        if (__sync_bool_compare_and_swap(&c->LockCount, -1, -2)) {
            __atomic_store_n(&c->OwningThread, (HANDLE)tid, __ATOMIC_RELAXED);
            c->RecursionCount = 1;
            __atomic_store_n(&c->LockCount, 0, __ATOMIC_RELEASE);
            return STATUS_SUCCESS;
        }
        __asm__ volatile("pause");
    }
}

NTSTATUS RtlLeaveCriticalSection(void *cs)
{
    RTL_CRITICAL_SECTION_NT *c = (RTL_CRITICAL_SECTION_NT *)cs;
    if (__atomic_load_n(&c->OwningThread, __ATOMIC_RELAXED) !=
        (HANDLE)read_teb_qword(0x48) ||
        c->RecursionCount <= 0)
        return (NTSTATUS)0xC0000264L; /* STATUS_RESOURCE_NOT_OWNED */
    if (--c->RecursionCount == 0) {
        __atomic_store_n(&c->OwningThread, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&c->LockCount, -1, __ATOMIC_RELEASE);
    }
    return STATUS_SUCCESS;
}

BOOL RtlTryEnterCriticalSection(void *cs)
{
    RTL_CRITICAL_SECTION_NT *c = (RTL_CRITICAL_SECTION_NT *)cs;
    ULONGLONG tid = read_teb_qword(0x48);
    if (__atomic_load_n(&c->OwningThread, __ATOMIC_RELAXED) == (HANDLE)tid) {
        c->RecursionCount++;
        return TRUE;
    }
    if (__atomic_load_n(&c->LockCount, __ATOMIC_ACQUIRE) == 0 &&
        !c->DebugInfo && !c->RecursionCount && !c->OwningThread &&
        !c->LockSemaphore && !c->SpinCount &&
        __sync_bool_compare_and_swap(&c->LockCount, 0, -3))
        __atomic_store_n(&c->LockCount, -1, __ATOMIC_RELEASE);
    if (!__sync_bool_compare_and_swap(&c->LockCount, -1, -2))
        return FALSE;
    __atomic_store_n(&c->OwningThread, (HANDLE)tid, __ATOMIC_RELAXED);
    c->RecursionCount = 1;
    __atomic_store_n(&c->LockCount, 0, __ATOMIC_RELEASE);
    return TRUE;
}

NTSTATUS RtlDeleteCriticalSection(void *cs)
{
    memset(cs, 0, sizeof(RTL_CRITICAL_SECTION_NT));
    return STATUS_SUCCESS;
}

BOOL RtlIsCriticalSectionLockedByThread(void *cs)
{
    RTL_CRITICAL_SECTION_NT *c = cs;
    return __atomic_load_n(&c->OwningThread, __ATOMIC_ACQUIRE) ==
           (HANDLE)read_teb_qword(0x48) && c->RecursionCount > 0;
}

/* The x64 PEB exposes the loader's recursive critical section to modules
 * which must avoid re-entering the loader during process attachment. */
static RTL_CRITICAL_SECTION_NT loader_lock;

void LdrpBeginProcessAttach(void)
{
    BYTE *peb = (BYTE *)read_teb_qword(0x60);
    RtlInitializeCriticalSection(&loader_lock);
    *(RTL_CRITICAL_SECTION_NT **)(peb + 0x110) = &loader_lock;
    RtlEnterCriticalSection(&loader_lock);
}

void LdrpEndProcessAttach(void)
{
    RtlLeaveCriticalSection(&loader_lock);
}
