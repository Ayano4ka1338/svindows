/* Search the selected filesystem directory using Win32 wildcard matching.
 * The caller's UI thread owns the modeless search window and pumps messages. */
typedef struct {
    DWORD attributes, times[6], size[2], reserved[2];
    WCHAR name[MAX_PATH], short_name[14];
} SHELL_FIND_DATA;
__declspec(dllimport) HANDLE FindFirstFileW(const WCHAR *, SHELL_FIND_DATA *);
__declspec(dllimport) BOOL FindNextFileW(HANDLE, SHELL_FIND_DATA *);
__declspec(dllimport) BOOL FindClose(HANDLE);
__declspec(dllimport) HWND GetDlgItem(HWND, int);
__declspec(dllimport) DWORD GetCurrentDirectoryW(DWORD, WCHAR *);

enum { SEARCH_MASK = 101, SEARCH_GO, SEARCH_RESULTS, SEARCH_OPEN, SEARCH_STATUS };

static void shell_search_files(HWND window)
{
    HWND list = GetDlgItem(window, SEARCH_RESULTS);
    HWND status = GetDlgItem(window, SEARCH_STATUS);
    WCHAR mask[MAX_PATH], path[MAX_PATH], *leaf;
    SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);
    GetWindowTextW(GetDlgItem(window, SEARCH_MASK), mask, MAX_PATH);
    DWORD length = GetFullPathNameW(mask, MAX_PATH, path, &leaf);
    if (!length || length >= MAX_PATH || !leaf || !*leaf) {
        SetWindowTextW(status, L"Enter a folder and file name or pattern.");
        return;
    }
    SHELL_FIND_DATA file;
    HANDLE search = FindFirstFileW(path, &file);
    if (search == (HANDLE)(UINT_PTR)-1) {
        DWORD error = GetLastError();
        SetWindowTextW(status, error == 18 || error == 2 ? L"No matches" : L"Cannot search folder");
        return;
    }
    int count = 0;
    BOOL complete = TRUE;
    do {
        if (file.attributes & 0x10) continue;
        unsigned n = 0;
        while (file.name[n]) ++n;
        if ((leaf - path) + n >= MAX_PATH) { complete = FALSE; continue; }
        for (unsigned i = 0; i <= n; ++i) leaf[i] = file.name[i];
        LVITEMW row = {0};
        row.mask = LVIF_TEXT;
        row.pszText = path;
        row.iItem = count;
        if (SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&row) < 0) {
            complete = FALSE;
            break;
        }
        ++count;
    } while (FindNextFileW(search, &file));
    FindClose(search);
    SetWindowTextW(status, !complete ? L"Some results could not be displayed" :
                   count ? L"Select a file to open" : L"No matches");
}

static LRESULT search_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COMMAND && !(wp >> 16)) {
        if (wp == SEARCH_GO) { shell_search_files(window); return 0; }
        if (wp == SEARCH_OPEN) {
            HWND list = GetDlgItem(window, SEARCH_RESULTS);
            int index = (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
            WCHAR path[MAX_PATH];
            LVITEMW row = {0};
            row.pszText = path;
            row.cchTextMax = MAX_PATH;
            if (index >= 0 && SendMessageW(list, LVM_GETITEMTEXTW, index, (LPARAM)&row) > 0 &&
                (UINT_PTR)ShellExecuteW(window, L"open", path, NULL, NULL, SW_SHOW) <= 32)
                SetWindowTextW(GetDlgItem(window, SEARCH_STATUS), L"Cannot open this file");
            return 0;
        }
    }
    return DefWindowProcW(window, msg, wp, lp);
}

static HRESULT shell_search_window(HWND owner, const FS_ITEM_ID *scope, const WCHAR *pattern)
{
    WCHAR path[MAX_PATH];
    if (scope && scope->Size) {
        if (!SHGetPathFromIDListW(scope, path)) return (HRESULT)0x80070057u;
    } else {
        DWORD size = GetCurrentDirectoryW(MAX_PATH, path);
        if (!size || size >= MAX_PATH) return E_FAIL;
    }
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == (DWORD)-1 || !(attributes & 0x10)) return (HRESULT)0x8007010bu;
    unsigned n = 0;
    while (path[n]) ++n;
    if (n && path[n - 1] != '\\') path[n++] = '\\';
    if (!pattern || !*pattern) pattern = L"*";
    while (*pattern) {
        if (*pattern == '/' || *pattern == '\\' || *pattern == ':') return (HRESULT)0x80070057u;
        if (n >= MAX_PATH - 1) return (HRESULT)0x800700ceu;
        path[n++] = *pattern++;
    }
    path[n] = 0;

    INITCOMMONCONTROLSEX init = {sizeof(init), ICC_LISTVIEW_CLASSES};
    if (!InitCommonControlsEx(&init)) return E_FAIL;
    WNDCLASSEXW cls = {0};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = search_proc;
    cls.lpszClassName = L"SvFileSearch";
    cls.hInstance = GetModuleHandleW(L"shell32.dll");
    cls.hbrBackground = GetSysColorBrush(15);
    if (!RegisterClassExW(&cls)) return E_FAIL;
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"Find files",
        WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, 80, 80, 560, 380,
        owner, NULL, cls.hInstance, NULL);
    if (!window) return E_FAIL;
    const struct {
        int id; const WCHAR *class_name, *text;
        int x, y, width, height; DWORD style;
    } controls[] = {
        {SEARCH_MASK, L"Edit", path, 12, 12, 418, 26, WS_BORDER | 0x80},
        {SEARCH_GO, L"Button", L"Search", 440, 12, 94, 26, 0},
        {SEARCH_RESULTS, WC_LISTVIEWW, L"", 12, 48, 522, 244,
            WS_BORDER | WS_VSCROLL | LVS_REPORT | LVS_SINGLESEL},
        {SEARCH_STATUS, L"Static", L"", 12, 306, 410, 24, 0},
        {SEARCH_OPEN, L"Button", L"Open", 440, 302, 94, 26, 0}
    };
    for (unsigned i = 0; i < sizeof(controls) / sizeof(*controls); ++i) {
        if (!CreateWindowExW(0, controls[i].class_name, controls[i].text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | controls[i].style, controls[i].x,
            controls[i].y, controls[i].width, controls[i].height, window,
            (HMENU)(UINT_PTR)controls[i].id, cls.hInstance, NULL)) goto fail;
    }
    LVCOLUMNW column = {LVCF_TEXT | LVCF_WIDTH, 0, 500, L"File"};
    if (SendMessageW(GetDlgItem(window, SEARCH_RESULTS), LVM_INSERTCOLUMNW,
                     0, (LPARAM)&column) < 0) goto fail;
    SendMessageW(GetDlgItem(window, SEARCH_MASK), 0xc5, MAX_PATH - 1, 0);
    ShowWindow(window, SW_SHOW);
    SetFocus(GetDlgItem(window, SEARCH_MASK));
    shell_search_files(window);
    return S_OK;
fail:
    DestroyWindow(window);
    return E_FAIL;
}

BOOL SHFindFiles(const FS_ITEM_ID *folder, const FS_ITEM_ID *saved)
{
    if (saved) { SetLastError(50); return FALSE; }
    HRESULT hr = shell_search_window(NULL, folder, NULL);
    if (hr < 0) SetLastError((hr & 0xffff0000u) == 0x80070000u ? hr & 0xffff : 31);
    return hr == S_OK;
}
