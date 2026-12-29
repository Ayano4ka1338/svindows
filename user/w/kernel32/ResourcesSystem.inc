/* PE resources, local memory, FLS, system information and code pages.
 * Included by the owning translation unit. */
/* ------------------------------------------------------------------ */
/* PE resource directory                                              */
/* ------------------------------------------------------------------ */

/* IMAGE_RESOURCE_DIRECTORY: 16 bytes, with the two entry counts at +12 and
 * +14 and the entry array immediately after. Characteristics and TimeDateStamp
 * are DWORDs -- declaring them as WORDs shrinks the header to 12 bytes, which
 * reads the counts out of MajorVersion/MinorVersion and puts the entry array
 * four bytes too early, so every lookup walks garbage. */
typedef struct _RES_DIRECTORY {
    DWORD Characteristics;
    DWORD TimeDateStamp;
    WORD  MajorVersion;
    WORD  MinorVersion;
    WORD  NumberOfNamedEntries;
    WORD  NumberOfIdEntries;
} RES_DIRECTORY;

typedef struct _RES_ENTRY {
    DWORD NameOrId;
    DWORD OffsetToData;
} RES_ENTRY;

typedef struct _RES_DATA_ENTRY {
    DWORD DataRva;
    DWORD Size;
    DWORD CodePage;
    DWORD Reserved;
} RES_DATA_ENTRY;

#define RES_NAME_IS_STRING 0x80000000u
#define RES_SUBDIR         0x80000000u

/* The resource data directory's RVA. A localized binary's .mui companion is a
 * machine-neutral PE32 image, and PE32 puts the data directory at optional
 * header + 96 rather than + 112 -- reading it at the 64-bit offset yields
 * garbage, which is exactly what made every resource lookup in a .mui miss. */
static DWORD res_dir_rva(BYTE *base)
{
    if (!base)
        base = (BYTE *)NtCurrentPeb()->ImageBaseAddress;
    DWORD pe = *(DWORD *)(base + 0x3C);
    BYTE *opt = base + pe + 24;
    WORD magic = *(WORD *)opt;
    DWORD directories = (magic == 0x010B) ? 96 : 112;
    return *(DWORD *)(opt + directories + 2 * 8);
}

static BYTE *res_section(BYTE *base)
{
    if (!base)
        base = (BYTE *)NtCurrentPeb()->ImageBaseAddress;
    DWORD rva = res_dir_rva(base);
    return rva ? base + rva : 0;
}


static WCHAR wide_lower(WCHAR c);

static const RES_ENTRY *res_find_entry(const BYTE *root,
                                       const RES_DIRECTORY *dir,
                                       const void *id)
{
    const RES_ENTRY *entries = (const RES_ENTRY *)(dir + 1);
    WORD total = (WORD)(dir->NumberOfNamedEntries + dir->NumberOfIdEntries);
    BOOL by_name = ((ULONGLONG)id >> 16) != 0;
    for (WORD i = 0; i < total; i++) {
        if (by_name) {
            if (entries[i].NameOrId & RES_NAME_IS_STRING) {
                const WCHAR *p = (const WCHAR *)(root + (entries[i].NameOrId & 0x7FFFFFFFu));
                WORD len = *p++;
                const WCHAR *want = (const WCHAR *)id;
                WORD j = 0;
                while (j < len && want[j] && wide_lower(p[j]) == wide_lower(want[j]))
                    j++;
                if (j == len && !want[j])
                    return &entries[i];
            }
        } else {
            if (!(entries[i].NameOrId & RES_NAME_IS_STRING) &&
                (WORD)entries[i].NameOrId == (WORD)(ULONGLONG)id)
                return &entries[i];
        }
    }
    return 0;
}

/* A resource tree is normally three levels deep (type / name / language), but
 * it is legal for a level to end in a data entry instead of another directory,
 * and the .mui companions do exactly that: their string blocks sit directly
 * under the name level with no language directory at all. Treating a leaf as a
 * failure made every lookup in a .mui miss. */
static void *res_walk(BYTE *res, const void *type, const void *name,
                      WORD lang)
{
    const RES_ENTRY *e = res_find_entry(res, (const RES_DIRECTORY *)res, type);
    if (!e)
        return 0;
    if (!(e->OffsetToData & RES_SUBDIR))
        return (void *)(res + e->OffsetToData);
    e = res_find_entry(res, (const RES_DIRECTORY *)(res +
                       (e->OffsetToData & 0x7FFFFFFFu)), name);
    if (!e)
        return 0;
    if (!(e->OffsetToData & RES_SUBDIR))
        return (void *)(res + e->OffsetToData);
    const RES_DIRECTORY *lang_dir = (const RES_DIRECTORY *)(res +
                                    (e->OffsetToData & 0x7FFFFFFFu));
    const RES_ENTRY *le = (const RES_ENTRY *)(lang_dir + 1);
    WORD total = (WORD)(lang_dir->NumberOfNamedEntries +
                        lang_dir->NumberOfIdEntries);
    for (WORD i = 0; i < total; i++)
        if ((WORD)le[i].NameOrId == lang)
            return res + le[i].OffsetToData;
    return total ? (void *)(res + le[0].OffsetToData) : 0;
}

/*
 * The localized half of a Windows binary's resources lives in a separate
 * resource-only DLL next to it: notepad.exe carries icons, a manifest and a
 * version block, while every UI string sits in notepad.exe.mui. On Windows the
 * fallback is ntdll's alternate-resource-module machinery; here FindResourceEx
 * does it directly, which is where every caller already funnels through.
 *
 * Without this, LoadStringW finds nothing, and a program that checks it loaded
 * all its strings (notepad demands 49 of them) fails in a way that looks like a
 * clean exit with no error at all.
 */
static BYTE *res_mui_base(BYTE *module)
{
    static struct {
        char path[260];
        BYTE *mui;
    } cache[16];
    static unsigned next;
    static unsigned lock;

    if (!module)
        module = (BYTE *)NtCurrentPeb()->ImageBaseAddress;
    char path[260];
    DWORD n = GetModuleFileNameA((HANDLE)module, path, sizeof(path));
    if (!n || n >= sizeof(path) - 12)
        return 0;

    while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {}
    for (unsigned i = 0; i < sizeof(cache) / sizeof(cache[0]); ++i) {
        if (str_eq(cache[i].path, path)) {
            BYTE *mui = cache[i].mui;
            __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
            return mui;
        }
    }
    __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);

    /* A module's MUI resources live in the active language directory. Keep the
     * executable's directory too, so C:\windows7\mspaint.exe can find either
     * C:\windows7\en-US\mspaint.exe.mui or its legacy adjacent copy. */
    char name[260];
    DWORD j = 0;
    DWORD slash = n;
    while (slash && path[slash - 1] != '\\' && path[slash - 1] != '/')
        --slash;
    BOOL already_mui = n >= 4 && path[n - 4] == '.' &&
                       (path[n - 3] == 'm' || path[n - 3] == 'M') &&
                       (path[n - 2] == 'u' || path[n - 2] == 'U') &&
                       (path[n - 1] == 'i' || path[n - 1] == 'I');
    if (already_mui)
        return 0;
    for (DWORD i = 0; i < slash; ++i)
        name[j++] = path[i];
    static const char language_dir[] = "en-US\\";
    for (DWORD i = 0; i < sizeof(language_dir) - 1; ++i)
        name[j++] = language_dir[i];
    for (DWORD i = slash; i < n; ++i)
        name[j++] = path[i];
    name[j++] = '.'; name[j++] = 'm'; name[j++] = 'u'; name[j++] = 'i';
    name[j] = 0;

    /* Mapped, not initialized: a resource-only module must never have its entry
     * point called. NtLoadLibrary maps and links the image and stops there,
     * which is what LOAD_LIBRARY_AS_DATAFILE means on Windows. */
    BYTE *mui = (BYTE *)NtLoadLibrary(name);
    if (!mui) {
        /* Preserve the adjacent MUI convention for user files and older
         * application bundles that don't use per-language directories. */
        DWORD j = 0;
        for (DWORD i = 0; i < n; ++i)
            name[j++] = path[i];
        name[j++] = '.'; name[j++] = 'm'; name[j++] = 'u'; name[j++] = 'i';
        name[j] = 0;
        mui = (BYTE *)NtLoadLibrary(name);
    }
    while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {}
    unsigned index = next++ % (sizeof(cache) / sizeof(cache[0]));
    for (DWORD i = 0; i <= n; ++i) cache[index].path[i] = path[i];
    cache[index].mui = mui;
    __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
    return mui;
}

typedef BOOL (*RES_NAME_CALLBACK)(HANDLE, const WCHAR *, WCHAR *, long long);

__declspec(dllexport) BOOL EnumResourceNamesW(HANDLE module, const WCHAR *type,
                                              RES_NAME_CALLBACK callback, long long param)
{
    if (!callback || !type) { SetLastError(87); return 0; }
    BYTE *base = module ? (BYTE *)module : (BYTE *)NtCurrentPeb()->ImageBaseAddress;
    BYTE *root = res_section(base);
    const RES_ENTRY *entry = root ? res_find_entry(root, (const RES_DIRECTORY *)root, type) : 0;
    if (!entry) {
        base = res_mui_base(base);
        root = base ? res_section(base) : 0;
        entry = root ? res_find_entry(root, (const RES_DIRECTORY *)root, type) : 0;
    }
    if (!entry || !(entry->OffsetToData & RES_SUBDIR)) { SetLastError(1813); return 0; }
    BYTE *opt = base + *(DWORD *)(base + 0x3c) + 24;
    DWORD size = *(DWORD *)(opt + 56);
    DWORD rva = (DWORD)(root - base);
    DWORD offset = entry->OffsetToData & ~RES_SUBDIR;
    if (rva >= size || offset > size - rva || size - rva - offset < sizeof(RES_DIRECTORY)) {
        SetLastError(13); return 0;
    }
    const RES_DIRECTORY *dir = (const RES_DIRECTORY *)(root + offset);
    const RES_ENTRY *names = (const RES_ENTRY *)(dir + 1);
    DWORD count = (DWORD)dir->NumberOfNamedEntries + dir->NumberOfIdEntries;
    if (count > (size - rva - offset - sizeof(*dir)) / sizeof(*names)) {
        SetLastError(13); return 0;
    }
    for (DWORD i = 0; i < count; ++i) {
        DWORD id = names[i].NameOrId;
        WCHAR *name = (WCHAR *)(ULONGLONG)(WORD)id;
        if (id & RES_NAME_IS_STRING) {
            DWORD start = id & ~RES_NAME_IS_STRING;
            if (start > size - rva - 2) { SetLastError(13); return 0; }
            const WCHAR *source = (const WCHAR *)(root + start);
            DWORD length = *source++;
            if (length > (size - rva - start - 2) / 2) { SetLastError(13); return 0; }
            name = HeapAlloc(GetProcessHeap(), 0, (length + 1) * sizeof(*name));
            if (!name) { SetLastError(8); return 0; }
            for (DWORD j = 0; j < length; ++j) name[j] = source[j];
            name[length] = 0;
        }
        BOOL more = callback(module, type, name, param);
        if (id & RES_NAME_IS_STRING) HeapFree(GetProcessHeap(), 0, name);
        if (!more) { SetLastError(15106); return 0; }
    }
    return 1;
}

__declspec(dllexport) HANDLE FindResourceExW(HANDLE module, const WCHAR *type,
                                             const WCHAR *name, WORD lang)
{
    BYTE *res = res_section((BYTE *)module);
    void *found = res ? res_walk(res, type, name, lang) : 0;
    BYTE *mui_base = 0;
    if (!found) {
        mui_base = res_mui_base((BYTE *)module);
        BYTE *mui = mui_base ? res_section(mui_base) : 0;
        if (mui)
            found = res_walk(mui, type, name, lang);
    }
    if (!found)
        SetLastError(res ? 1814 /* RESOURCE_NAME_NOT_FOUND */
                         : 1815 /* RESOURCE_TYPE_NOT_FOUND */);
    return (HANDLE)found;
}

__declspec(dllexport) HANDLE FindResourceW(HANDLE module, const WCHAR *name,
                                           const WCHAR *type)
{
    return FindResourceExW(module, type, name, 0);
}

__declspec(dllexport) HANDLE FindResourceA(HANDLE module, const char *name,
                                          const char *type)
{
    const char *keys[] = {name, type};
    const WCHAR *wide[2] = {0};
    WCHAR *allocated[2] = {0};
    HANDLE heap = GetProcessHeap();
    HANDLE resource = 0;
    DWORD error = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if ((ULONGLONG)keys[i] <= 0xffffu) {
            wide[i] = (const WCHAR *)keys[i];
            continue;
        }
        int count = MultiByteToWideChar(0, 0, keys[i], -1, 0, 0);
        if (count <= 0) { error = GetLastError(); break; }
        allocated[i] = HeapAlloc(heap, 0, (SIZE_T)count * sizeof(WCHAR));
        if (!allocated[i]) { error = 8; break; }
        if (!MultiByteToWideChar(0, 0, keys[i], -1, allocated[i], count)) {
            error = GetLastError();
            break;
        }
        wide[i] = allocated[i];
    }
    if (!error) {
        resource = FindResourceW(module, wide[0], wide[1]);
        if (!resource) error = GetLastError();
    }
    for (unsigned i = 0; i < 2; ++i)
        if (allocated[i]) HeapFree(heap, 0, allocated[i]);
    if (error) SetLastError(error);
    return resource;
}

/* An HRSRC belongs to the PE directory containing its data entry. Nearby
 * resource-only images can be separated by as little as 64 KiB. */
static BOOL res_contains_entry(BYTE *base, const RES_DATA_ENTRY *entry)
{
    BYTE *opt = base + *(DWORD *)(base + 0x3c) + 24;
    DWORD image = *(DWORD *)(opt + 56);
    DWORD rva = res_dir_rva(base);
    DWORD size = *(DWORD *)(opt + (*(WORD *)opt == 0x10b ? 96 : 112) + 20);
    if (!rva || rva >= image || size > image - rva || size < sizeof(*entry))
        return 0;
    return (ULONGLONG)entry - (ULONGLONG)(base + rva) <= size - sizeof(*entry);
}

__declspec(dllexport) HANDLE LoadResource(HANDLE module, HANDLE res)
{
    if (!res) return 0;
    const RES_DATA_ENTRY *entry = res;
    BYTE *base = module ? module : NtCurrentPeb()->ImageBaseAddress;
    if (!res_contains_entry(base, entry)) {
        base = res_mui_base(base);
        if (!base || !res_contains_entry(base, entry)) {
            SetLastError(1812);
            return 0;
        }
    }
    BYTE *opt = base + *(DWORD *)(base + 0x3c) + 24;
    DWORD size = *(DWORD *)(opt + 56);
    if (entry->DataRva >= size || entry->Size > size - entry->DataRva) {
        SetLastError(13);
        return 0;
    }
    return base + entry->DataRva;
}

__declspec(dllexport) void *LockResource(HANDLE res)
{
    return res;
}

__declspec(dllexport) DWORD SizeofResource(HANDLE module, HANDLE res)
{
    (void)module;
    return res ? ((RES_DATA_ENTRY *)res)->Size : 0;
}

__declspec(dllexport) BOOL FreeResource(HANDLE res)
{
    (void)res;
    return 1;
}

typedef BOOL (*ENUMRESLANGPROCW_K)(HANDLE, const WCHAR *, const WCHAR *,
                                   WORD, LONG_PTR);

__declspec(dllexport) BOOL EnumResourceLanguagesW(HANDLE module,
                                                  const WCHAR *type,
                                                  const WCHAR *name,
                                                  ENUMRESLANGPROCW_K callback,
                                                  LONG_PTR param)
{
    BYTE *res = res_section((BYTE *)module);
    if (!res)
        return 0;
    const RES_ENTRY *t = res_find_entry(res, (const RES_DIRECTORY *)res, type);
    if (!t || !(t->OffsetToData & RES_SUBDIR))
        return 0;
    const RES_ENTRY *n = res_find_entry(res, (const RES_DIRECTORY *)(res +
                        (t->OffsetToData & 0x7FFFFFFFu)), name);
    if (!n || !(n->OffsetToData & RES_SUBDIR))
        return 0;
    const RES_DIRECTORY *ld = (const RES_DIRECTORY *)(res +
                              (n->OffsetToData & 0x7FFFFFFFu));
    const RES_ENTRY *le = (const RES_ENTRY *)(ld + 1);
    WORD total = (WORD)(ld->NumberOfNamedEntries + ld->NumberOfIdEntries);
    for (WORD i = 0; i < total; i++)
        if (!callback(module, type, name, (WORD)le[i].NameOrId, param))
            break;
    return total != 0;
}

/* String resources live in RT_STRING blocks and, for a localized binary, in a
 * separate .mui image; res_load_string handles both. */
static int res_load_string(HANDLE module, UINT id, WCHAR *buf, int cch,
                           WORD lang);

__declspec(dllexport) int LoadStringW(HANDLE instance, UINT id, WCHAR *buf,
                                      int max_chars)
{
    return res_load_string(instance, id, buf, max_chars, 0);
}

__declspec(dllexport) DWORD CheckForReadOnlyResource(HANDLE module, DWORD flag)
{
    (void)module;
    (void)flag;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Global / Local memory                                               */
/* ------------------------------------------------------------------ */

#define GMEM_ZEROINIT 0x0040u

__declspec(dllexport) void *GlobalAlloc(UINT flags, SIZE_T bytes)
{
    if (!bytes)
        bytes = 1;
    void *p = HeapAlloc(GetProcessHeap(),
                        (flags & GMEM_ZEROINIT) ? HEAP_ZERO_MEMORY : 0, bytes);
    if (!p)
        SetLastError(8);
    return p;
}

__declspec(dllexport) void *GlobalReAlloc(void *h, SIZE_T bytes, UINT flags)
{
    if (!h)
        return 0;
    if (!bytes)
        bytes = 1;
    void *p = HeapReAlloc(GetProcessHeap(),
                          (flags & GMEM_ZEROINIT) ? HEAP_ZERO_MEMORY : 0,
                          h, bytes);
    if (!p)
        SetLastError(8);
    return p;
}

__declspec(dllexport) void *GlobalFree(void *h)
{
    if (h)
        HeapFree(GetProcessHeap(), 0, h);
    return 0;
}

__declspec(dllexport) SIZE_T GlobalSize(void *h)
{
    if (!h) return 0;
    return HeapSize(GetProcessHeap(), 0, h);
}

__declspec(dllexport) void *GlobalLock(void *h)
{
    return h;
}

__declspec(dllexport) BOOL GlobalUnlock(void *h)
{
    (void)h;
    return 1;
}

__declspec(dllexport) void *GlobalHandle(const void *p)
{
    if(!p||HeapSize(GetProcessHeap(),0,p)==(SIZE_T)-1){SetLastError(6);return 0;}
    return (void *)p;
}
__declspec(dllexport) UINT GlobalFlags(const void *p)
{ return p&&HeapSize(GetProcessHeap(),0,p)!=(SIZE_T)-1?0:0x8000u; }

/* ------------------------------------------------------------------ */
/* String comparison and misc helpers                                  */
/* ------------------------------------------------------------------ */

static int wide_cmp(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)*a - (int)*b;
}

static WCHAR wide_lower(WCHAR c)
{
    return (c >= 'A' && c <= 'Z') ? (WCHAR)(c + 32) : c;
}

static WCHAR wide_upper(WCHAR c)
{
    return (c >= 'a' && c <= 'z') ? (WCHAR)(c - 32) : c;
}

__declspec(dllexport) int lstrcmpW(const WCHAR *a, const WCHAR *b)
{
    return wide_cmp(a, b);
}

__declspec(dllexport) int lstrcmpiW(const WCHAR *a, const WCHAR *b)
{
    for (;;) {
        WCHAR ca = wide_lower(*a++);
        WCHAR cb = wide_lower(*b++);
        if (ca != cb || !ca)
            return (int)ca - (int)cb;
    }
}

__declspec(dllexport) int lstrcmpA(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

__declspec(dllexport) int lstrcmpiA(const char *a, const char *b)
{
    for (;;) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb || !ca)
            return (int)(unsigned char)ca - (int)(unsigned char)cb;
    }
}

__declspec(dllexport) int MulDiv(int a, int b, int c)
{
    if (!c)
        return -1;
    long long rounded = c > 0 ? c / 2 : -(c / 2);
    long long r = ((long long)a * b + rounded) / c;
    return (int)r;
}

/* ------------------------------------------------------------------ */
/* Fiber-local storage                                                 */
/* ------------------------------------------------------------------ */

static void *g_fls_slots[128];
static void *g_fls_callbacks[128];
static DWORD g_fls_taken[128];

__declspec(dllexport) DWORD FlsAlloc(void *callback)
{
    for (DWORD i = 1; i < 128; i++) {
        if (__sync_bool_compare_and_swap(&g_fls_taken[i], 0, 1)) {
            g_fls_callbacks[i] = callback;
            g_fls_slots[i] = 0;
            return i;
        }
    }
    SetLastError(87);
    return 0xFFFFFFFFu;
}

__declspec(dllexport) BOOL FlsFree(DWORD index)
{
    if (index >= 128 || !g_fls_taken[index]) {
        SetLastError(87);
        return 0;
    }
    g_fls_taken[index] = 0;
    g_fls_callbacks[index] = 0;
    g_fls_slots[index] = 0;
    return 1;
}

__declspec(dllexport) void *FlsGetValue(DWORD index)
{
    return index < 128 ? g_fls_slots[index] : 0;
}

__declspec(dllexport) BOOL FlsSetValue(DWORD index, void *value)
{
    if (index >= 128 || !g_fls_taken[index])
        return 0;
    g_fls_slots[index] = value;
    return 1;
}

/* ------------------------------------------------------------------ */
/* System information and code pages                                   */
/* ------------------------------------------------------------------ */

typedef struct _SYSTEM_INFO_K {
    DWORD     dwOemId;
    DWORD     dwPageSize;
    void     *lpMinimumApplicationAddress;
    ULONGLONG lpMaximumApplicationAddress;
    ULONGLONG dwActiveProcessorMask;
    DWORD     dwNumberOfProcessors;
    DWORD     dwProcessorType;
    DWORD     dwAllocationGranularity;
    WORD      wProcessorLevel;
    WORD      wProcessorRevision;
} SYSTEM_INFO_K;

__declspec(dllexport) void GetSystemInfo(SYSTEM_INFO_K *info)
{
    if (!info)
        return;
    memset(info, 0, sizeof(*info));
    info->dwOemId = 9; /* PROCESSOR_ARCHITECTURE_AMD64 */
    info->dwPageSize = 4096;
    info->lpMinimumApplicationAddress = (void *)0x10000;
    info->lpMaximumApplicationAddress = 0x7FFFFFFEFFFFULL;
    info->dwActiveProcessorMask = 1;
    info->dwNumberOfProcessors = 1;
    info->dwProcessorType = 586;
    info->dwAllocationGranularity = 65536;
    info->wProcessorLevel = 6;
    info->wProcessorRevision = 1;
}

__declspec(dllexport) void GetNativeSystemInfo(SYSTEM_INFO_K *info)
{
    GetSystemInfo(info);
}

__declspec(dllexport) void GetStartupInfoW(void *info)
{
    if (!info)
        return;
    memset(info, 0, 104);
    *(DWORD *)info = 104;
}

__declspec(dllexport) UINT GetACP(void)
{
    return 1252;
}

__declspec(dllexport) UINT GetOEMCP(void)
{
    return 437;
}

__declspec(dllexport) BOOL IsValidCodePage(UINT code_page)
{
    return code_page == 437 || code_page == 1252 || code_page == 65001;
}

typedef struct _CPINFO_K {
    UINT MaxCharSize;
    BYTE DefaultChar[2];
    BYTE LeadByte[12];
} CPINFO_K;

__declspec(dllexport) BOOL GetCPInfo(UINT code_page, CPINFO_K *out)
{
    if (!out || !IsValidCodePage(code_page)) {
        SetLastError(87);
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->MaxCharSize = code_page == 65001 ? 4 : 1;
    out->DefaultChar[0] = '?';
    return 1;
}

#define LCMAP_LOWERCASE 0x100u
#define LCMAP_UPPERCASE 0x200u

__declspec(dllexport) int LCMapStringW(DWORD locale, DWORD flags,
                                       const WCHAR *src, int src_len,
                                       WCHAR *dst, int dst_len)
{
    (void)locale;
    if (!src || (flags & ~(LCMAP_LOWERCASE | LCMAP_UPPERCASE)))
        return 0;
    int n = src_len < 0 ? lstrlenW(src) : src_len;
    int cap = dst_len < 0 ? n : dst_len;
    int m = n < cap ? n : cap;
    if (dst) {
        for (int i = 0; i < m; i++)
            dst[i] = (flags & LCMAP_UPPERCASE) ? wide_upper(src[i])
                                               : wide_lower(src[i]);
    }
    return m;
}

__declspec(dllexport) BOOL GetStringTypeW(DWORD type, const WCHAR *src,
                                          int len, WORD *out)
{
    if (type != 1 || !src || !out)
        return 0;
    if (len < 0)
        len = lstrlenW(src);
    for (int i = 0; i < len; i++) {
        WCHAR c = src[i];
        WORD f;
        if (c >= 'A' && c <= 'Z') f = 0x0101;
        else if (c >= 'a' && c <= 'z') f = 0x0102;
        else if (c >= '0' && c <= '9') f = 0x0104;
        else if (c == ' ' || (c >= 0x09 && c <= 0x0D)) f = 0x0108;
        else if (c < 0x20 || c == 0x7F) f = 0x0020;
        else f = 0x0010;
        out[i] = f;
    }
    return 1;
}

__declspec(dllexport) BOOL GetStringTypeExW(DWORD locale, DWORD type,
                                            const WCHAR *src, int len,
                                            WORD *out)
{
    (void)locale;
    return GetStringTypeW(type, src, len, out);
}

__declspec(dllexport) void OutputDebugStringA(const char *text)
{
    (void)text;
}

