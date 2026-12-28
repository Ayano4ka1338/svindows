/* Windows 7 ExplorerFrame's in-process folder host. Its Open method
 * clones the absolute PIDL and starts the browser on its own thread. */
typedef struct SHELL_FOLDER_HOST SHELL_FOLDER_HOST;
struct SHELL_FOLDER_HOST {
    const struct {
        HRESULT (*QueryInterface)(SHELL_FOLDER_HOST *, const SHELL_GUID *, void **);
        ULONG (*AddRef)(SHELL_FOLDER_HOST *);
        ULONG (*Release)(SHELL_FOLDER_HOST *);
        HRESULT (*Open)(SHELL_FOLDER_HOST *, const void *, DWORD, POINT, int);
    } *vt;
};

__declspec(dllimport) BOOL GetCursorPos(POINT *);

static HRESULT shell_open_folder(const void *folder, int show)
{
    static const SHELL_GUID clsid = {0x93a56381,0xe0cd,0x485a,
        {0xb6,0x0e,0x67,0x81,0x9e,0x12,0xf8,0x1b}};
    static const SHELL_GUID iid = {0x489e9453,0x869b,0x4bcc,
        {0xa1,0xc7,0x48,0xb5,0x28,0x5f,0xd9,0xd8}};
    SHELL_FOLDER_HOST *host = NULL;
    HRESULT hr = CoCreateInstance(&clsid, NULL, 1, &iid, (void **)&host);
    if (hr < 0) return hr;
    POINT pt = {0};
    GetCursorPos(&pt);
    hr = host->vt->Open(host, folder, 0, pt, show);
    host->vt->Release(host);
    return hr;
}

static HRESULT shell_open_directory(const WCHAR *path, int show)
{
    void *pidl = NULL;
    HRESULT hr = SHParseDisplayName(path, NULL, &pidl, 0, NULL);
    if (hr < 0) return hr;
    hr = shell_open_folder(pidl, show);
    ILFree(pidl);
    return hr;
}

__declspec(dllexport) HRESULT SHOpenFolderAndSelectItems(const void *folder,
    unsigned count, const void *items, DWORD flags)
{
    if (!folder || (count && !items)) return (HRESULT)0x80070057u;
    if (count || flags) return (HRESULT)0x80004001u;
    return shell_open_folder(folder, 1);
}
__declspec(dllexport) HICON DuplicateIcon(HANDLE instance, HICON icon)
{
    (void)instance; (void)icon;
    SetLastError(50); return 0; /* Native icon handles have no clonable pixels yet. */
}
__declspec(dllexport) BOOL Shell_NotifyIconW(DWORD message, void *data)
{
    (void)message; (void)data;
    SetLastError(50); return 0; /* No shell notification area. */
}
__declspec(dllexport) DWORD SHRestricted(DWORD restriction)
{
    static const struct { DWORD id; const WCHAR *name; } policies[] = {
        {1, L"NoRun"}, {2, L"NoClose"}, {0x10, L"NoSetFolders"},
        {0x20, L"NoSetTaskbar"}, {0x40, L"NoDesktop"}, {0x80, L"NoFind"},
        {0x100, L"NoDrives"}, {0x04000000, L"NoViewContextMenu"}
    };
    static const WCHAR path[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer";
    for (unsigned i = 0; i < sizeof(policies) / sizeof(*policies); ++i) {
        if (policies[i].id != restriction) continue;
        for (unsigned root = 2; root; --root) {
            HANDLE key;
            if (RegOpenKeyExW((HANDLE)(UINT_PTR)(0x80000000u + root), path, 0, 1, &key))
                continue;
            DWORD type, data, size = sizeof(data);
            LONG status = RegQueryValueExW(key, policies[i].name, NULL, &type,
                                           (BYTE *)&data, &size);
            RegCloseKey(key);
            if (!status && type == 4 && size == sizeof(data)) return data;
        }
        break;
    }
    return 0;
}
__declspec(dllexport) void RunFileDlg(HWND owner, HICON icon, const WCHAR *directory,
    const WCHAR *title, const WCHAR *description, unsigned flags)
{
    (void)owner; (void)icon; (void)directory; (void)title; (void)description; (void)flags;
    SetLastError(50); /* The shell Run dialog is unavailable. */
}

__declspec(dllimport) DWORD GetFileAttributesW(const WCHAR *);
__declspec(dllexport) BOOL PathYetAnotherMakeUniqueName(WCHAR *out,
    const WCHAR *directory, const WCHAR *short_name, const WCHAR *long_name)
{
    if (!out || (!short_name && !long_name)) { SetLastError(87); return 0; }
    const WCHAR *name = long_name ? long_name : short_name;
    WCHAR candidate[MAX_PATH], original[MAX_PATH];
    unsigned prefix = 0, length = 0;
    if (directory) {
        while (directory[prefix] && prefix < MAX_PATH - 1) {
            original[prefix] = directory[prefix]; ++prefix;
        }
        if (directory[prefix]) { SetLastError(206); return 0; }
        if (prefix && original[prefix - 1] != '\\' && original[prefix - 1] != '/') {
            if (prefix >= MAX_PATH - 1) { SetLastError(206); return 0; }
            original[prefix++] = '\\';
        }
    }
    while (name[length] && prefix + length < MAX_PATH - 1) {
        original[prefix + length] = name[length]; ++length;
    }
    if (name[length]) { SetLastError(206); return 0; }
    original[prefix + length] = 0;
    unsigned extension = prefix + length;
    for (unsigned i = prefix; i < prefix + length; ++i)
        if (original[i] == '.') extension = i;
    for (unsigned attempt = 1; attempt < 10000; ++attempt) {
        unsigned n = 0;
        if (attempt == 1) {
            while (original[n]) { candidate[n] = original[n]; ++n; }
        } else {
            for (; n < extension; ++n) candidate[n] = original[n];
            WCHAR digits[5]; unsigned value = attempt, count = 0;
            do { digits[count++] = '0' + value % 10; value /= 10; } while (value);
            unsigned suffix = prefix + length - extension;
            if (n + count + 3 + suffix >= MAX_PATH) { SetLastError(206); return 0; }
            candidate[n++] = ' '; candidate[n++] = '(';
            while (count) candidate[n++] = digits[--count];
            candidate[n++] = ')';
            for (unsigned i = extension; original[i]; ++i) candidate[n++] = original[i];
        }
        candidate[n] = 0;
        if (GetFileAttributesW(candidate) == (DWORD)-1) {
            DWORD error = GetLastError();
            if (error != 2 && error != 3) return 0;
            copy_path(out, candidate); return 1;
        }
    }
    SetLastError(80); return 0;
}
