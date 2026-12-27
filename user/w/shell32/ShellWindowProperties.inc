typedef struct { SHELL_GUID format; DWORD id; } WINDOW_KEY;
typedef struct {
    USHORT type, reserved[3];
    union { const WCHAR *text; UINT_PTR storage[2]; } value;
} WINDOW_VALUE;
typedef struct WINDOW_STORE WINDOW_STORE;
struct WINDOW_STORE {
    const struct {
        HRESULT (*Query)(WINDOW_STORE *, const SHELL_GUID *, void **);
        DWORD (*AddRef)(WINDOW_STORE *);
        DWORD (*Release)(WINDOW_STORE *);
        HRESULT (*Count)(WINDOW_STORE *, DWORD *);
        HRESULT (*At)(WINDOW_STORE *, DWORD, WINDOW_KEY *);
        HRESULT (*Get)(WINDOW_STORE *, const WINDOW_KEY *, WINDOW_VALUE *);
        HRESULT (*Set)(WINDOW_STORE *, const WINDOW_KEY *, const WINDOW_VALUE *);
        HRESULT (*Commit)(WINDOW_STORE *);
    } *methods;
};

__declspec(dllimport) HRESULT PSCreateMemoryPropertyStore(const SHELL_GUID *, void **);
__declspec(dllimport) void *SvUserWindowStore(HWND, void *, void (*)(void *));
static const SHELL_GUID iid_property_store = {0x886d0055,0x8cf2,0x4446,
    {0x8d,0x02,0xcd,0xba,0x1d,0xbd,0xcf,0x99}};

static void release_window_store(void *object)
{
    WINDOW_STORE *store = object;
    store->methods->Release(store);
}

__declspec(dllexport) HRESULT SHGetPropertyStoreForWindow(HWND hwnd, const SHELL_GUID *iid,
                                                         void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!iid) return (HRESULT)0x80070057u;
    DWORD thread = GetWindowThreadProcessId(hwnd, NULL);
    if (!thread) return (HRESULT)0x80070578u;
    if (thread != GetCurrentThreadId()) return (HRESULT)0x80070005u;
    WINDOW_STORE *store = SvUserWindowStore(hwnd, NULL, NULL);
    if (!store) {
        void *candidate;
        HRESULT hr = PSCreateMemoryPropertyStore(&iid_property_store, &candidate);
        if (hr < 0) return hr;
        store = SvUserWindowStore(hwnd, candidate, release_window_store);
        if (store != candidate) release_window_store(candidate);
        if (!store) return (HRESULT)0x8007000eu;
    }
    return store->methods->Query(store, iid, out);
}

HRESULT SetWindowRelaunchProperties(HWND hwnd, const WCHAR *app_id, const WCHAR *command,
                                    const WCHAR *icon, const WCHAR *display_name)
{
    WINDOW_STORE *store;
    HRESULT hr = SHGetPropertyStoreForWindow(hwnd, &iid_property_store, (void **)&store);
    if (hr < 0) return hr;
    WINDOW_KEY key = {{0x9f4c2855,0x9f79,0x4b39,{0xa8,0xd0,0xe1,0xd4,0x2d,0xe1,0xd5,0xf3}},2};
    const WCHAR *values[] = {command, icon, display_name, app_id};
    for (unsigned i = 0; i < 4; ++i) {
        key.id = 2 + i;
        WINDOW_VALUE value = {0};
        if (values[i]) { value.type = 31; value.value.text = values[i]; }
        hr = store->methods->Set(store, &key, &value);
        if (hr < 0) break;
    }
    if (hr >= 0) hr = store->methods->Commit(store);
    store->methods->Release(store);
    return hr;
}

/* The store belongs to the interface instance, even when two instances
 * refer to the same filesystem object. */
static HRESULT temporary_store(SHELL_ITEM *item, WINDOW_STORE **out)
{
    if (!item) return SHELL_E_POINTER;
    if (item->Vtable != item_methods()) {
        /* Ask external providers for IShellItem2::GetPropertyStore. */
        typedef struct {
            SHELL_ITEM_VTABLE base;
            HRESULT (*GetPropertyStore)(SHELL_ITEM *, DWORD, const SHELL_GUID *, void **);
        } ITEM2_VTABLE;
        SHELL_ITEM *extended;
        HRESULT hr = item->Vtable->QueryInterface(item, &iid_shell_item2, (void **)&extended);
        if (hr < 0) return hr;
        const ITEM2_VTABLE *vt = (const ITEM2_VTABLE *)extended->Vtable;
        hr = vt->GetPropertyStore(extended, 4 /* GPS_TEMPORARY */, &iid_property_store,
                                  (void **)out);
        extended->Vtable->Release(extended);
        return hr;
    }
    WINDOW_STORE *store = __atomic_load_n(&item->temporary, __ATOMIC_ACQUIRE);
    if (!store) {
        WINDOW_STORE *created;
        HRESULT hr = PSCreateMemoryPropertyStore(&iid_property_store, (void **)&created);
        if (hr < 0) return hr;
        if (__atomic_compare_exchange_n(&item->temporary, &store, created, FALSE,
                                        __ATOMIC_RELEASE, __ATOMIC_ACQUIRE))
            store = created;
        else release_window_store(created);
    }
    store->methods->AddRef(store);
    *out = store;
    return S_OK;
}

__declspec(dllexport) HRESULT SHGetTemporaryPropertyForItem(SHELL_ITEM *item,
    const WINDOW_KEY *key, WINDOW_VALUE *value)
{
    if (!key || !value) return SHELL_E_POINTER;
    *value = (WINDOW_VALUE){0};
    WINDOW_STORE *store;
    HRESULT hr = temporary_store(item, &store);
    if (hr < 0) return hr;
    hr = store->methods->Get(store, key, value);
    release_window_store(store);
    return hr;
}

__declspec(dllexport) HRESULT SHSetTemporaryPropertyForItem(SHELL_ITEM *item,
    const WINDOW_KEY *key, const WINDOW_VALUE *value)
{
    if (!key || !value) return SHELL_E_POINTER;
    WINDOW_STORE *store;
    HRESULT hr = temporary_store(item, &store);
    if (hr < 0) return hr;
    hr = store->methods->Set(store, key, value);
    release_window_store(store);
    return hr;
}
