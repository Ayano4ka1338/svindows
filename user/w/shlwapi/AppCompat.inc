/* SHELL32.681 forwards to SHLWAPI.461. Window-dependent flags are probed
 * only when requested, since applications may create their windows late. */
__declspec(dllimport) int GetClassNameW(void *, WCHAR *, int);
__declspec(dllimport) void *GetModuleHandleW(const WCHAR *);
__declspec(dllimport) unsigned long GetModuleFileNameW(void *, WCHAR *, unsigned long);
__declspec(dllimport) long RegQueryValueExW(void *, const WCHAR *, unsigned long *,
    unsigned long *, unsigned char *, unsigned long *);

static int compat_window(void *window, long long result)
{
    WCHAR name[64];
    if (!GetClassNameW(window, name, 64)) return 1;
    const WCHAR *prefixes[] = {L"bosa_sdm_", L"File Open Message Window"};
    for (unsigned i = 0; i < 2; ++i) {
        const WCHAR *p = prefixes[i], *q = name;
        while (*p && *p == *q) { ++p; ++q; }
        if (!*p) {
            *(unsigned long *)result = 0x01000100;
            return 0;
        }
    }
    return 1;
}

static unsigned long compat_executable(void)
{
    const unsigned char *base = GetModuleHandleW(0);
    if (!base) return 0;
    const unsigned char *opt = base + *(const unsigned long *)(base + 0x3c) + 24;
    if (*(const unsigned short *)(opt + 48) >= 5) return 0; /* MajorSubsystemVersion */
    WCHAR file[260], key[384];
    unsigned long length = GetModuleFileNameW(0, file, 260);
    if (!length || length >= 260) return 0;
    const WCHAR *leaf = file;
    for (unsigned i = 0; i < length; ++i)
        if (file[i] == '\\' || file[i] == '/') leaf = file + i + 1;
    const WCHAR *root = L"Software\\Microsoft\\Windows\\CurrentVersion\\ShellCompatibility\\Applications\\";
    unsigned n = 0;
    while (*root) key[n++] = *root++;
    while (*leaf) key[n++] = *leaf++;
    key[n] = 0;
    void *opened;
    if (RegOpenKeyExW(SHELL_LOCAL_MACHINE, key, 0, 1, &opened)) return 0;
    static const struct { const WCHAR *name; unsigned long flag; } values[] = {
        {L"ContextMenu",1}, {L"FlushNoWaitAlways",1}, {L"DocObject",2},
        {L"CorelInternetEnum",4}, {L"OldCreateViewWnd",4}, {L"Win95DefView",4},
        {L"MyComputerFirst",8}, {L"OldRegItemGDN",16}, {L"LoadColumnHandler",64},
        {L"ANSI",128}, {L"Win95ShlExec",512}, {L"StarOffice5Printer",1024},
        {L"NoValidateFSIDs",2048}, {L"FileOpenNeedsExt",4096}, {L"Win95BindToObject",8192},
        {L"IgnoreEnumReset",16384}, {L"AnsiDisplayNames",65536}, {L"FileOpenBogusCtrlID",131072},
        {L"ForceLFNIDList",262144}, {L"ReturnAllAttribs",0x2000000}, {L"NoDefViewMsgPump",0x4000000}
    };
    unsigned long flags = 0, size = 0;
    /* Do not apply a constrained rule until its prerequisites can be verified. */
    if (RegQueryValueExW(opened,L"Version",0,0,0,&size) &&
        RegQueryValueExW(opened,L"RequiredFile",0,0,0,&size))
        for (unsigned i = 0; i < sizeof(values) / sizeof(*values); ++i)
            if (!RegQueryValueExW(opened,values[i].name,0,0,0,&size)) flags |= values[i].flag;
    RegCloseKey(opened);
    return flags;
}

unsigned long SHGetAppCompatFlags(unsigned long mask)
{
    static unsigned long windows = 0x80000000u, image = 0x80000000u;
    unsigned long a = __atomic_load_n(&windows, __ATOMIC_ACQUIRE);
    unsigned long b = __atomic_load_n(&image, __ATOMIC_ACQUIRE);
    if ((mask & 0x01000100) && a == 0x80000000u) {
        unsigned long found = 0;
        EnumWindows(compat_window, (long long)&found);
        if (__atomic_compare_exchange_n(&windows, &a, found, 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) a = found;
    }
    if ((mask & ~0x01000100u) && b == 0x80000000u) {
        unsigned long found = compat_executable();
        if (__atomic_compare_exchange_n(&image, &b, found, 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) b = found;
    }
    return a | (b & 0x7fffffffu);
}
