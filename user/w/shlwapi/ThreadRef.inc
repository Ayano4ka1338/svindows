typedef struct {
    SHELL_UNKNOWN Unknown;
    long *Count;
} SHELL_THREAD_REFERENCE;

static unsigned long thread_ref_add(SHELL_UNKNOWN *object)
{
    SHELL_THREAD_REFERENCE *reference = (SHELL_THREAD_REFERENCE *)object;
    return __atomic_add_fetch(reference->Count, 1, __ATOMIC_RELAXED);
}

static unsigned long thread_ref_release(SHELL_UNKNOWN *object)
{
    SHELL_THREAD_REFERENCE *reference = (SHELL_THREAD_REFERENCE *)object;
    unsigned long count = __atomic_sub_fetch(reference->Count, 1, __ATOMIC_ACQ_REL);
    if (!count) CoTaskMemFree(reference);
    return count;
}

static long thread_ref_query(SHELL_UNKNOWN *object, const SHELL_IID *iid, void **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!iid || !shell_same_iid(iid, &shell_assoc_unknown)) return (long)0x80004002u;
    thread_ref_add(object);
    *out = object;
    return 0;
}

static const SHELL_UNKNOWN_VTABLE shell_thread_ref_methods = {
    thread_ref_query, thread_ref_add, thread_ref_release
};

__declspec(dllexport) long SHCreateThreadRef(long *count, SHELL_UNKNOWN **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!count) return (long)0x80004003u;
    SHELL_THREAD_REFERENCE *reference = CoTaskMemAlloc(sizeof(*reference));
    if (!reference) return (long)0x8007000eu;
    reference->Unknown.Methods = &shell_thread_ref_methods;
    reference->Count = count;
    *count = 1;
    *out = &reference->Unknown;
    return 0;
}

__declspec(dllimport) unsigned long TlsAlloc(void);
__declspec(dllimport) int TlsFree(unsigned long);
__declspec(dllimport) void *TlsGetValue(unsigned long);
__declspec(dllimport) int TlsSetValue(unsigned long, void *);

static unsigned long shell_thread_ref_slot = 0xffffffffu;

__declspec(dllexport) long SHSetThreadRef(SHELL_UNKNOWN *reference)
{
    unsigned long slot = __atomic_load_n(&shell_thread_ref_slot, __ATOMIC_ACQUIRE);
    if (slot == 0xffffffffu) {
        if (!reference) return 0;
        unsigned long fresh = TlsAlloc();
        if (fresh == 0xffffffffu) return (long)0x8007000eu;
        if (__atomic_compare_exchange_n(&shell_thread_ref_slot, &slot, fresh,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            slot = fresh;
        else TlsFree(fresh);
    }
    return TlsSetValue(slot, reference) ? 0 : (long)0x80004005u;
}

__declspec(dllexport) long SHGetThreadRef(SHELL_UNKNOWN **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    unsigned long slot = __atomic_load_n(&shell_thread_ref_slot, __ATOMIC_ACQUIRE);
    SHELL_UNKNOWN *reference = slot == 0xffffffffu ? 0 : TlsGetValue(slot);
    if (!reference) return (long)0x80004005u;
    reference->Methods->AddRef(reference);
    *out = reference;
    return 0;
}
