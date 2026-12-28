/* The desktop merges the current profile and public desktop folders. The
 * list owns its labels, while the view owns each launch path and image list. */
__declspec(dllimport) HANDLE CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) COLORREF ImageList_SetBkColor(HANDLE, COLORREF);

static BOOL desktop_read_link(const WCHAR *path, WCHAR *target, WCHAR *icon, int *index)
{
    /* MS-SHLLINK ShellLinkHeader and Unicode RelativePath StringData.
     * Do not interpret links containing arguments as bare executables. */
    static const BYTE signature[20] = {76,0,0,0,1,20,2,0,0,0,0,0,192,0,0,0,0,0,0,70};
    HANDLE file = CreateFileW(path, 0x80000000u, 7, NULL, 3, 0, NULL);
    if (!file || file == (HANDLE)-1) return FALSE;
    WORD data[42 + MAX_PATH * 2];
    DWORD bytes = 0;
    BOOL ok = ReadFile(file, data, sizeof(data), &bytes, NULL);
    CloseHandle(file);
    if (!ok || bytes < 84 || (data[10] & ~0x40) != 0x88 || data[11] || !data[38] ||
        data[38] >= MAX_PATH || bytes < 82u + 2u * data[38]) return FALSE;
    for (unsigned i = 0; i < sizeof(signature); ++i)
        if (((BYTE *)data)[i] != signature[i]) return FALSE;
    unsigned end = 39 + data[38];
    if (data[10] & 0x40) {
        unsigned count = data[end++];
        if (!count || count >= MAX_PATH || bytes != 2u * (end + count + 2)) return FALSE;
        for (unsigned i = 0; i < count; ++i) {
            if (!data[end + i]) return FALSE;
            if (icon) icon[i] = data[end + i];
        }
        if (icon) icon[count] = 0;
        if (index) *index = (int)(data[28] | ((DWORD)data[29] << 16));
        end += count;
    }
    if (bytes != 2u * (end + 2) || data[end] || data[end + 1]) return FALSE;
    WCHAR joined[MAX_PATH];
    unsigned slash = 0;
    for (unsigned i = 0; path[i]; ++i) if (path[i] == '\\') slash = i + 1;
    if (slash + data[38] >= MAX_PATH) return FALSE;
    for (unsigned i = 0; i < slash; ++i) joined[i] = path[i];
    for (unsigned i = 0; i < data[38]; ++i) {
        if (!data[39+i] || data[39+i] == ':') return FALSE;
        joined[slash+i] = data[39+i];
    }
    joined[slash+data[38]] = 0;
    DWORD length = GetFullPathNameW(joined, MAX_PATH, target, NULL);
    return length && length < MAX_PATH;
}

static BOOL desktop_link_target(const WCHAR *path, WCHAR *target)
{
    return desktop_read_link(path, target, NULL, NULL);
}

static void desktop_add_folder(HWND list, HANDLE images, const WCHAR *directory)
{
    WCHAR path[MAX_PATH], target[MAX_PATH], icon_path[MAX_PATH];
    unsigned base = 0;
    while (directory[base] && base < MAX_PATH - 3) { path[base] = directory[base]; ++base; }
    if (directory[base]) return;
    if (base && path[base-1] != '\\') path[base++] = '\\';
    path[base] = '*';
    path[base+1] = 0;
    SHELL_FIND_DATA file;
    HANDLE search = FindFirstFileW(path, &file);
    if (!search || search == (HANDLE)-1) return;
    do {
        if (!file.name[0] || file.name[0] == '.' || (file.attributes & 6) ||
            CompareStringOrdinal(file.name,-1,L"desktop.ini",-1,TRUE)==2) continue;
        unsigned n = 0;
        while (file.name[n]) ++n;
        if (base + n >= MAX_PATH) continue;
        for (unsigned i = 0; i <= n; ++i) path[base+i] = file.name[i];
        icon_path[0] = 0;
        int icon_index = 0;
        if (n > 4 && CompareStringOrdinal(file.name+n-4,-1,L".lnk",-1,TRUE)==2 &&
            desktop_read_link(path, target, icon_path, &icon_index)) file.name[n-4] = 0;
        else {
            icon_path[0] = 0;
            copy_path(target, path);
        }
        WCHAR *owned = CoTaskMemAlloc(sizeof(target));
        if (!owned) break;
        copy_path(owned, target);
        HICON icon = NULL;
        if (icon_path[0]) ExtractIconExW(icon_path, icon_index, &icon, NULL, 1);
        unsigned length = 0;
        while (target[length]) ++length;
        if (!icon && !(file.attributes & 16) && length > 4 &&
            CompareStringOrdinal(target+length-4,-1,L".exe",-1,TRUE)==2) {
            WORD index = 0;
            copy_path(icon_path, target);
            icon = ExtractAssociatedIconExW(NULL, icon_path, &index, NULL);
        }
        LVITEMW item = {0};
        item.mask = LVIF_TEXT | LVIF_PARAM | LVIF_IMAGE;
        item.iItem = (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0);
        item.pszText = file.name;
        item.lParam = (LPARAM)owned;
        if (!icon) {
            SHELL_STOCK_ICON_INFO stock;
            stock.Size = sizeof(stock);
            if (SHGetStockIconInfo(file.attributes & 16 ? 3 : 0, 0x100, &stock) == S_OK)
                icon = stock.Icon;
        }
        item.iImage = icon ? ImageList_ReplaceIcon(images, -1, icon) : -1;
        if (icon) DestroyIcon(icon);
        if (SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&item) < 0) CoTaskMemFree(owned);
    } while (FindNextFileW(search, &file));
    FindClose(search);
}

static void folder_clear_list(HWND list)
{
    int count = (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0);
    for (int i = 0; i < count; ++i) {
        LVITEMW item = {0};
        item.mask = LVIF_PARAM;
        item.iItem = i;
        if (SendMessageW(list, LVM_GETITEMW, 0, (LPARAM)&item))
            CoTaskMemFree((void *)item.lParam);
    }
    SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);
}

static LRESULT desktop_view_proc(HWND view, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND list = (HWND)GetWindowLongPtrW(view, 0);
    if (msg == WM_CREATE) {
        const CREATESTRUCTW *create = (const CREATESTRUCTW *)lp;
        const WCHAR *directory = create->lpCreateParams;
        RECT client;
        if (!GetClientRect(view, &client)) return -1;
        list = CreateWindowExW(0, WC_LISTVIEWW, L"FolderView",
            WS_CHILD | WS_VISIBLE | LVS_ICON | (directory ? 0 : 0x800) /* LVS_ALIGNLEFT */,
            0, 0, client.right, client.bottom, view, (HMENU)1, NULL, NULL);
        if (!list) return -1;
        SetWindowLongPtrW(view, 0, (LONG_PTR)list);
        HANDLE images = ImageList_Create(32, 32, 0x21, 4, 4);
        COLORREF background = GetSysColor(directory ? 5 : 1);
        ImageList_SetBkColor(images, background);
        SendMessageW(list, LVM_FIRST+1, 0, background);
        SendMessageW(list, LVM_FIRST+36, 0, directory ? GetSysColor(8) : 0xffffff);
        SendMessageW(list, LVM_FIRST+3, 0, (LPARAM)images);
        if (directory) desktop_add_folder(list, images, directory);
        else {
            desktop_add_folder(list, images, folder_path(0x10));
            desktop_add_folder(list, images, folder_path(0x19));
        }
        return 0;
    }
    if (msg == WM_SIZE && list) {
        SetWindowPos(list, NULL, 0, 0, (WORD)lp, (WORD)(lp >> 16), SWP_NOZORDER|SWP_NOACTIVATE);
        return 0;
    }
    if (msg == WM_NOTIFY && lp) {
        NMLISTVIEW *event = (NMLISTVIEW *)lp;
        if (event->hdr.hwndFrom == list && event->hdr.code == LVN_ITEMACTIVATE && event->lParam)
            ShellExecuteW(view, L"open", (const WCHAR *)event->lParam, NULL, NULL, 1);
        return 0;
    }
    if (msg == WM_DESTROY && list) {
        folder_clear_list(list);
        HANDLE images = (HANDLE)SendMessageW(list, LVM_FIRST+3, 0, 0);
        if (images) ImageList_Destroy(images);
        SetWindowLongPtrW(view, 0, 0);
    }
    return DefWindowProcW(view, msg, wp, lp);
}

__declspec(dllimport) BOOL GetClassInfoExW(HINSTANCE, const WCHAR *, WNDCLASSEXW *);
static HWND folder_create_window(HWND parent, const RECT *r, const WCHAR *path)
{
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.cbWndExtra = sizeof(LONG_PTR);
    wc.hInstance = GetModuleHandleW(L"shell32.dll");
    wc.lpszClassName = L"SHELLDLL_DefView";
    wc.lpfnWndProc = desktop_view_proc;
    WNDCLASSEXW existing; existing.cbSize = sizeof(existing);
    if (!GetClassInfoExW(wc.hInstance, wc.lpszClassName, &existing) &&
        !RegisterClassExW(&wc) && GetLastError() != 1410) return NULL;
    return CreateWindowExW(0, wc.lpszClassName, NULL, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                           r->left, r->top, r->right-r->left, r->bottom-r->top,
                           parent, (HMENU)1, wc.hInstance, (void *)path);
}

static HWND desktop_create_view(HWND parent)
{
    RECT r;
    return GetClientRect(parent, &r) ? folder_create_window(parent, &r, NULL) : NULL;
}
