typedef struct SHELL_ITEM_ARRAY SHELL_ITEM_ARRAY;
typedef struct {
    HRESULT (*Query)(SHELL_ITEM_ARRAY *, const SHELL_GUID *, void **);
    DWORD (*AddRef)(SHELL_ITEM_ARRAY *);
    DWORD (*Release)(SHELL_ITEM_ARRAY *);
    HRESULT (*Bind)(SHELL_ITEM_ARRAY *, void *, const SHELL_GUID *, const SHELL_GUID *, void **);
    HRESULT (*GetPropertyStore)(SHELL_ITEM_ARRAY *, DWORD, const SHELL_GUID *, void **);
    HRESULT (*GetPropertyDescriptionList)(SHELL_ITEM_ARRAY *, const void *, const SHELL_GUID *, void **);
    HRESULT (*GetAttributes)(SHELL_ITEM_ARRAY *, DWORD, DWORD, DWORD *);
    HRESULT (*GetCount)(SHELL_ITEM_ARRAY *, DWORD *);
    HRESULT (*GetItemAt)(SHELL_ITEM_ARRAY *, DWORD, SHELL_ITEM **);
    HRESULT (*EnumItems)(SHELL_ITEM_ARRAY *, void **);
} SHELL_ITEM_ARRAY_METHODS;

struct SHELL_ITEM_ARRAY {
    const SHELL_ITEM_ARRAY_METHODS *Methods;
    DWORD References, Count;
    SHELL_ITEM *Items[];
};

static const SHELL_GUID iid_shell_item_array = {0xb63ea76d, 0x1f85, 0x456f,
    {0xa1,0x9c,0x48,0x15,0x9e,0xfa,0x85,0x8b}};

static DWORD shell_array_retain(SHELL_ITEM_ARRAY *array)
{
    return __atomic_add_fetch(&array->References, 1, __ATOMIC_RELAXED);
}

static DWORD shell_array_release(SHELL_ITEM_ARRAY *array)
{
    DWORD count = __atomic_sub_fetch(&array->References, 1, __ATOMIC_ACQ_REL);
    if (!count) {
        for (DWORD i = 0; i < array->Count; ++i)
            array->Items[i]->Vtable->Release(array->Items[i]);
        CoTaskMemFree(array);
    }
    return count;
}

static HRESULT shell_array_query(SHELL_ITEM_ARRAY *array, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!equal_guid(iid, &iid_unknown) && !equal_guid(iid, &iid_shell_item_array))
        return SHELL_E_NOINTERFACE;
    shell_array_retain(array);
    *out = array;
    return S_OK;
}

static HRESULT shell_array_enum(SHELL_ITEM_ARRAY *array, void **out)
{
    (void)array;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    return SHELL_E_NOTIMPL;
}

static HRESULT shell_array_bind(SHELL_ITEM_ARRAY *array, void *ctx,
    const SHELL_GUID *handler, const SHELL_GUID *iid, void **out)
{
    (void)ctx; (void)handler; (void)iid;
    return shell_array_enum(array, out);
}

static HRESULT shell_array_store(SHELL_ITEM_ARRAY *array, DWORD flags,
    const SHELL_GUID *iid, void **out)
{
    (void)flags; (void)iid;
    return shell_array_enum(array, out);
}

static HRESULT shell_array_descriptions(SHELL_ITEM_ARRAY *array, const void *key,
    const SHELL_GUID *iid, void **out)
{
    (void)key; (void)iid;
    return shell_array_enum(array, out);
}

static HRESULT shell_array_attributes(SHELL_ITEM_ARRAY *array, DWORD flags,
    DWORD mask, DWORD *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = 0;
    DWORD operation = flags & 3;
    if ((operation != 1 && operation != 2) || flags & ~7u)
        return (HRESULT)0x80070057u;
    DWORD combined = operation == 1 && array->Count ? mask : 0;
    for (DWORD i = 0; i < array->Count; ++i) {
        DWORD attributes;
        SHELL_ITEM *item = array->Items[i];
        HRESULT status = item->Vtable->GetAttributes(item, mask, &attributes);
        if (status < 0) return status;
        if (operation == 1) combined &= attributes;
        else combined |= attributes;
    }
    *out = combined;
    return S_OK;
}

static HRESULT shell_array_count(SHELL_ITEM_ARRAY *array, DWORD *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = array->Count;
    return S_OK;
}

static HRESULT shell_array_item(SHELL_ITEM_ARRAY *array, DWORD index, SHELL_ITEM **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (index >= array->Count) return (HRESULT)0x80070057u;
    SHELL_ITEM *item = array->Items[index];
    item->Vtable->AddRef(item);
    *out = item;
    return S_OK;
}

static const SHELL_ITEM_ARRAY_METHODS shell_array_methods = {
    shell_array_query, shell_array_retain, shell_array_release, shell_array_bind,
    shell_array_store, shell_array_descriptions, shell_array_attributes,
    shell_array_count, shell_array_item, shell_array_enum
};

static SHELL_ITEM_ARRAY *shell_array_allocate(DWORD count)
{
    SHELL_ITEM_ARRAY *array = CoTaskMemAlloc(sizeof(*array) +
        (unsigned long long)count * sizeof(*array->Items));
    if (array) {
        array->Methods = &shell_array_methods;
        array->References = 1;
        array->Count = 0;
    }
    return array;
}

__declspec(dllexport) HRESULT SHCreateShellItemArrayFromIDLists(DWORD count,
    const FS_ITEM_ID *const *items, SHELL_ITEM_ARRAY **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (count && !items) return (HRESULT)0x80070057u;
    SHELL_ITEM_ARRAY *array = shell_array_allocate(count);
    if (!array) return (HRESULT)0x8007000eu;
    while (array->Count < count) {
        void *item;
        HRESULT status = SHCreateItemFromIDList(items[array->Count], &iid_shell_item, &item);
        if (status < 0) {
            shell_array_release(array);
            return status;
        }
        array->Items[array->Count++] = item;
    }
    *out = array;
    return S_OK;
}

__declspec(dllexport) HRESULT SHCreateShellItemArrayFromShellItem(SHELL_ITEM *item,
    const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!item) return (HRESULT)0x80070057u;
    SHELL_ITEM_ARRAY *array = shell_array_allocate(1);
    if (!array) return (HRESULT)0x8007000eu;
    item->Vtable->AddRef(item);
    array->Items[array->Count++] = item;
    HRESULT status = shell_array_query(array, iid, out);
    shell_array_release(array);
    return status;
}
