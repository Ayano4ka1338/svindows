/* Windows 7 shell ordinals. Keep the process mode separate from the
 * lifetime reference managed by SHSetInstanceExplorer. */
static DWORD explorer_server_mode;

void SetExplorerServerMode(DWORD mode)
{
    __atomic_store_n(&explorer_server_mode, mode, __ATOMIC_RELEASE);
}

#include "ShellDde.inc"

/* No SQM telemetry or jump-list database is maintained by this shell. */
BOOL GetSqmableFileName(const WCHAR *path, WCHAR *out, UINT size)
{
    (void)path;
    if (out && size) *out = 0;
    return FALSE;
}
HRESULT ClearDestinationsForAllApps(DWORD flags) { (void)flags; return SHELL_E_NOTIMPL; }

__declspec(dllimport) BOOL RegisterShellHookWindow(HWND);
__declspec(dllimport) BOOL DeregisterShellHookWindow(HWND);
__declspec(dllimport) UINT GetDriveTypeW(const WCHAR *);
__declspec(dllimport) HRESULT DoDragDrop(void *, void *, DWORD, DWORD *);

BOOL RegisterShellHook(HWND window, DWORD action)
{
    if (!action) return DeregisterShellHookWindow(window);
    if (action <= 3) return RegisterShellHookWindow(window);
    SetLastError(87);
    return FALSE;
}

UINT DriveType(int drive)
{
    if ((unsigned)drive >= 26) return 0;
    WCHAR root[] = {'A' + drive, ':', '\\', 0};
    return GetDriveTypeW(root);
}

HRESULT SHDoDragDrop(HWND owner, void *data, void *source, DWORD effects, DWORD *result)
{
    (void)owner;
    if (result) *result = 0;
    if (!source) return SHELL_E_NOTIMPL;
    return DoDragDrop(data, source, effects, result);
}

#include "ShellDrag.inc"

__declspec(dllimport) HANDLE ImageList_Create(int, int, UINT, int, int);
__declspec(dllimport) int ImageList_ReplaceIcon(HANDLE, int, HICON);
__declspec(dllimport) BOOL ImageList_Destroy(HANDLE);
static HANDLE shell_icon_lists[5];

__declspec(dllimport) int ImageList_Add(HANDLE, HBITMAP, HBITMAP);

/* Build a two-cell strip at the requested native size. The same indices
 * identify a document and a directory in both system image lists. */
static BOOL shell_default_images(HANDLE list, int size)
{
    struct {
        DWORD header;
        LONG width, height;
        WORD planes, bits;
        DWORD compression, bytes;
        LONG x, y;
        DWORD used, important;
    } info = {40, size * 2, -size, 1, 32, 0, 0, 0, 0, 0, 0};
    void *bits = NULL;
    HBITMAP strip = CreateDIBSection(NULL, &info, 0, &bits, NULL, 0);
    if (!strip) return FALSE;
    DWORD *pixels = bits;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            int u = x * 16 / size, v = y * 16 / size;
            DWORD paper = 0xffffff, folder = 0xffffff;
            if (u >= 3 && u <= 12 && v >= 1 && v <= 14 && u - v <= 8) {
                paper = u == 3 || u == 12 || v == 1 || v == 14 ||
                        (u >= 9 && v <= 4) ? 0x42658a : 0xe9f3ff;
                if (u >= 5 && u <= 10 && (v == 7 || v == 9 || v == 11)) paper = 0x7798b7;
            }
            if (u >= 1 && u <= 14 && v >= (u < 7 ? 3 : 5) && v <= 13)
                folder = u == 1 || u == 14 || v == 13 || v <= 5 ? 0xb77b22 :
                         v == 6 ? 0xffec94 : 0xffcb50;
            pixels[y * 2 * size + x] = paper;
            pixels[y * 2 * size + size + x] = folder;
        }
    }
    int index = ImageList_Add(list, strip, NULL);
    DeleteObject(strip);
    return index == 0;
}

static HANDLE shell_image_list(unsigned index)
{
    static const int sizes[] = {32, 16, 48, 16, 256};
    HANDLE existing = __atomic_load_n(&shell_icon_lists[index], __ATOMIC_ACQUIRE);
    if (existing) return existing;
    int size = sizes[index];
    HANDLE list = ImageList_Create(size, size, 0x21, 2, 4);
    if (!list) return NULL;
    if (!shell_default_images(list, size)) {
        ImageList_Destroy(list);
        return NULL;
    }
    if (__atomic_compare_exchange_n(&shell_icon_lists[index], &existing, list, FALSE,
                                    __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) return list;
    ImageList_Destroy(list);
    return existing;
}

BOOL FileIconInit(BOOL restore)
{
    (void)restore;
    return shell_image_list(0) && shell_image_list(1);
}

__declspec(dllimport) HRESULT ImageList_QueryInterface(HANDLE, const SHELL_GUID *, void **);

HRESULT SHGetImageList(int size, const SHELL_GUID *iid, void **out)
{
    if (!out) return (HRESULT)0x80004003u;
    *out = NULL;
    if (!iid || size < -1 || size > 4) return (HRESULT)0x80070057u;
    /* A caller specifying a custom size resizes its own list. Keep the
       shared SHIL entries and their indices stable. */
    HANDLE list = size == -1 ? ImageList_Create(32,32,0x21,2,4) : shell_image_list(size);
    if (!list) return (HRESULT)0x8007000eu;
    HRESULT hr = ImageList_QueryInterface(list,iid,out);
    if (size == -1) ImageList_Destroy(list);
    return hr;
}

__declspec(dllexport) BOOL Shell_GetImageLists(HANDLE *large, HANDLE *small)
{
    if (!FileIconInit(TRUE)) return FALSE;
    if (large) *large = shell_icon_lists[0];
    if (small) *small = shell_icon_lists[1];
    return TRUE;
}

static int cache_file_icon(const WCHAR *path, int index);

__declspec(dllexport) int Shell_GetCachedImageIndexW(const WCHAR *path, int index, UINT flags)
{
    (void)flags;
    if (!path || !*path || !FileIconInit(TRUE)) return -1;
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == (DWORD)-1) return -1;
    return (attrs & 0x10) ? 1 : cache_file_icon(path,index);
}

__declspec(dllimport) int GetMenuItemCount(HMENU);
__declspec(dllimport) BOOL GetMenuItemInfoW(HMENU, UINT, BOOL, void *);
__declspec(dllimport) BOOL InsertMenuItemW(HMENU, UINT, BOOL, const void *);
__declspec(dllimport) HMENU CreatePopupMenu(void);
__declspec(dllimport) BOOL DestroyMenu(HMENU);

static UINT merge_menu(HMENU dst, HMENU src, UINT pos, UINT offset, UINT limit,
                       UINT flags, unsigned depth)
{
    int count = GetMenuItemCount(src), existing = GetMenuItemCount(dst);
    if (depth >= 16 || src == dst || count <= 0 || existing < 0) return offset;
    if (pos > (UINT)existing) pos = existing;
    UINT next = offset;
    for (int i = 0; i < count; ++i) {
        WCHAR text[256];
        struct {
            UINT size, mask, type, state, id;
            HMENU sub;
            HANDLE checked, unchecked;
            UINT_PTR data;
            WCHAR *text;
            UINT count;
            HANDLE bitmap;
        } item = {sizeof(item), 0x1ef, 0, 0, 0, NULL, NULL, NULL, 0, text, 256, NULL};
        if (!GetMenuItemInfoW(src, i, TRUE, &item)) continue;
        BOOL adjust = !(item.type & 0x800) && (!item.sub || (flags & 2));
        if (adjust) {
            if (limit < offset || item.id > limit - offset) continue;
            item.id += offset;
        }
        UINT child_next = offset;
        if (item.sub) {
            HMENU original = item.sub;
            item.sub = CreatePopupMenu();
            if (!item.sub) continue;
            child_next = merge_menu(item.sub, original, 0, offset, limit, flags, depth + 1);
        }
        if (!InsertMenuItemW(dst, pos, TRUE, &item)) {
            if (item.sub) DestroyMenu(item.sub);
            continue;
        }
        ++pos;
        if (adjust && item.id >= next) next = item.id + 1;
        if (child_next > next) next = child_next;
    }
    return next;
}

UINT Shell_MergeMenus(HMENU dst, HMENU src, UINT pos, UINT offset, UINT limit, UINT flags)
{
    return merge_menu(dst, src, pos, offset, limit, flags, 0);
}

__declspec(dllimport) DWORD GetProfileStringW(const WCHAR *, const WCHAR *,
                                             const WCHAR *, WCHAR *, DWORD);
BOOL CheckWinIniForAssocs(void)
{
    /* Legacy associations live in the [extensions] section of win.ini. */
    WCHAR keys[256];
    if (!GetProfileStringW(L"extensions", NULL, L"", keys, 256)) return FALSE;
    SHChangeNotify(0x08000000 /* SHCNE_ASSOCCHANGED */, 0, NULL, NULL);
    return TRUE;
}

BOOL SHInitRestricted(const WCHAR *key, const WCHAR *value)
{
    (void)value;
    /* Policies are read on demand. No stale cache needs invalidation. */
    return !key || CompareStringOrdinal(key, -1, L"Policy", -1, TRUE) == 2 ||
           CompareStringOrdinal(key, -1, L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies",
                                -1, TRUE) == 2;
}

__declspec(dllexport) HRESULT Shell_NotifyIconGetRect(const void *identifier, RECT *rect)
{
    if (!identifier || !rect) return (HRESULT)0x80070057u;
    *rect = (RECT){0,0,0,0};
    return (HRESULT)0x80070490u; /* ERROR_NOT_FOUND */
}

__declspec(dllexport) HRESULT SHUpdateRecycleBinIcon(void)
{
    /* No recycle-bin namespace extension is installed. */
    return SHELL_E_NOTIMPL;
}

__declspec(dllimport) BOOL GetDiskFreeSpaceExW(const WCHAR *, unsigned long long *, unsigned long long *, unsigned long long *);
__declspec(dllimport) DWORD GetEnvironmentVariableW(const WCHAR *, WCHAR *, DWORD);

BOOL CheckDiskSpace(void)
{
    unsigned long long available;
    if (!GetDiskFreeSpaceExW(L"C:\\", &available, NULL, NULL)) return FALSE;
    if (available < 200ull * 1024 * 1024) {
        SetLastError(112); /* ERROR_DISK_FULL */
        return FALSE;
    }
    return TRUE;
}

BOOL CheckStagingArea(void)
{
    WCHAR path[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
    static const WCHAR suffix[] = L"\\Microsoft\\Windows\\Burn";
    if (!n || n > MAX_PATH - sizeof(suffix) / sizeof(*suffix)) return FALSE;
    copy_path(path + n, suffix);
    DWORD attributes = GetFileAttributesW(path);
    return attributes != (DWORD)-1 && (attributes & 0x10) != 0;
}

HRESULT SHRegisterDarwinLink(const WCHAR *path, const WCHAR *descriptor, BOOL flush)
{
    (void)path; (void)descriptor; (void)flush;
    return SHELL_E_NOTIMPL; /* No MSI advertisement provider. */
}

__declspec(dllimport) BOOL ExitWindowsEx(UINT, DWORD);

static void shell_exit_dialog(HWND owner, BOOL shutdown)
{
    SV_TASK_CONFIG config = {0};
    config.Size = sizeof(config);
    config.Owner = owner;
    config.Title = L"Svindows";
    config.Instruction = shutdown ? L"Shut down the computer?" : L"Log off this session?";
    config.Flags = TDF_ALLOW_DIALOG_CANCELLATION;
    config.CommonButtons = 2 | 4; /* Yes, No */
    config.DefaultButton = 7; /* IDNO */
    int result = 0;
    if (TaskDialogIndirect(&config, &result, NULL, NULL) != S_OK || result != 6) return;
    if (!ExitWindowsEx(shutdown ? 1 : 0, 0)) {
        config.Instruction = shutdown ? L"Unable to shut down the computer." :
                                        L"Unable to log off this session.";
        config.CommonButtons = TDCBF_OK_BUTTON;
        config.DefaultButton = 1;
        TaskDialogIndirect(&config, NULL, NULL, NULL);
    }
}

void ExitWindowsDialog(HWND owner) { shell_exit_dialog(owner, TRUE); }
void LogoffWindowsDialog(HWND owner) { shell_exit_dialog(owner, FALSE); }

void DisconnectWindowsDialog(HWND owner)
{
    /* Svindows currently has a single local console session. */
    SV_TASK_CONFIG config = {0};
    config.Size = sizeof(config);
    config.Owner = owner;
    config.Title = L"Svindows";
    config.Instruction = L"There is no remote session to disconnect.";
    config.CommonButtons = TDCBF_OK_BUTTON;
    TaskDialogIndirect(&config, NULL, NULL, NULL);
}

BOOL SHFindComputer(const FS_ITEM_ID *root, const FS_ITEM_ID *saved_search)
{
    (void)root; (void)saved_search;
    SetLastError(50); /* No network computer namespace. */
    return FALSE;
}

HRESULT SHMapIDListToSystemImageListIndex(FS_FOLDER *folder, const FS_ITEM_ID *child,
                                          int *index, int *selected)
{
    if (index) *index = -1;
    if (selected) *selected = -1;
    if (!folder || !child || !index) return (HRESULT)0x80070057u;
    FS_STRRET name;
    HRESULT hr = folder->Vtable->GetDisplayNameOf(folder, child, 0x8000, &name);
    if (hr < 0) return hr;
    if (name.Type != 0) return SHELL_E_NOTIMPL;
    int image = Shell_GetCachedImageIndexW(name.Value.Wide, 0, 0);
    CoTaskMemFree(name.Value.Wide);
    if (image < 0) return E_FAIL;
    *index = image;
    if (selected) *selected = image;
    return S_OK;
}

HRESULT SHMapIDListToSystemImageListIndexAsync(void *scheduler, FS_FOLDER *folder,
    const FS_ITEM_ID *child, void *callback, void *data, void *hint, int *index, int *selected)
{
    /* The built-in filesystem icons are immediately available. There is
     * no deferred result to submit to the caller's task scheduler. */
    (void)scheduler; (void)callback; (void)data; (void)hint;
    return SHMapIDListToSystemImageListIndex(folder, child, index, selected);
}

int SHMapPIDLToSystemImageListIndex(FS_FOLDER *folder, const FS_ITEM_ID *item, int *selected)
{
    int index;
    return SHMapIDListToSystemImageListIndex(folder, item, &index, selected) < 0 ? -1 : index;
}

BOOL IsNetDrive(int drive) { return DriveType(drive) == 4; }

BOOL GUIDFromStringW(const WCHAR *text, SHELL_GUID *out)
{ return text && out && CLSIDFromString(text, out) == S_OK; }

HRESULT SHIconIndexFromPIDL(FS_FOLDER *folder, const FS_ITEM_ID *child, UINT flags, int *index)
{
    /* Both system lists use the same indices for small and large icons. */
    int normal;
    if (!index) return SHELL_E_POINTER;
    if (flags & 2) return SHMapIDListToSystemImageListIndex(folder, child, &normal, index);
    return SHMapIDListToSystemImageListIndex(folder, child, index, NULL);
}

int RestartDialog(HWND owner, const WCHAR *reason, DWORD flags)
{
    SV_TASK_CONFIG config = {0};
    config.Size = sizeof(config);
    config.Owner = owner;
    config.Title = L"Svindows";
    config.Instruction = (flags & 2) ? L"Restart the computer now?" :
                         (flags & 9) ? L"Shut down the computer now?" : L"Log off now?";
    config.Content = reason;
    config.Flags = TDF_ALLOW_DIALOG_CANCELLATION;
    config.CommonButtons = 2 | 4;
    config.DefaultButton = 7;
    int result = 0;
    if (TaskDialogIndirect(&config, &result, NULL, NULL) < 0) return 0;
    if (result == 6 && !ExitWindowsEx(flags, 0)) return 0;
    return result;
}

typedef struct {
    UINT control_type, control_id, item_id, width, height;
    UINT_PTR data;
} SHELL_MEASURE_ITEM;

BOOL MeasureMenuItem(SHELL_MEASURE_ITEM *item, const WCHAR *label, BOOL with_icon, HFONT font)
{
    if (!item || !label) return FALSE;
    HDC dc = GetDC(NULL);
    if (!dc) return FALSE;
    HGDIOBJ old = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
    SIZE size = {0};
    int width = 0, height = GetSystemMetrics(SM_CYMENU);
    BOOL ok = TRUE;
    /* Ampersands mark accelerators. A tab separates the shortcut column. */
    WCHAR run[256];
    int used = 0;
    for (const WCHAR *p = label;; ++p) {
        if (*p == '&' && p[1]) {
            if (p[1] != '&') continue;
            ++p;
        }
        if (*p && *p != '\t') run[used++] = *p;
        if (*p && *p != '\t' && used < 256) continue;
        if (used) {
            if (!GetTextExtentPoint32W(dc, run, used, &size)) { ok = FALSE; break; }
            width += size.cx;
            if (size.cy + 3 > height) height = size.cy + 3;
            used = 0;
        }
        if (!*p) break;
        if (*p == '\t') width += GetSystemMetrics(SM_CXSMICON);
    }
    if (old) SelectObject(dc, old);
    ReleaseDC(NULL, dc);
    if (!ok) return FALSE;
    int icon_height = GetSystemMetrics(SM_CYSMICON) + 3;
    if (with_icon && height < icon_height) height = icon_height;
    item->height = height;
    item->width = width + 12 + (with_icon ? 12 + GetSystemMetrics(SM_CXSMICON) : 0);
    return TRUE;
}

__declspec(dllimport) UINT_PTR SvUserAppBar(DWORD, void *);
__declspec(dllexport) UINT_PTR SHAppBarMessage(DWORD message, void *data)
{
    if (!data || message > 12) return 0;
    return SvUserAppBar(message, data);
}
