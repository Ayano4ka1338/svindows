typedef struct {
    HWND owner;
    UINT operation;
    const WCHAR *from, *to;
    USHORT flags;
    BOOL aborted;
    HANDLE mappings;
    const WCHAR *title;
} SHELL_FILE_OPERATION;

__declspec(dllimport) BOOL MoveFileW(const WCHAR *, const WCHAR *);
__declspec(dllimport) BOOL CopyFileW(const WCHAR *, const WCHAR *, BOOL);
__declspec(dllimport) BOOL DeleteFileW(const WCHAR *);

static const WCHAR *next_file_name(const WCHAR *name)
{
    while (*name) ++name;
    return name + 1;
}

static int shell_file_action(const SHELL_FILE_OPERATION *op, const WCHAR *from,
                             const WCHAR *to)
{
    WCHAR target[MAX_PATH];
    DWORD attributes = GetFileAttributesW(from);
    if (attributes == (DWORD)-1) return 2;
    BOOL directory = (attributes & 0x10) != 0;
    if (op->operation == 3) {
        /* Do not silently downgrade recycle or interactive delete to unlink. */
        if (directory || !(op->flags & 0x10) || (op->flags & 0x40)) return 50;
        if (!DeleteFileW(from)) return GetLastError() ? GetLastError() : 5;
        SHChangeNotify(4, 5, from, NULL);
        return 0;
    }
    if (!to || !*to) return 87;
    DWORD dest = GetFileAttributesW(to);
    if (dest != (DWORD)-1 && (dest & 0x10) && op->operation != 4) {
        if (!copy_path(target, to)) return 206;
        unsigned n = 0;
        while (target[n]) ++n;
        if (n && target[n-1] != '\\') target[n++] = '\\';
        const WCHAR *leaf = item_basename(from);
        while (*leaf && n < MAX_PATH - 1) target[n++] = *leaf++;
        if (*leaf || n >= MAX_PATH) return 206;
        target[n] = 0;
        to = target;
    }
    if (op->operation == 2) {
        if (directory) return 50;
        if (!CopyFileW(from, to, TRUE)) return GetLastError() ? GetLastError() : 5;
        SHChangeNotify(2, 5, to, NULL);
    } else {
        if (!MoveFileW(from, to)) return GetLastError() ? GetLastError() : 5;
        SHChangeNotify(directory ? 0x20000 : 1, 5, from, to);
    }
    return 0;
}

__declspec(dllexport) int SHFileOperationW(SHELL_FILE_OPERATION *op)
{
    if (!op) return 87;
    op->aborted = TRUE;
    op->mappings = NULL;
    if (!op->from || !*op->from || op->operation < 1 || op->operation > 4) return 87;
    if (op->flags & (0x8 | 0x20)) return 50; /* collision renaming / name mappings */
    const WCHAR *to = op->to;
    BOOL multi = op->operation != 3 && (op->flags & 1);
    if (op->operation != 3 && (!to || !*to)) return 87;
    if (op->operation == 4 && *next_file_name(op->from)) return 87;
    for (const WCHAR *from = op->from; *from; from = next_file_name(from)) {
        int error = shell_file_action(op, from, to);
        if (error) return error;
        if (multi) to = next_file_name(to);
    }
    op->aborted = FALSE;
    return 0;
}

__declspec(dllexport) HRESULT SHPathPrepareForWriteW(HWND owner, void *site,
                                                     const WCHAR *input, DWORD flags)
{
    (void)site;
    if (!input || !*input || (flags & ~0x1fu)) return (HRESULT)0x80070057u;
    WCHAR path[MAX_PATH], *file = NULL;
    DWORD length = GetFullPathNameW(input, MAX_PATH, path, &file);
    if (!length || length >= MAX_PATH || length < 3 || path[1] != ':')
        return (HRESULT)0x80070057u;
    if (flags & 0x10) path[3] = 0;
    else if ((flags & 4) && file && file > path + 3) file[-1] = 0;
    else if ((flags & 4) && file) *file = 0;
    for (unsigned i = 3; ; ++i) {
        if (path[i] && path[i] != '\\') continue;
        WCHAR saved = path[i];
        path[i] = 0;
        DWORD attr = GetFileAttributesW(path);
        if (attr == (DWORD)-1) {
            if (!(flags & 1)) return (HRESULT)0x80070003u;
            if (flags & 2) {
                SV_TASK_CONFIG dialog = {0};
                dialog.Size = sizeof(dialog);
                dialog.Owner = owner;
                dialog.Title = L"Svindows";
                dialog.Instruction = L"Create this folder?";
                dialog.Content = path;
                dialog.CommonButtons = 2 | 4;
                dialog.DefaultButton = 7;
                int button = 0;
                if (TaskDialogIndirect(&dialog, &button, NULL, NULL) < 0 || button != 6)
                    return (HRESULT)0x800704c7u;
            }
            if (!CreateDirectoryW(path, NULL)) {
                DWORD error = GetLastError();
                return error ? (HRESULT)(0x80070000u | (error & 0xffff)) : E_FAIL;
            }
            SHChangeNotify(8, 5, path, NULL);
        } else if (!(attr & 0x10)) return (HRESULT)0x8007010bu;
        path[i] = saved;
        if (!saved) break;
    }
    return S_OK;
}
