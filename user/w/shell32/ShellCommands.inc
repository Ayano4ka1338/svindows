__declspec(dllimport) DWORD GetSystemDirectoryW(WCHAR *, DWORD);
__declspec(dllimport) DWORD GetWindowsDirectoryW(WCHAR *, DWORD);

static HRESULT shell_split_command(const WCHAR *line, WCHAR *program, const WCHAR **params)
{
    if (!line) return (HRESULT)0x80070057u;
    while (*line == ' ' || *line == '\t') ++line;
    BOOL quoted = *line == '"';
    if (quoted) ++line;
    unsigned n = 0;
    while (*line && *line != '"' && (quoted || (*line != ' ' && *line != '\t'))) {
        if (n + 1 >= MAX_PATH) return (HRESULT)0x800700ceu;
        program[n++] = *line++;
    }
    if (!n || (quoted && *line != '"')) return (HRESULT)0x80070057u;
    if (quoted) ++line;
    if (*line && *line != ' ' && *line != '\t') return (HRESULT)0x80070057u;
    program[n] = 0;
    while (*line == ' ' || *line == '\t') ++line;
    *params = line;
    return S_OK;
}

/* Deterministic executable lookup. Only absolute paths, Windows directory
 * tokens and unqualified system programs are accepted. Never search CWD. */
static HRESULT shell_system_program(const WCHAR *program, WCHAR *path)
{
    unsigned n = 0;
    unsigned length = 0;
    while (program[length]) ++length;
    if (length >= 12 && CompareStringOrdinal(program, 12, L"%SystemRoot%", 12, TRUE) == 2) {
        n = GetWindowsDirectoryW(path, MAX_PATH);
        program += 12;
    } else if (length >= 8 && CompareStringOrdinal(program, 8, L"%windir%", 8, TRUE) == 2) {
        n = GetWindowsDirectoryW(path, MAX_PATH);
        program += 8;
    } else if (!(length >= 3 && program[1] == ':' && (program[2] == '\\' || program[2] == '/'))) {
        for (unsigned i = 0; i < length; ++i)
            if (program[i] == ':' || program[i] == '/' || program[i] == '\\' || program[i] == '%')
                return (HRESULT)0x80070057u;
        n = GetSystemDirectoryW(path, MAX_PATH);
        if (!n || n >= MAX_PATH - 1) return E_FAIL;
        path[n++] = '\\';
    }
    if (n >= MAX_PATH || (n && path[n-1] != '\\' && *program != '\\' && *program != '/'))
        return (HRESULT)0x80070057u;
    while (*program) {
        if (n + 1 >= MAX_PATH) return (HRESULT)0x800700ceu;
        path[n++] = *program++;
    }
    path[n] = 0;
    const WCHAR *leaf = item_basename(path);
    BOOL extension = FALSE;
    for (const WCHAR *p = leaf; *p; ++p) if (*p == '.') extension = TRUE;
    if (!extension) {
        if (n + 5 > MAX_PATH) return (HRESULT)0x800700ceu;
        copy_path(path + n, L".exe");
    }
    DWORD attributes = GetFileAttributesW(path);
    return attributes == (DWORD)-1 || (attributes & 0x10) ? (HRESULT)0x80070002u : S_OK;
}

__declspec(dllexport) HRESULT SHEvaluateSystemCommandTemplate(const WCHAR *line, WCHAR **application,
                                                              WCHAR **command, WCHAR **parameters)
{
    if (command) *command = NULL;
    if (parameters) *parameters = NULL;
    if (!application) return SHELL_E_POINTER;
    *application = NULL;
    WCHAR program[MAX_PATH], path[MAX_PATH];
    const WCHAR *args;
    HRESULT hr = shell_split_command(line, program, &args);
    if (hr < 0) return hr;
    hr = shell_system_program(program, path);
    if (hr < 0) return hr;
    unsigned n = 0, m = 0;
    while (path[n]) ++n;
    while (args[m] && m < 32768) ++m;
    if (n + m + 4 > 32768) return (HRESULT)0x800700ceu;
    WCHAR *app = CoTaskMemAlloc((n + 1) * sizeof(WCHAR));
    WCHAR *cmd = command ? CoTaskMemAlloc((n + m + 4) * sizeof(WCHAR)) : NULL;
    WCHAR *params = parameters ? CoTaskMemAlloc((m + 1) * sizeof(WCHAR)) : NULL;
    if (!app || (command && !cmd) || (parameters && !params)) {
        CoTaskMemFree(app);
        CoTaskMemFree(cmd);
        CoTaskMemFree(params);
        return (HRESULT)0x8007000eu;
    }
    copy_path(app, path);
    if (cmd) {
        cmd[0] = '"';
        copy_path(cmd + 1, path);
        cmd[n + 1] = '"';
        if (m) cmd[n + 2] = ' ';
        for (unsigned i = 0; i <= m; ++i) cmd[n + 2 + !!m + i] = args[i];
        *command = cmd;
    }
    if (params) {
        for (unsigned i = 0; i <= m; ++i) params[i] = args[i];
        *parameters = params;
    }
    *application = app;
    return S_OK;
}

HRESULT ShellExecCmdLine(HWND owner, const WCHAR *line, const WCHAR *directory,
                         int show, void *token, DWORD flags)
{
    if (token || flags) return SHELL_E_NOTIMPL;
    WCHAR file[MAX_PATH];
    const WCHAR *args;
    HRESULT hr = shell_split_command(line, file, &args);
    if (hr < 0) return hr;
    SHELLEXECUTEINFOW info = {0};
    info.cbSize = sizeof(info);
    info.hwnd = owner;
    info.lpFile = file;
    info.lpParameters = args;
    info.lpDirectory = directory;
    info.nShow = show;
    if (ShellExecuteExW(&info)) return S_OK;
    DWORD error = GetLastError();
    return error ? (HRESULT)(0x80070000u | (error & 0xffff)) : E_FAIL;
}
