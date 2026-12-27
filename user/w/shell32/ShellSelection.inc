__declspec(dllexport) HRESULT SHCreateShellItemArray(const FS_ITEM_ID *parent, FS_FOLDER *folder,
    UINT count, const FS_ITEM_ID *const *items, SHELL_ITEM_ARRAY **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (count && !items) return (HRESULT)0x80070057u;
    SHELL_ITEM_ARRAY *array = shell_array_allocate(count);
    if (!array) return (HRESULT)0x8007000eu;
    while (array->Count < count) {
        SHELL_ITEM *item;
        HRESULT hr = SHCreateShellItem(parent, folder, items[array->Count], &item);
        if (hr < 0) { shell_array_release(array); return hr; }
        array->Items[array->Count++] = item;
    }
    *out = array;
    return S_OK;
}

__declspec(dllexport) HRESULT SHGetKnownFolderItem(const SHELL_GUID *id, DWORD flags,
    HANDLE token, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    WCHAR *path;
    HRESULT hr = SHGetKnownFolderPath(id, flags, token, &path);
    if (hr < 0) return hr;
    hr = SHCreateItemFromParsingName(path, NULL, iid, out);
    CoTaskMemFree(path);
    return hr;
}

__declspec(dllexport) HRESULT SHGetItemFromObject(SHELL_PROCESS_REFERENCE *object,
                                                   const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!object || !iid) return (HRESULT)0x80070057u;
    SHELL_ITEM *item;
    HRESULT hr = object->Methods->Query(object, &iid_shell_item, (void **)&item);
    if (hr < 0) return hr;
    hr = item->Vtable->QueryInterface(item, iid, out);
    item->Vtable->Release(item);
    return hr;
}

__declspec(dllimport) void ReleaseStgMedium(SHELL_MEDIUM *);

/* Clipboard offsets are supplied by another component. Bound each walk
 * before passing an ITEMIDLIST to the normal namespace helpers. */
static const FS_ITEM_ID *selection_id(const DWORD *data, DWORD size, DWORD index)
{
    DWORD offset = data[index + 1];
    if (offset < (data[0] + 2) * sizeof(DWORD) || (offset & 1)) return NULL;
    const BYTE *base = (const BYTE *)data;
    DWORD pos = offset;
    while (pos <= size - 2) {
        USHORT length = *(const USHORT *)(base + pos);
        if (!length) return (const FS_ITEM_ID *)(base + offset);
        if ((length & 1) || length < 4 || length > size - pos) return NULL;
        pos += length;
    }
    return NULL;
}

static HRESULT selection_array(const DWORD *data, DWORD bytes, SHELL_ITEM_ARRAY **out)
{
    if (bytes < 8 || data[0] > bytes / 4 - 2) return (HRESULT)0x8007000du;
    const FS_ITEM_ID *parent = selection_id(data, bytes, 0);
    if (!parent) return (HRESULT)0x8007000du;
    SHELL_ITEM_ARRAY *array = shell_array_allocate(data[0]);
    if (!array) return (HRESULT)0x8007000eu;
    while (array->Count < data[0]) {
        const FS_ITEM_ID *child = selection_id(data, bytes, array->Count + 1);
        SHELL_ITEM *item;
        HRESULT hr = child ? SHCreateShellItem(parent->Size ? parent : NULL, NULL, child, &item)
                           : (HRESULT)0x8007000du;
        if (hr < 0) { shell_array_release(array); return hr; }
        array->Items[array->Count++] = item;
    }
    *out = array;
    return S_OK;
}

__declspec(dllexport) HRESULT SHCreateShellItemArrayFromDataObject(SHELL_DATA_OBJECT *data,
    const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!data || !iid) return (HRESULT)0x80070057u;
    SHELL_FORMAT format = {(USHORT)RegisterClipboardFormatW(L"Shell IDList Array"), NULL, 1, -1, 1};
    if (!format.Format) return E_FAIL;
    SHELL_MEDIUM medium = {0};
    HRESULT hr = data->Methods->GetData(data, &format, &medium);
    if (hr < 0) return hr;
    unsigned long long bytes = medium.Tymed == 1 ? GlobalSize(medium.Memory) : 0;
    const DWORD *payload = bytes && bytes <= 0xffffffffu ? GlobalLock(medium.Memory) : NULL;
    SHELL_ITEM_ARRAY *array = NULL;
    hr = payload ? selection_array(payload, (DWORD)bytes, &array) : (HRESULT)0x80040069u;
    if (payload) GlobalUnlock(medium.Memory);
    ReleaseStgMedium(&medium);
    if (hr < 0) return hr;
    hr = shell_array_query(array, iid, out);
    shell_array_release(array);
    return hr;
}

__declspec(dllexport) HRESULT SHGetItemFromDataObject(SHELL_DATA_OBJECT *data, DWORD flags,
    const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    SHELL_ITEM_ARRAY *array;
    HRESULT hr = SHCreateShellItemArrayFromDataObject(data, &iid_shell_item_array, (void **)&array);
    if (hr < 0) return hr;
    if (!array->Count || (array->Count > 1 && (flags & 8))) hr = E_FAIL;
    else hr = array->Items[0]->Vtable->QueryInterface(array->Items[0], iid, out);
    shell_array_release(array);
    return hr;
}

HRESULT SHDoDragDropWithPreferredEffect(HWND owner, void *source, SHELL_DATA_OBJECT *data,
                                        DWORD allowed, DWORD *result)
{
    if (result) *result = 0;
    if (!data) return (HRESULT)0x80070057u;
    SHELL_FORMAT format = {(USHORT)RegisterClipboardFormatW(L"Preferred DropEffect"), NULL, 1, -1, 1};
    SHELL_MEDIUM medium = {0};
    if (format.Format && data->Methods->GetData(data, &format, &medium) >= 0) {
        if (medium.Tymed == 1 && GlobalSize(medium.Memory) >= sizeof(DWORD)) {
            const DWORD *preferred = GlobalLock(medium.Memory);
            if (preferred) {
                if (allowed & *preferred) allowed &= *preferred;
                GlobalUnlock(medium.Memory);
            }
        }
        ReleaseStgMedium(&medium);
    }
    DWORD effect = 0;
    return SHDoDragDrop(owner, data, source, allowed, result ? result : &effect);
}
