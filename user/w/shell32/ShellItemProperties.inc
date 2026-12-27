/* One COM identity and one vtable prefix for IUnknown, IShellItem and
 * IShellItem2, following Wine dlls/shell32/shellitem.c (ShellItem2_Vtbl).
 * Property reads use the Svindows filesystem and propsys. */
typedef struct {
    SHELL_ITEM_VTABLE base;
    HRESULT (*store)(SHELL_ITEM *, DWORD, const SHELL_GUID *, void **);
    HRESULT (*store_with_creator)(SHELL_ITEM *, DWORD, void *, const SHELL_GUID *, void **);
    HRESULT (*store_keys)(SHELL_ITEM *, const WINDOW_KEY *, UINT, DWORD, const SHELL_GUID *, void **);
    HRESULT (*descriptions)(SHELL_ITEM *, const WINDOW_KEY *, const SHELL_GUID *, void **);
    HRESULT (*update)(SHELL_ITEM *, void *);
    HRESULT (*get)(SHELL_ITEM *, const WINDOW_KEY *, WINDOW_VALUE *);
    HRESULT (*clsid)(SHELL_ITEM *, const WINDOW_KEY *, SHELL_GUID *);
    HRESULT (*time)(SHELL_ITEM *, const WINDOW_KEY *, void *);
    HRESULT (*integer)(SHELL_ITEM *, const WINDOW_KEY *, LONG *);
    HRESULT (*string)(SHELL_ITEM *, const WINDOW_KEY *, WCHAR **);
    HRESULT (*uint32)(SHELL_ITEM *, const WINDOW_KEY *, DWORD *);
    HRESULT (*uint64)(SHELL_ITEM *, const WINDOW_KEY *, UINT_PTR *);
    HRESULT (*boolean)(SHELL_ITEM *, const WINDOW_KEY *, BOOL *);
} ITEM_PROPERTIES;

static const WINDOW_KEY item_keys[] = {
    {{0xb725f130,0x47ef,0x101a,{0xa5,0xf1,2,0x60,0x8c,0x9e,0xeb,0xac}},10}, /* ItemNameDisplay */
    {{0xb725f130,0x47ef,0x101a,{0xa5,0xf1,2,0x60,0x8c,0x9e,0xeb,0xac}},13}, /* FileAttributes */
    {{0xe3e0584c,0xb788,0x4a5a,{0xbb,0x20,0x7f,0x5a,0x44,0xc9,0xac,0xdd}},7}, /* ItemPathDisplay */
    {{0x9f4c2855,0x9f79,0x4b39,{0xa8,0xd0,0xe1,0xd4,0x2d,0xe1,0xd5,0xf3}},5} /* AppUserModel.ID */
};

__declspec(dllimport) DWORD GetPrivateProfileStringW(const WCHAR *, const WCHAR *,
    const WCHAR *, WCHAR *, DWORD, const WCHAR *);
__declspec(dllimport) HRESULT PropVariantToUInt32(const WINDOW_VALUE *, DWORD *);
__declspec(dllimport) HRESULT PropVariantToInt32(const WINDOW_VALUE *, LONG *);
__declspec(dllimport) HRESULT PropVariantToBoolean(const WINDOW_VALUE *, BOOL *);
__declspec(dllimport) HRESULT PropVariantToUInt64(const WINDOW_VALUE *, UINT_PTR *);

static HRESULT item_update(SHELL_ITEM *item, void *ctx)
{
    (void)ctx;
    DWORD attrs = GetFileAttributesW(item->Path);
    if (attrs == (DWORD)-1) return (HRESULT)0x80070002u;
    item->Attributes = 0x40000000u | ((attrs & 0x10) ? 0x20000000u : 0);
    return S_OK;
}

static HRESULT item_property(SHELL_ITEM *item, const WINDOW_KEY *key, WINDOW_VALUE *out)
{
    if (!key || !out) return SHELL_E_POINTER;
    *out = (WINDOW_VALUE){0};
    for (unsigned i = 0; i < sizeof(item_keys)/sizeof(*item_keys); ++i) {
        if (key->id != item_keys[i].id || !equal_guid(&key->format, &item_keys[i].format)) continue;
        if (i == 1) {
            DWORD attrs = GetFileAttributesW(item->Path);
            if (attrs == (DWORD)-1) return (HRESULT)0x80070002u;
            out->type = 19; /* VT_UI4 */
            out->value.storage[0] = attrs;
            return S_OK;
        }
        WINDOW_VALUE text = {31};
        WCHAR id[130];
        if (i == 3) {
            if (!(item->Attributes & 0x20000000u)) break;
            WCHAR ini[MAX_PATH];
            unsigned n = 0;
            while (item->Path[n]) ++n;
            static const WCHAR suffix[] = L"\\desktop.ini";
            if (n + sizeof(suffix)/sizeof(*suffix) > MAX_PATH) break;
            copy_path(ini, item->Path);
            copy_path(ini + n, suffix);
            DWORD length = GetPrivateProfileStringW(L".ShellClassInfo", L"AppUserModelID",
                                                    L"", id, 130, ini);
            if (!length || length > 128) break;
            text.value.text = id;
        } else text.value.text = i == 0 ? item_basename(item->Path) : item->Path;
        return PropVariantCopy(out, &text);
    }
    return (HRESULT)0x80070490u;
}

static HRESULT item_store_keys(SHELL_ITEM *item, const WINDOW_KEY *keys, UINT count,
                               DWORD flags, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!iid || (count && !keys)) return (HRESULT)0x80070057u;
    if (flags & ~0x49u) return SHELL_E_NOTIMPL;
    WINDOW_STORE *store;
    HRESULT hr = PSCreateMemoryPropertyStore(&iid_property_store, (void **)&store);
    if (hr < 0) return hr;
    for (UINT i = 0; i < count; ++i) {
        WINDOW_VALUE value;
        hr = item_property(item, &keys[i], &value);
        if (hr == (HRESULT)0x80070490u) { hr = S_OK; continue; }
        if (hr < 0) break;
        hr = store->methods->Set(store, &keys[i], &value);
        PropVariantClear(&value);
        if (hr < 0) break;
    }
    if (hr >= 0) hr = store->methods->Query(store, iid, out);
    release_window_store(store);
    return hr;
}

static HRESULT item_store(SHELL_ITEM *item, DWORD flags, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (flags == 4) {
        WINDOW_STORE *store;
        HRESULT hr = temporary_store(item, &store);
        if (hr < 0) return hr;
        hr = store->methods->Query(store, iid, out);
        release_window_store(store);
        return hr;
    }
    return item_store_keys(item, item_keys, sizeof(item_keys)/sizeof(*item_keys), flags, iid, out);
}

static HRESULT item_store_create(SHELL_ITEM *item, DWORD flags, void *creator,
                                 const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    return creator ? SHELL_E_NOTIMPL : item_store(item, flags, iid, out);
}

static HRESULT item_descriptions(SHELL_ITEM *item, const WINDOW_KEY *key,
                                 const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    return SHELL_E_NOTIMPL;
}

#define ITEM_CONVERT(name, type, convert) \
static HRESULT name(SHELL_ITEM *item, const WINDOW_KEY *key, type *out) \
{ \
    if (!out) return SHELL_E_POINTER; \
    *out = 0; \
    WINDOW_VALUE value; \
    HRESULT hr = item_property(item, key, &value); \
    if (hr < 0) return hr; \
    hr = convert(&value, out); \
    PropVariantClear(&value); \
    return hr; \
}
ITEM_CONVERT(item_int, LONG, PropVariantToInt32)
ITEM_CONVERT(item_string, WCHAR *, PropVariantToStringAlloc)
ITEM_CONVERT(item_uint, DWORD, PropVariantToUInt32)
ITEM_CONVERT(item_uint64, UINT_PTR, PropVariantToUInt64)
ITEM_CONVERT(item_bool, BOOL, PropVariantToBoolean)
#undef ITEM_CONVERT

static HRESULT item_clsid(SHELL_ITEM *item, const WINDOW_KEY *key, SHELL_GUID *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = (SHELL_GUID){0};
    WCHAR *text;
    HRESULT hr = item_string(item, key, &text);
    if (hr < 0) return hr;
    hr = CLSIDFromString(text, out);
    CoTaskMemFree(text);
    return hr;
}

static HRESULT item_filetime(SHELL_ITEM *item, const WINDOW_KEY *key, void *out)
{
    if (!out) return SHELL_E_POINTER;
    WINDOW_VALUE value;
    HRESULT hr = item_property(item, key, &value);
    if (hr < 0) return hr;
    if (value.type == 64) __builtin_memcpy(out, value.value.storage, 8);
    else hr = (HRESULT)0x80020005u;
    PropVariantClear(&value);
    return hr;
}

static const SHELL_ITEM_VTABLE *item_methods(void)
{
    static const ITEM_PROPERTIES methods = {
        {shell_item_query, shell_item_add_ref, shell_item_release, shell_item_bind,
         shell_item_parent, shell_item_name, shell_item_attributes, shell_item_compare},
        item_store, item_store_create, item_store_keys, item_descriptions, item_update,
        item_property, item_clsid, item_filetime, item_int, item_string, item_uint,
        item_uint64, item_bool
    };
    return &methods.base;
}

/* Return the closest ancestor with an explicit AppUserModelID. */
HRESULT GetAppIDRoot(SHELL_ITEM *source, const SHELL_GUID *iid, void **out, WINDOW_VALUE *id)
{
    if (!out || !id) return SHELL_E_POINTER;
    *out = NULL;
    *id = (WINDOW_VALUE){0};
    if (!source || !iid) return (HRESULT)0x80070057u;
    SHELL_ITEM *item;
    HRESULT hr = source->Vtable->QueryInterface(source, &iid_shell_item, (void **)&item);
    if (hr < 0) return hr;
    for (unsigned depth = 0; depth < MAX_PATH; ++depth) {
        SHELL_ITEM *extended;
        hr = item->Vtable->QueryInterface(item, &iid_shell_item2, (void **)&extended);
        if (hr >= 0) {
            const ITEM_PROPERTIES *vt = (const ITEM_PROPERTIES *)extended->Vtable;
            hr = vt->get(extended, &item_keys[3], id);
            if ((hr < 0 || !id->type) && extended->Vtable == item_methods() &&
                __atomic_load_n(&extended->temporary, __ATOMIC_ACQUIRE)) {
                PropVariantClear(id);
                hr = SHGetTemporaryPropertyForItem(extended, &item_keys[3], id);
            }
            if (hr >= 0 && id->type == 31 && id->value.text && *id->value.text) {
                hr = vt->base.QueryInterface(extended, iid, out);
                vt->base.Release(extended);
                item->Vtable->Release(item);
                if (hr < 0) PropVariantClear(id);
                return hr;
            }
            PropVariantClear(id);
            vt->base.Release(extended);
        }
        SHELL_ITEM *parent = NULL;
        hr = item->Vtable->GetParent(item, &parent);
        item->Vtable->Release(item);
        if (hr < 0 || !parent) return hr < 0 ? hr : (HRESULT)0x80070490u;
        item = parent;
    }
    item->Vtable->Release(item);
    return (HRESULT)0x80070490u;
}
