/* IShellFolder::EnumObjects returns child IDs relative to the bound folder.
 * Reuse the shell's immutable PIDL snapshot so independent clones can be
 * enumerated after the directory handle and parent folder are released. */
static HRESULT fs_collect_children(const WCHAR *directory,DWORD flags,
                                   FS_ITEM_ID ***array,DWORD *total)
{
    WCHAR pattern[MAX_PATH];
    copy_path(pattern, directory);
    unsigned n = 0;
    while (pattern[n]) ++n;
    if (n + 3 > MAX_PATH) return (HRESULT)0x800700ceu;
    if (pattern[n-1] != '\\') pattern[n++] = '\\';
    pattern[n++] = '*';
    pattern[n] = 0;

    SHELL_FIND_DATA find;
    HANDLE search = FindFirstFileW(pattern, &find);
    if (!search || search == (HANDLE)-1) {
        DWORD err = GetLastError();
        return err == 2 || err == 18 ? 1 : (HRESULT)(0x80070000u | (err & 0xffff));
    }
    FS_ITEM_ID **items = *array;
    DWORD count = *total, capacity = count;
    HRESULT hr = S_OK;
    do {
        const WCHAR *name = find.name;
        if (!*name || (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))))
            continue;
        if ((find.attributes & 2) && !(flags & 0x80)) continue;
        if (!(flags & ((find.attributes & 16) ? 0x20 : 0x40))) continue;
        BOOL duplicate=FALSE;
        for (DWORD i=0;i<*total;++i)
            if (CompareStringOrdinal(items[i]->Name,-1,name,-1,TRUE)==2) {
                duplicate=TRUE;
                break;
            }
        if (duplicate) continue;
        if (count == capacity) {
            DWORD next = capacity ? 2 * capacity : 16;
            void *larger = CoTaskMemRealloc(items, (UINT_PTR)next * sizeof(*items));
            if (!larger) { hr = PIN_NOMEM; break; }
            items = larger;
            capacity = next;
        }
        unsigned length = 0;
        while (name[length]) ++length;
        items[count] = CoTaskMemAlloc((length+3) * sizeof(WCHAR));
        if (!items[count]) { hr = PIN_NOMEM; break; }
        fs_write_id(items[count++], name, length)->Size = 0;
    } while (FindNextFileW(search, &find));
    FindClose(search);
    *array=items;
    *total=count;
    return hr;
}

static HRESULT fs_folder_enum(FS_FOLDER *folder, HWND owner, DWORD flags, void **out)
{
    static const SHELL_GUID iid_enum_id_list = {0x000214f2,0,0,
        {0xc0,0,0,0,0,0,0,0x46}};
    (void)owner;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!folder->Path[0]) return SHELL_E_NOTIMPL;
    FS_ITEM_ID **items = NULL;
    DWORD count = 0;
    HRESULT hr;
    if (programs_root(folder->Path)) {
        hr=fs_collect_children(folder_path(2),flags,&items,&count);
        if (hr>=0) hr=fs_collect_children(folder_path(0x17),flags,&items,&count);
    } else hr=fs_collect_children(folder->Path,flags,&items,&count);
    if (hr==1 && !count) return 1;
    if (hr >= 0) {
        PIN_ENUM *snapshot = NULL;
        hr = pin_snapshot(items, count, 0, &snapshot);
        if (snapshot) snapshot->base.iid = &iid_enum_id_list;
        *out = snapshot;
    }
    for (DWORD i = 0; i < count; ++i) ILFree(items[i]);
    CoTaskMemFree(items);
    return hr;
}
