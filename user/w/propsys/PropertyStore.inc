typedef struct { uint32_t guid[4], id; } PROPERTY_KEY;
typedef struct STORE STORE;
typedef struct {
    HRESULT (*Query)(STORE *, const void *, void **);
    ULONG (*AddRef)(STORE *);
    ULONG (*Release)(STORE *);
    HRESULT (*GetCount)(STORE *, ULONG *);
    HRESULT (*GetAt)(STORE *, ULONG, PROPERTY_KEY *);
    HRESULT (*GetValue)(STORE *, const PROPERTY_KEY *, PROPVARIANT *);
    HRESULT (*SetValue)(STORE *, const PROPERTY_KEY *, const PROPVARIANT *);
    HRESULT (*Commit)(STORE *);
} STORE_METHODS;

typedef struct STORE_ENTRY {
    struct STORE_ENTRY *next;
    ULONG refs;
    PROPERTY_KEY key;
    PROPVARIANT value;
} STORE_ENTRY;
struct STORE {
    const STORE_METHODS *methods;
    ULONG refs, count;
    STORE_ENTRY *head;
    unsigned char busy;
};

static void store_enter(STORE *s)
{ while (__atomic_test_and_set(&s->busy, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void store_leave(STORE *s)
{ __atomic_clear(&s->busy, __ATOMIC_RELEASE); }

static void entry_release(STORE_ENTRY *p)
{
    if (p && !__atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL)) {
        PropVariantClear(&p->value);
        HeapFree(GetProcessHeap(), 0, p);
    }
}

static ULONG store_addref(STORE *s)
{ return __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED); }

static ULONG store_release(STORE *s)
{
    ULONG n = __atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    if (!n) {
        while (s->head) {
            STORE_ENTRY *p = s->head;
            s->head = p->next;
            entry_release(p);
        }
        HeapFree(GetProcessHeap(), 0, s);
    }
    return n;
}

static int store_equal(const void *a, const void *b, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        if (((const uint8_t *)a)[i] != ((const uint8_t *)b)[i]) return 0;
    return 1;
}

static HRESULT store_query(STORE *s, const void *iid, void **out)
{
    static const uint8_t unknown[16] = {0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
    static const uint8_t property_store[16] = {
        0x55,0x00,0x6d,0x88,0xf2,0x8c,0x46,0x44,0x8d,0x02,0xcd,0xba,0x1d,0xbd,0xcf,0x99};
    if (!out) return (HRESULT)0x80004003u;
    *out = NULL;
    if (!iid || (!store_equal(iid, unknown, 16) && !store_equal(iid, property_store, 16)))
        return (HRESULT)0x80004002u;
    store_addref(s);
    *out = s;
    return S_OK;
}

static HRESULT store_count(STORE *s, ULONG *out)
{
    if (!out) return E_INVALIDARG;
    store_enter(s);
    *out = s->count;
    store_leave(s);
    return S_OK;
}

static HRESULT store_at(STORE *s, ULONG index, PROPERTY_KEY *key)
{
    if (!key) return E_INVALIDARG;
    store_enter(s);
    STORE_ENTRY *p = s->head;
    while (p && index--) p = p->next;
    if (p) *key = p->key;
    store_leave(s);
    return p ? S_OK : E_INVALIDARG;
}

static STORE_ENTRY **store_find(STORE *s, const PROPERTY_KEY *key)
{
    STORE_ENTRY **link = &s->head;
    while (*link && !store_equal(&(*link)->key, key, sizeof(*key))) link = &(*link)->next;
    return link;
}

static HRESULT store_get(STORE *s, const PROPERTY_KEY *key, PROPVARIANT *out)
{
    if (!out || !key) return E_INVALIDARG;
    pv_init(out, VT_EMPTY);
    store_enter(s);
    STORE_ENTRY *p = *store_find(s, key);
    if (p) __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
    store_leave(s);
    /* Copying an interface calls AddRef and can reenter this store. */
    HRESULT hr = p ? PropVariantCopy(out, &p->value) : S_OK;
    entry_release(p);
    return hr;
}

static HRESULT store_set(STORE *s, const PROPERTY_KEY *key, const PROPVARIANT *value)
{
    if (!key || !value || (value->vt & 0x4000)) return E_INVALIDARG;
    STORE_ENTRY *fresh = NULL;
    if (value->vt != VT_EMPTY) {
        fresh = HeapAlloc(GetProcessHeap(), 8, sizeof(*fresh));
        if (!fresh) return E_OUTOFMEMORY;
        fresh->refs = 1;
        fresh->key = *key;
        HRESULT hr = PropVariantCopy(&fresh->value, value);
        if (hr < 0) { HeapFree(GetProcessHeap(), 0, fresh); return hr; }
    }
    store_enter(s);
    STORE_ENTRY **link = store_find(s, key), *old = *link;
    if (old) { *link = old->next; --s->count; }
    if (fresh) { fresh->next = *link; *link = fresh; ++s->count; }
    store_leave(s);
    entry_release(old);
    return S_OK;
}

static HRESULT store_commit(STORE *s)
{ (void)s; return S_OK; /* Memory stores publish each write immediately. */ }

HRESULT PSCreateMemoryPropertyStore(const void *iid, void **out)
{
    static const STORE_METHODS methods = {store_query, store_addref, store_release,
        store_count, store_at, store_get, store_set, store_commit};
    if (!out) return (HRESULT)0x80004003u;
    *out = NULL;
    STORE *s = HeapAlloc(GetProcessHeap(), 8, sizeof(*s));
    if (!s) return E_OUTOFMEMORY;
    s->methods = &methods;
    s->refs = 1;
    HRESULT hr = store_query(s, iid, out);
    store_release(s);
    return hr;
}
