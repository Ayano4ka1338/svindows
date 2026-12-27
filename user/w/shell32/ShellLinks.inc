/* IShellLinkW is queried explicitly because Explorer also passes objects
 * exposing IUnknown through a different interface pointer. */
typedef struct SHELL_LINK SHELL_LINK;
struct SHELL_LINK {
    const struct {
        HRESULT (*Query)(SHELL_LINK *, const SHELL_GUID *, void **);
        DWORD (*AddRef)(SHELL_LINK *);
        DWORD (*Release)(SHELL_LINK *);
        HRESULT (*GetPath)(SHELL_LINK *, WCHAR *, int, void *, DWORD);
    } *methods;
};

HRESULT GetAppPathFromLink(SHELL_PROCESS_REFERENCE *object, WCHAR *out, UINT capacity)
{
    static const SHELL_GUID iid_link = {0x214f9,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    if (!out || !capacity || capacity > 0x7fffffffu) return (HRESULT)0x80070057u;
    *out = 0;
    if (!object) return SHELL_E_POINTER;
    SHELL_LINK *link;
    HRESULT hr = object->Methods->Query(object, &iid_link, (void **)&link);
    if (hr < 0) return hr;
    hr = link->methods->GetPath(link, out, capacity, NULL, 0);
    link->methods->Release(link);
    if (hr >= 0 && !*out) return (HRESULT)0x80070002u;
    return hr;
}

HRESULT PathGetPathDisplayName(const WCHAR *path, WCHAR *out, UINT capacity)
{
    if (!path || !out || !capacity) return (HRESULT)0x80070057u;
    const WCHAR *leaf = item_basename(path);
    UINT n = 0;
    while (leaf[n]) ++n;
    if (n >= capacity) { *out = 0; return (HRESULT)0x8007007au; }
    for (UINT i = 0; i <= n; ++i) out[i] = leaf[i];
    return S_OK;
}

__declspec(dllimport) BOOL GetUserNameW(WCHAR *, DWORD *);
BOOL SHGetUserDisplayName(WCHAR *out, DWORD *size)
{
    if (!size) { SetLastError(87); return FALSE; }
    DWORD capacity = *size;
    if (GetUserNameW(out, size)) return TRUE;
    /* The local profile directory supplies a display name on installations
     * without a logon provider. */
    const WCHAR *name = item_basename(folder_path(0x28));
    DWORD n = 0;
    while (name[n]) ++n;
    *size = n + 1;
    if (!out || capacity <= n) { SetLastError(122); return FALSE; }
    for (DWORD i = 0; i <= n; ++i) out[i] = name[i];
    return TRUE;
}

int SHHandleUpdateImage(const FS_ITEM_ID *item)
{
    /* SHChangeUpdateImageIDList is packed, with four DWORD fields after cb. */
    if (!item || item->Size < 20 || (item->Size & 1)) return -1;
    const BYTE *bytes = (const BYTE *)item;
    DWORD fields[4];
    for (unsigned i = 0; i < sizeof(fields); ++i) ((BYTE *)fields)[i] = bytes[2 + i];
    if (fields[3] == GetCurrentProcessId()) return (int)fields[1];
    const WCHAR *name = (const WCHAR *)(bytes + 18);
    unsigned capacity = (item->Size - 18) / 2;
    for (unsigned i = 0; i < capacity && i < MAX_PATH; ++i)
        if (!name[i]) return Shell_GetCachedImageIndexW(name, (int)fields[0], fields[2]);
    return -1;
}

/* Windows 7 supplies an IShellItem and its Start Menu application resolver.
 * Svindows has no destination-list writer yet. Do not mark the item saved. */
HRESULT MakeDestinationItem(SHELL_ITEM *item, SHELL_PROCESS_REFERENCE *resolver,
                            void *context, void *reserved, UINT_PTR source,
                            DWORD flags, void *options)
{
    (void)context; (void)reserved; (void)source; (void)flags; (void)options;
    if (!item || !resolver) return SHELL_E_POINTER;
    return SHELL_E_NOTIMPL;
}
