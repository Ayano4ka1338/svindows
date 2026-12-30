/* The console currently has one fixed OEM code page and a fixed raster. */
__declspec(dllexport) UINT GetConsoleCP(void) { return 437; }
__declspec(dllexport) BOOL SetConsoleCP(UINT codepage)
{
    if (codepage==437) return 1;
    SetLastError(50); return 0;
}
__declspec(dllexport) BOOL SetConsoleOutputCP(UINT codepage)
{ return SetConsoleCP(codepage); }
extern NTSTATUS RtlUnicodeToOemN(char *, DWORD, DWORD *, const WCHAR *, DWORD);
__declspec(dllexport) BOOL FillConsoleOutputCharacterW(HANDLE console,
    WCHAR character, DWORD count, COORD origin, DWORD *written)
{
    char byte='?'; DWORD converted=0;
    NTSTATUS status=RtlUnicodeToOemN(&byte,1,&converted,&character,sizeof(character));
    if (!NT_SUCCESS(status)) {
        if (written) *written=0;
        SetLastError(ntstatus_to_win32(status)); return 0;
    }
    return FillConsoleOutputCharacterA(console,byte,count,origin,written);
}
__declspec(dllexport) COORD GetLargestConsoleWindowSize(HANDLE console)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(console,&info)) return (COORD){0,0};
    return info.MaximumWindowSize;
}
__declspec(dllexport) BOOL SetConsoleScreenBufferSize(HANDLE console, COORD size)
{ (void)console; (void)size; SetLastError(50); return 0; }
__declspec(dllexport) BOOL SetConsoleWindowInfo(HANDLE console, BOOL absolute,
    const SMALL_RECT *window)
{ (void)console; (void)absolute; (void)window; SetLastError(50); return 0; }
__declspec(dllexport) BOOL FlushConsoleInputBuffer(HANDLE console)
{ (void)console; SetLastError(50); return 0; }
__declspec(dllexport) BOOL PeekConsoleInputW(HANDLE console, void *records,
    DWORD capacity, DWORD *read)
{
    (void)console; (void)records; (void)capacity;
    if (read) *read=0;
    SetLastError(50); return 0;
}
__declspec(dllexport) BOOL GetNumberOfConsoleInputEvents(HANDLE console, DWORD *count)
{
    (void)console;
    if (count) *count=0;
    SetLastError(50); return 0;
}
__declspec(dllexport) BOOL SetConsoleCtrlHandler(BOOL (*handler)(DWORD), BOOL add)
{ (void)handler; (void)add; SetLastError(50); return 0; }

extern NTSTATUS RtlOemToUnicodeN(WCHAR *, DWORD, DWORD *, const char *, DWORD);
__declspec(dllexport) BOOL ReadConsoleW(HANDLE input, WCHAR *out, DWORD count,
                                        DWORD *read, void *control)
{
    if (read) *read = 0;
    if (!out || !read) { SetLastError(87); return 0; }
    if (control) { SetLastError(50); return 0; }
    DWORD mode;
    if (!GetConsoleMode(input, &mode)) return 0;
    if (!count) return 1;
    char data[2048];
    DWORD bytes = 0, converted = 0;
    if (count > sizeof(data)) count = sizeof(data);
    if (!ReadFile(input, data, count, &bytes, 0)) return 0;
    NTSTATUS status = RtlOemToUnicodeN(out, count * 2, &converted, data, bytes);
    if (!NT_SUCCESS(status)) { SetLastError(ntstatus_to_win32(status)); return 0; }
    *read = converted / 2;
    if ((mode & 2) && *read && *read < count && out[*read-1] == '\n') {
        out[*read-1] = '\r';
        out[(*read)++] = '\n';
    }
    return 1;
}

typedef struct { WCHAR ch; WORD attribute; } K32_CHAR_INFO;
__declspec(dllexport) BOOL ScrollConsoleScreenBufferW(HANDLE handle,
    const SMALL_RECT *source, const SMALL_RECT *clip, COORD dest, const K32_CHAR_INFO *fill)
{
    if (!source || !fill) { SetLastError(87); return 0; }
    struct {
        SMALL_RECT source, clip;
        COORD dest;
        char ch;
        BYTE attribute;
    } scroll = {*source, clip ? *clip : (SMALL_RECT){0,0,32767,32767},
                dest, ' ', (BYTE)fill->attribute};
    DWORD converted;
    RtlUnicodeToOemN(&scroll.ch, 1, &converted, &fill->ch, 2);
    NTSTATUS status = NtConsoleControlSimple(handle, 14, (ULONGLONG)&scroll, 0, 0, 0);
    if (!NT_SUCCESS(status)) SetLastError(ntstatus_to_win32(status));
    return NT_SUCCESS(status);
}

/* Console-wide properties belong to the attached console even if the
 * application's standard handles have been redirected to pipes. */
static BOOL console_property(DWORD operation, const WCHAR *text, DWORD count, ULONGLONG *result)
{
    HANDLE h = OpenConsoleW(L"CONOUT$", 0xc0000000u, 0, 3);
    if (h == NT_INVALID_HANDLE) return 0;
    NTSTATUS status = NtConsoleControlSimple(h, operation, (ULONGLONG)text, count, 0, result);
    CloseHandle(h);
    if (!NT_SUCCESS(status)) SetLastError(ntstatus_to_win32(status));
    return NT_SUCCESS(status);
}

__declspec(dllexport) BOOL SetConsoleTitleW(const WCHAR *text)
{
    if (!text) { SetLastError(87); return 0; }
    DWORD n = 0;
    while (text[n] && n < 32768) ++n;
    return console_property(15, text, n, 0);
}
__declspec(dllexport) DWORD GetConsoleTitleW(WCHAR *text, DWORD capacity)
{
    ULONGLONG result = 0;
    if (capacity > 32767) capacity = 32767;
    return console_property(16, text, capacity, &result) ? (DWORD)result : 0;
}
__declspec(dllexport) HANDLE GetConsoleWindow(void)
{
    ULONGLONG result = 0;
    return console_property(17, 0, 0, &result) ? (HANDLE)result : 0;
}
__declspec(dllexport) BOOL CmdBatNotification(BOOL start)
{
    return console_property(18, 0, !!start, 0);
}

__declspec(dllexport) DWORD GetVDMCurrentDirectories(DWORD capacity, char *out)
{
    /* DOS drive directories are the hidden =X:=... environment entries. */
    WCHAR *block = GetEnvironmentStringsW();
    if (!block) return 0;
    DWORD used = 0;
    for (WCHAR *s = block; *s;) {
        if (s[0] == '=' && s[1] && s[2] == ':' && s[3] == '=') {
            int n = WideCharToMultiByte(1, 0, s, -1, 0, 0, 0, 0);
            if (n > 0 && out && used + n < capacity)
                WideCharToMultiByte(1, 0, s, -1, out+used, n, 0, 0);
            if (n > 0) used += n;
        }
        while (*s) ++s;
        ++s;
    }
    FreeEnvironmentStringsW(block);
    if (out && used < capacity) out[used] = 0;
    return used ? used + 1 : 0;
}

extern NTSTATUS NtCancelSynchronousIoFile(HANDLE, IO_STATUS_BLOCK *, IO_STATUS_BLOCK *);
__declspec(dllexport) BOOL CancelSynchronousIo(HANDLE thread)
{
    IO_STATUS_BLOCK io = {0};
    NTSTATUS status = NtCancelSynchronousIoFile(thread, 0, &io);
    if (!NT_SUCCESS(status))
        SetLastError(status == (NTSTATUS)0xc0000225 ? 1168 : ntstatus_to_win32(status));
    return NT_SUCCESS(status);
}

/* The executable name selects the console alias and history namespace.
 * Each client owns its name even when several clients share a console. */
static WCHAR console_input_exe[260];
static int console_name_busy;

static void lock_console_name(void)
{
    while (__atomic_exchange_n(&console_name_busy, 1, __ATOMIC_ACQUIRE))
        __asm__ volatile("pause");
}

__declspec(dllexport) BOOL SetConsoleInputExeNameW(const WCHAR *name)
{
    if (!name || !*name) { SetLastError(87); return 0; }
    DWORD n = 0;
    while (n < 259 && name[n]) ++n;
    lock_console_name();
    for (DWORD i = 0; i < n; ++i) console_input_exe[i] = name[i];
    console_input_exe[n] = 0;
    __atomic_store_n(&console_name_busy, 0, __ATOMIC_RELEASE);
    return 1;
}

__declspec(dllexport) DWORD GetConsoleInputExeNameW(DWORD capacity, WCHAR *out)
{
    WCHAR path[260] = {0};
    if (capacity && !out) { SetLastError(87); return 0; }
    GetModuleFileNameW(0, path, 260);
    WCHAR *base = path;
    for (WCHAR *p = path; *p; ++p)
        if (*p == '\\' || *p == '/') base = p + 1;
    lock_console_name();
    const WCHAR *name = *console_input_exe ? console_input_exe : base;
    DWORD n = 0;
    while (name[n]) ++n;
    if (capacity > n)
        for (DWORD i = 0; i <= n; ++i) out[i] = name[i];
    __atomic_store_n(&console_name_busy, 0, __ATOMIC_RELEASE);
    /* Windows reports overflow through LastError even on a TRUE return. */
    if (capacity <= n) SetLastError(111);
    return 1;
}
