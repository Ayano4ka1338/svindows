const FS_ITEM_ID *ILFindLastID(const FS_ITEM_ID *id)
{
    if (!id) return NULL;
    while (id->Size) {
        if (id->Size < sizeof(id->Size)) return NULL;
        const FS_ITEM_ID *next = fs_next(id);
        if (!next->Size) break;
        id = next;
    }
    return id;
}

BOOL ILRemoveLastID(FS_ITEM_ID *id)
{
    FS_ITEM_ID *last = (FS_ITEM_ID *)ILFindLastID(id);
    if (!last || !last->Size) return FALSE;
    last->Size = 0;
    return TRUE;
}

FS_ITEM_ID *ILCloneFirst(const FS_ITEM_ID *id)
{
    if (!id || (id->Size && id->Size < 2)) return NULL;
    BYTE *copy = CoTaskMemAlloc(id->Size + 2);
    if (!copy) return NULL;
    for (unsigned i = 0; i < id->Size; ++i) copy[i] = ((const BYTE *)id)[i];
    copy[id->Size] = copy[id->Size + 1] = 0;
    return (FS_ITEM_ID *)copy;
}

FS_ITEM_ID *ILCombine(const FS_ITEM_ID *parent, const FS_ITEM_ID *child)
{
    if (!parent || !child) return ILClone(parent ? parent : child);
    unsigned a = ILGetSize(parent), b = ILGetSize(child);
    if (!a || !b || a - 2 > 0xffffffffu - b) return NULL;
    BYTE *copy = CoTaskMemAlloc(a - 2 + b);
    if (!copy) return NULL;
    for (unsigned i = 0; i < a - 2; ++i) copy[i] = ((const BYTE *)parent)[i];
    for (unsigned i = 0; i < b; ++i) copy[a - 2 + i] = ((const BYTE *)child)[i];
    return (FS_ITEM_ID *)copy;
}

BOOL ILIsEqual(const FS_ITEM_ID *a, const FS_ITEM_ID *b)
{
    if (a == b) return TRUE;
    if (!a || !b) return FALSE;
    unsigned size = ILGetSize(a);
    if (size && size == ILGetSize(b) && ILIsParent(a, b, FALSE)) return TRUE;
    WCHAR left[MAX_PATH], right[MAX_PATH];
    return SHGetPathFromIDListW(a, left) && SHGetPathFromIDListW(b, right) &&
           CompareStringOrdinal(left, -1, right, -1, TRUE) == 2;
}

__declspec(dllexport) HRESULT SHGetNameFromIDList(const FS_ITEM_ID *id, DWORD format, WCHAR **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    SHELL_ITEM *item;
    HRESULT status = SHCreateItemFromIDList(id, &iid_shell_item, (void **)&item);
    if (status < 0) return status;
    status = shell_item_name(item, format, out);
    shell_item_release(item);
    return status;
}

__declspec(dllexport) HRESULT SHGetIDListFromObject(SHELL_ITEM *object, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!object) return (HRESULT)0x80070057u;
    SHELL_ITEM *item;
    HRESULT status = object->Vtable->QueryInterface(object, &iid_shell_item, (void **)&item);
    if (status < 0) return status;
    WCHAR *path = NULL;
    status = item->Vtable->GetDisplayName(item, 0x80028000u, &path);
    item->Vtable->Release(item);
    if (status < 0) return status;
    status = SHParseDisplayName(path, NULL, out, 0, NULL);
    CoTaskMemFree(path);
    return status;
}

/* Unlike SHParseDisplayName this also works after a delete or rename. */
FS_ITEM_ID *SHSimpleIDListFromPath(const WCHAR *path)
{
    WCHAR full[MAX_PATH];
    if (!path || !*path) return NULL;
    DWORD length = GetFullPathNameW(path, MAX_PATH, full, NULL);
    if (!length || length >= MAX_PATH) return NULL;
    const WCHAR *leaf = item_basename(full);
    unsigned prefix = (unsigned)(leaf - full);
    FS_ITEM_ID *id = CoTaskMemAlloc((length + 5) * sizeof(WCHAR));
    if (!id) return NULL;
    FS_ITEM_ID *end = prefix ? fs_write_id(id, full, prefix) : id;
    fs_write_id(end, leaf, length - prefix)->Size = 0;
    return id;
}

const FS_ITEM_ID *ILGetNext(const FS_ITEM_ID *id)
{ return id && id->Size >= 2 ? fs_next(id) : NULL; }

const FS_ITEM_ID *ILFindChild(const FS_ITEM_ID *parent, const FS_ITEM_ID *child)
{
    if (!ILIsParent(parent, child, FALSE)) return NULL;
    while (parent->Size) { parent = fs_next(parent); child = fs_next(child); }
    return child;
}

HRESULT SHGetRealIDL(FS_FOLDER *folder, const FS_ITEM_ID *child, FS_ITEM_ID **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!folder || !child) return (HRESULT)0x80070057u;
    SHELL_ITEM *item;
    HRESULT hr = SHCreateShellItem(NULL, folder, child, &item);
    if (hr < 0) return hr;
    FS_ITEM_ID *full = ILCreateFromPathW(item->Path);
    shell_item_release(item);
    if (!full) return E_FAIL;
    *out = ILCloneFirst(ILFindLastID(full));
    ILFree(full);
    return *out ? S_OK : (HRESULT)0x8007000eu;
}
