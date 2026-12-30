/* Command line, atoms, path helpers and Win32 string APIs.
 * Included by the owning translation unit. */
/* ------------------------------------------------------------------ */
/* Command line (from PEB->ProcessParameters)                          */
/* ------------------------------------------------------------------ */

static char g_cmdline[768];
static WCHAR g_empty_wcmdline[1];

__declspec(dllexport) char *GetCommandLineA(void)
{
    PEB *peb = NtCurrentPeb();
    unsigned char *pp = (unsigned char *)peb->ProcessParameters;
    if (pp) {
        /* CommandLine UNICODE_STRING at offset 0x70; Buffer at +8. */
        WORD len = *(WORD *)(pp + 0x70) / 2;
        WCHAR *buf = *(WCHAR **)(pp + 0x78);
        unsigned i = 0;
        for (; i < len && i < sizeof(g_cmdline) - 1 && buf[i]; i++)
            g_cmdline[i] = (char)buf[i];
        g_cmdline[i] = 0;
    }
    return g_cmdline;
}

__declspec(dllexport) WCHAR *GetCommandLineW(void)
{
    PEB *peb = NtCurrentPeb();
    unsigned char *pp = (unsigned char *)peb->ProcessParameters;
    if (pp) {
        WCHAR *buffer = *(WCHAR **)(pp + 0x78);
        if (buffer)
            return buffer;
    }
    return g_empty_wcmdline;
}

__declspec(dllexport) WORD GetUserDefaultUILanguage(void)
{
    return 0x0409; /* en-US, matching the supplied inbox binaries */
}

__declspec(dllexport) BOOL GetVersionExW(void *version_info)
{
    if (!version_info)
        return 0;
    DWORD size = *(DWORD *)version_info;
    if (size < 20)
        return 0;
    DWORD *v = (DWORD *)version_info;
    v[1] = 10;       /* major */
    v[2] = 0;        /* minor */
    v[3] = 14393;    /* advertised compatibility build */
    v[4] = 2;        /* VER_PLATFORM_WIN32_NT */
    /* OSVERSIONINFOEXW fields follow the fixed 128-WCHAR service-pack
     * string. Paint reads wProductType during startup, so leave a complete,
     * valid client-workstation structure when the caller supplied it. */
    if (size >= 284) {
        WCHAR *service_pack = (WCHAR *)((BYTE *)version_info + 20);
        for (DWORD i = 0; i < 128; i++) service_pack[i] = 0;
        WORD *extended = (WORD *)((BYTE *)version_info + 276);
        extended[0] = 0; /* service-pack major */
        extended[1] = 0; /* service-pack minor */
        extended[2] = 0; /* suite mask */
        BYTE *tail = (BYTE *)version_info + 282;
        tail[0] = 1; /* VER_NT_WORKSTATION */
        tail[1] = 0;
    }
    return 1;
}
__declspec(dllexport) DWORD GetVersion(void)
{ return (DWORD)10 | ((DWORD)0<<8) | ((DWORD)14393<<16); }
__declspec(dllexport) DWORD GetProcessVersion(DWORD process_id)
{
    (void)process_id;
    return 0x000A0000; /* Current Svindows Win32 compatibility version: 10.0. */
}

__declspec(dllexport) BOOL GetVersionExA(void *version_info)
{
    if (!version_info)
        return 0;
    DWORD size = *(DWORD *)version_info;
    if (size < 20)
        return 0;
    DWORD *v = (DWORD *)version_info;
    v[1] = 10;
    v[2] = 0;
    v[3] = 14393;
    v[4] = 2;
    if (size >= 156) {
        char *service_pack = (char *)version_info + 20;
        for (DWORD i = 0; i < 128; i++) service_pack[i] = 0;
        WORD *extended = (WORD *)((BYTE *)version_info + 148);
        extended[0] = 0;
        extended[1] = 0;
        extended[2] = 0;
        BYTE *tail = (BYTE *)version_info + 154;
        tail[0] = 1; /* VER_NT_WORKSTATION */
        tail[1] = 0;
    }
    return 1;
}

__declspec(dllexport) BOOL Wow64DisableWow64FsRedirection(void **old_value)
{
    /* The current kernel has no 32-bit WOW64 filesystem view to redirect. */
    if (old_value) *old_value = 0;
    return 1;
}

__declspec(dllexport) BOOL Wow64RevertWow64FsRedirection(void *old_value)
{
    (void)old_value;
    return 1;
}

__declspec(dllexport) BOOL IsWow64Process(HANDLE process, BOOL *is_wow64)
{
    (void)process;
    if (!is_wow64) { SetLastError(87); return 0; }
    *is_wow64 = 0;
    return 1;
}

typedef LONG (*APP_RECOVERY_CALLBACK)(void *parameter);
__declspec(dllexport) LONG RegisterApplicationRecoveryCallback(
        APP_RECOVERY_CALLBACK callback, void *parameter,
        DWORD ping_interval, DWORD flags)
{
    (void)callback; (void)parameter; (void)ping_interval; (void)flags;
    return 0;
}
__declspec(dllexport) LONG ApplicationRecoveryInProgress(BOOL *cancelled)
{
    if (cancelled) *cancelled = 0;
    return 0;
}
__declspec(dllexport) void ApplicationRecoveryFinished(BOOL success)
{ (void)success; }

__declspec(dllexport) BOOL GetProductInfo(DWORD major, DWORD minor,
                                           DWORD sp_major, DWORD sp_minor,
                                           DWORD *product)
{
    (void)major; (void)minor; (void)sp_major; (void)sp_minor;
    if (!product)
        return 0;
    *product = 0x30; /* PRODUCT_PROFESSIONAL */
    return 1;
}

__declspec(dllexport) void OutputDebugStringW(const WCHAR *text)
{
    (void)text;
}

#define LOCAL_ATOM_CAPACITY 512
#define UINT32_K DWORD
#define UINT_PTR_K unsigned long long
static WCHAR g_atom_names[LOCAL_ATOM_CAPACITY][64];
static WORD g_atom_count;

static BOOL KiParseIntegerAtom(const WCHAR *name, WORD *atom)
{
    UINT_PTR_K address = (UINT_PTR_K)name;
    if (address <= 0xffff) {
        *atom = address < 0xc000 ? (WORD)address : 0;
        return 1;
    }

    if (name[0] != '#' || name[1] < '0' || name[1] > '9')
        return 0;
    DWORD value = 0;
    for (const WCHAR *digit = name + 1; *digit; ++digit) {
        if (*digit < '0' || *digit > '9')
            return 0;
        if (value < 0xc000)
            value = value * 10 + (*digit - '0');
    }
    *atom = value < 0xc000 ? (WORD)value : 0;
    return 1;
}

/* Case-insensitive lookup in the process atom table. */
static WORD KiFindAtomW(const WCHAR *name)
{
    WORD atom;
    if (KiParseIntegerAtom(name, &atom))
        return atom;
    for (WORD i = 0; i < g_atom_count; i++) {
        unsigned j = 0;
        for (;;) {
            WCHAR a = g_atom_names[i][j], b = name[j];
            if (a >= 'A' && a <= 'Z')
                a += 32;
            if (b >= 'A' && b <= 'Z')
                b += 32;
            if (a != b)
                break;
            if (!a)
                return (WORD)(0xc000 + i);
            j++;
        }
    }
    return 0;
}

__declspec(dllexport) WORD GlobalFindAtomW(const WCHAR *name)
{
    return KiFindAtomW(name);
}

__declspec(dllexport) WORD FindAtomW(const WCHAR *name)
{
    return KiFindAtomW(name);
}

/* Minimal shlwapi path helpers (hosted for the api-ms-win-core-shlwapi
 * contracts). Callers expect valid pointers and need separator semantics,
 * not the full canonicalization rules. */
static const WCHAR *KiPathSkipRootLike(const WCHAR *path)
{
    /* Past the last separator, or the start when there is none. */
    const WCHAR *last = path;
    for (const WCHAR *p = path; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            last = p + 1;
    return last;
}

__declspec(dllexport) const WCHAR *PathFindFileNameW(const WCHAR *path)
{
    if (!path)
        return 0;
    return KiPathSkipRootLike(path);
}

__declspec(dllexport) const WCHAR *PathFindExtensionW(const WCHAR *path)
{
    if (!path)
        return 0;
    const WCHAR *name = KiPathSkipRootLike(path);
    const WCHAR *dot = 0;
    for (const WCHAR *p = name; *p; p++)
        if (*p == '.')
            dot = p;
    return dot ? dot : name; /* points at the NUL when there is no dot */
}

__declspec(dllexport) const char *PathFindFileNameA(const char *path)
{
    if (!path)
        return 0;
    const char *last = path;
    for (const char *p = path; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            last = p + 1;
    return last;
}

__declspec(dllexport) const char *PathFindExtensionA(const char *path)
{
    if (!path)
        return 0;
    const char *name = PathFindFileNameA(path);
    const char *dot = 0;
    for (const char *p = name; *p; p++)
        if (*p == '.')
            dot = p;
    return dot ? dot : name;
}

__declspec(dllexport) WORD GlobalAddAtomW(const WCHAR *name)
{
    WORD atom;
    if (KiParseIntegerAtom(name, &atom))
        return atom;
    atom = KiFindAtomW(name);
    if (atom)
        return atom;
    if (g_atom_count >= LOCAL_ATOM_CAPACITY)
        return 0;
    WORD slot = g_atom_count++;
    unsigned j = 0;
    for (; name[j] && j < 63; j++)
        g_atom_names[slot][j] = name[j];
    g_atom_names[slot][j] = 0;
    return (WORD)(0xc000 + slot);
}

/* The A variants see ASCII names; widen in place before the shared lookup. */
__declspec(dllexport) WORD GlobalAddAtomA(const char *name)
{
    if ((UINT_PTR_K)name <= 0xffff)
        return GlobalAddAtomW((const WCHAR *)name);
    WCHAR wide[64];
    unsigned i = 0;
    for (; name[i] && i < 63; i++)
        wide[i] = (WCHAR)(unsigned char)name[i];
    wide[i] = 0;
    return GlobalAddAtomW(wide);
}

__declspec(dllexport) WORD GlobalFindAtomA(const char *name)
{
    if ((UINT_PTR_K)name <= 0xffff)
        return KiFindAtomW((const WCHAR *)name);
    WCHAR wide[64];
    unsigned i = 0;
    for (; name[i] && i < 63; i++)
        wide[i] = (WCHAR)(unsigned char)name[i];
    wide[i] = 0;
    return KiFindAtomW(wide);
}

__declspec(dllexport) WORD AddAtomA(const char *name)
{
    return GlobalAddAtomA(name);
}

__declspec(dllexport) WORD AddAtomW(const WCHAR *name)
{
    return GlobalAddAtomW(name);
}

__declspec(dllexport) WORD FindAtomA(const char *name)
{
    return GlobalFindAtomA(name);
}

__declspec(dllexport) WORD GlobalAddAtomExW(const WCHAR *name, DWORD flags)
{
    (void)flags;
    return GlobalAddAtomW(name);
}

__declspec(dllexport) WORD GlobalAddAtomExA(const char *name, DWORD flags)
{
    (void)flags;
    return GlobalAddAtomA(name);
}

/* Deleting keeps the slot: per-atom reference counting is not worth a table
 * yet, and USER only deletes classes at process exit. */
__declspec(dllexport) WORD GlobalDeleteAtom(WORD atom)
{
    return 0;
}

__declspec(dllexport) WORD DeleteAtom(WORD atom)
{
    return 0;
}

static UINT32_K KiAtomNameToWide(WORD atom, WCHAR *out, UINT32_K capacity)
{
    if (!out || !capacity)
        return 0;
    if (atom < 0xC000) {
        /* Integer atoms stringify as "#123". */
        char digits[8];
        int n = 0;
        if (!atom)
            n = 1, digits[0] = '0';
        for (WORD v = atom; v; v /= 10)
            digits[n++] = (char)('0' + v % 10);
        UINT32_K len = 0;
        out[len++] = '#';
        while (n && len + 1 < capacity)
            out[len++] = digits[--n];
        out[len] = 0;
        return len;
    }
    WORD slot = atom - 0xC000;
    if (slot >= g_atom_count)
        return 0;
    UINT32_K len = 0;
    while (g_atom_names[slot][len] && len + 1 < capacity) {
        out[len] = g_atom_names[slot][len];
        len++;
    }
    out[len] = 0;
    return len;
}

__declspec(dllexport) UINT32_K GlobalGetAtomNameW(WORD atom, WCHAR *out,
                                                UINT32_K capacity)
{
    return KiAtomNameToWide(atom, out, capacity);
}

__declspec(dllexport) UINT32_K GetAtomNameW(WORD atom, WCHAR *out,
                                          UINT32_K capacity)
{
    return KiAtomNameToWide(atom, out, capacity);
}

__declspec(dllexport) UINT32_K GlobalGetAtomNameA(WORD atom, char *out,
                                                UINT32_K capacity)
{
    WCHAR wide[64];
    UINT32_K len = KiAtomNameToWide(atom, wide, 64);
    if (!len || !out || !capacity)
        return 0;
    if (len >= capacity)
        len = capacity - 1;
    for (UINT32_K i = 0; i < len; i++)
        out[i] = (char)wide[i];
    out[len] = 0;
    return len;
}

__declspec(dllexport) UINT32_K GetAtomNameA(WORD atom, char *out,
                                          UINT32_K capacity)
{
    return GlobalGetAtomNameA(atom, out, capacity);
}

/* ------------------------------------------------------------------ */
/* String helpers                                                      */
/* ------------------------------------------------------------------ */

__declspec(dllexport) int lstrlenA(const char *s)
{
    int n = 0;
    while (s && s[n])
        n++;
    return n;
}

__declspec(dllexport) char *lstrcpyA(char *dst, const char *src)
{
    char *d = dst;
    while ((*d++ = *src++))
        ;
    return dst;
}

__declspec(dllexport) char *lstrcatA(char *dst, const char *src)
{
    char *d = dst;
    while (*d)
        d++;
    while ((*d++ = *src++))
        ;
    return dst;
}

__declspec(dllexport) int lstrlenW(const WCHAR *s)
{
    int n = 0;
    while (s && s[n]) n++;
    return n;
}
__declspec(dllexport) WCHAR *lstrcpyW(WCHAR *dst,const WCHAR *src)
{ WCHAR *out=dst;while((*dst++=*src++));return out; }
__declspec(dllexport) WCHAR *lstrcpynW(WCHAR *dst, const WCHAR *src, int count)
{
    int i = 0;
    if (!dst || count <= 0)
        return dst;
    if (!src) {
        dst[0] = 0;
        return dst;
    }
    while (i + 1 < count && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
    return dst;
}
__declspec(dllexport) WCHAR *lstrcatW(WCHAR *dst,const WCHAR *src)
{ WCHAR *out=dst;while(*dst)dst++;while((*dst++=*src++));return out; }

#include "UnicodeUpper.inc"

static WCHAR nls_fold_w(WCHAR c)
{
    unsigned left = 0, right = sizeof(g_unicode_upper) /
                                     sizeof(g_unicode_upper[0]);
    while (left < right) {
        unsigned mid = left + (right - left) / 2;
        if (g_unicode_upper[mid].From < c) left = mid + 1;
        else right = mid;
    }
    return left < sizeof(g_unicode_upper) / sizeof(g_unicode_upper[0]) &&
           g_unicode_upper[left].From == c ? g_unicode_upper[left].To : c;
}

static BYTE nls_fold_a(BYTE c)
{
    return (c >= 'a' && c <= 'z') ? (BYTE)(c - ('a' - 'A')) : c;
}

__declspec(dllexport) DWORD GetThreadLocale(void)
{
    return LANG_ENGLISH_US;
}

__declspec(dllexport) DWORD GetUserDefaultLCID(void)
{
    return LANG_ENGLISH_US;
}

__declspec(dllexport) WORD GetUserDefaultLangID(void)
{
    return (WORD)(GetUserDefaultLCID() & 0xffff);
}

static DWORD copy_system_directory(WCHAR *buffer, DWORD capacity,
                                   const WCHAR *path, DWORD length)
{
    if (!buffer || capacity <= length) {
        if (buffer && capacity) buffer[0] = 0;
        SetLastError(122); /* ERROR_INSUFFICIENT_BUFFER */
        return length + 1;
    }
    for (DWORD i = 0; i <= length; i++) buffer[i] = path[i];
    return length;
}

__declspec(dllexport) DWORD GetWindowsDirectoryW(WCHAR *buffer, DWORD capacity)
{
    static const WCHAR path[] = {'C',':','\\','W','I','N','D','O','W','S',0};
    return copy_system_directory(buffer, capacity, path, 10);
}

__declspec(dllexport) DWORD GetSystemDirectoryW(WCHAR *buffer, DWORD capacity)
{
    static const WCHAR path[] = {'C',':','\\','W','I','N','D','O','W','S','\\',
                                  'S','Y','S','T','E','M','3','2',0};
    return copy_system_directory(buffer, capacity, path, 19);
}
__declspec(dllexport) DWORD GetSystemDirectoryA(char *buffer,DWORD capacity)
{
    WCHAR wide[32];DWORD n=GetSystemDirectoryW(wide,32);
    if(!buffer||capacity<=n)return n+1;
    for(DWORD i=0;i<=n;i++)buffer[i]=(char)wide[i];return n;
}

/* NLS data for the en-US locale currently selected by the process and thread.
 * Unknown locale IDs or information types fail instead of returning values
 * for a different locale. */
typedef struct { DWORD Type; const char *Value; BOOL Numeric; } NLS_FIELD;
static const NLS_FIELD g_nls_en_us[] = {
    {0x0001,"0409",1}, {0x0002,"English (United States)",0},
    {0x0003,"ENU",0}, {0x0005,"1",1}, {0x0006,"United States",0},
    {0x0007,"USA",0}, {0x0009,"0409",1}, {0x000B,"1252",1},
    {0x000C,",",0}, {0x000D,"1",1}, {0x000E,".",0},
    {0x000F,",",0}, {0x0010,"3;0",0}, {0x0011,"2",1},
    {0x0012,"1",1}, {0x0014,"$",0}, {0x0015,"USD",0},
    {0x0016,".",0}, {0x0017,",",0}, {0x0018,"3;0",0},
    {0x0019,"2",1}, {0x001A,"2",1}, {0x001B,"0",1},
    {0x001C,"0",1}, {0x001D,"/",0}, {0x001E,":",0},
    {0x001F,"M/d/yyyy",0}, {0x0020,"dddd, MMMM d, yyyy",0},
    {0x0021,"0",1}, {0x0022,"0",1}, {0x0023,"0",1},
    {0x0028,"AM",0}, {0x0029,"PM",0},
    {0x0059,"en",0}, {0x005A,"US",0}, {0x005C,"en-US",0},
    {0x1001,"English",0}, {0x1002,"United States",0},
    {0x1004,"English (United States)",0}
};

static const NLS_FIELD *nls_field(DWORD locale, DWORD type)
{
    if (locale == 0x0400 || locale == 0x0800) locale = LANG_ENGLISH_US;
    if (locale != LANG_ENGLISH_US) return 0;
    for (DWORD i = 0; i < sizeof(g_nls_en_us)/sizeof(g_nls_en_us[0]); i++)
        if (g_nls_en_us[i].Type == type) return &g_nls_en_us[i];
    return 0;
}

__declspec(dllexport) int GetLocaleInfoW(DWORD locale, DWORD type,
                                          WCHAR *buffer, int capacity)
{
    BOOL number = (type & 0x20000000u) != 0;
    if (capacity < 0 || (type & 0x1fff0000u)) {
        SetLastError(87); return 0;
    }
    const NLS_FIELD *field = nls_field(locale, type & 0xffffu);
    if (!field || (number && !field->Numeric)) {
        SetLastError(87); return 0;
    }
    if (number) {
        if (!capacity) return 2;
        if (!buffer || capacity < 2) { SetLastError(122); return 0; }
        DWORD value = 0;
        for (const char *p = field->Value; *p; p++)
            value = value * (field->Type == 1 || field->Type == 9 ? 16 : 10)
                    + (DWORD)(*p - '0');
        *(DWORD *)buffer = value;
        return 2;
    }
    int length = 0;
    while (field->Value[length]) length++;
    length++;
    if (!capacity) return length;
    if (!buffer || capacity < length) { SetLastError(122); return 0; }
    for (int i = 0; i < length; i++) buffer[i] = (WCHAR)field->Value[i];
    return length;
}

__declspec(dllexport) int GetLocaleInfoA(DWORD locale, DWORD type,
                                          char *buffer, int capacity)
{
    BOOL number = (type & 0x20000000u) != 0;
    if (capacity < 0 || (type & 0x1fff0000u)) {
        SetLastError(87); return 0;
    }
    const NLS_FIELD *field = nls_field(locale, type & 0xffffu);
    if (!field || (number && !field->Numeric)) {
        SetLastError(87); return 0;
    }
    if (number) {
        if (!capacity) return 4;
        if (!buffer || capacity < 4) { SetLastError(122); return 0; }
        DWORD value = 0;
        for (const char *p = field->Value; *p; p++)
            value = value * (field->Type == 1 || field->Type == 9 ? 16 : 10)
                    + (DWORD)(*p - '0');
        *(DWORD *)buffer = value;
        return 4;
    }
    int length = 0;
    while (field->Value[length]) length++;
    length++;
    if (!capacity) return length;
    if (!buffer || capacity < length) { SetLastError(122); return 0; }
    for (int i = 0; i < length; i++) buffer[i] = field->Value[i];
    return length;
}

__declspec(dllexport) int GetLocaleInfoEx(const WCHAR *locale_name,
                                           DWORD type, WCHAR *buffer,
                                           int capacity)
{
    /* Svindows currently exposes the en-US NLS table as its process locale.
     * NULL is LOCALE_NAME_USER_DEFAULT; accept the matching explicit name too. */
    if (locale_name && locale_name[0] &&
        !(locale_name[0] == 'e' && locale_name[1] == 'n' &&
          locale_name[2] == '-' && locale_name[3] == 'U' &&
          locale_name[4] == 'S' && !locale_name[5])) {
        SetLastError(87);
        return 0;
    }
    return GetLocaleInfoW(0x0409, type, buffer, capacity);
}

typedef struct _NUMBERFMT_LOCAL {
    DWORD NumDigits, LeadingZero, Grouping;
    const WCHAR *DecimalSeparator, *ThousandSeparator;
    DWORD NegativeOrder;
} NUMBERFMT_LOCAL;

static DWORD nls_copy_separator(const WCHAR *source, WCHAR *out,
                                const WCHAR *fallback)
{
    const WCHAR *text = source ? source : fallback;
    DWORD n = 0;
    while (text[n] && n < 7) { out[n] = text[n]; n++; }
    out[n] = 0;
    return n;
}

__declspec(dllexport) int GetNumberFormatW(DWORD locale, DWORD flags,
    const WCHAR *value, const NUMBERFMT_LOCAL *format, WCHAR *output,
    int capacity)
{
    static const WCHAR decimal_default[] = {'.',0};
    static const WCHAR thousand_default[] = {',',0};
    if (!value || capacity < 0 || (flags & ~0x80000000u) ||
        (locale && locale != 0x0400 && locale != 0x0800 &&
         locale != 0x0409)) {
        SetLastError(87);
        return 0;
    }
    DWORD digits_after = format ? format->NumDigits : 2;
    DWORD grouping = format ? format->Grouping : 3;
    DWORD leading_zero = format ? format->LeadingZero : 1;
    DWORD negative_order = format ? format->NegativeOrder : 1;
    if (digits_after > 18 || grouping > 9 || negative_order > 4) {
        SetLastError(87);
        return 0;
    }
    WCHAR decimal[8], thousand[8];
    DWORD decimal_len = nls_copy_separator(format ? format->DecimalSeparator : 0,
                                           decimal, decimal_default);
    DWORD thousand_len = nls_copy_separator(format ? format->ThousandSeparator : 0,
                                            thousand, thousand_default);
    if (decimal_len > 3 || thousand_len > 3) {
        SetLastError(87);
        return 0;
    }
    const WCHAR *p = value;
    while (*p == ' ' || *p == '\t') p++;
    BOOL negative = 0;
    if (*p == '-' || *p == '+') { negative = *p == '-'; p++; }
    WCHAR integer[128], fraction[32];
    DWORD integer_len = 0, fraction_len = 0;
    BOOL after_decimal = 0, saw_digit = 0;
    while (*p) {
        if (!after_decimal && decimal_len && *p == decimal[0]) {
            BOOL match = 1;
            for (DWORD i = 0; i < decimal_len; ++i)
                if (p[i] != decimal[i]) match = 0;
            if (match) { p += decimal_len; after_decimal = 1; continue; }
        }
        if (*p < '0' || *p > '9') { SetLastError(87); return 0; }
        saw_digit = 1;
        if (after_decimal) {
            if (fraction_len < 31) fraction[fraction_len++] = *p;
        } else if (integer_len < 127) {
            integer[integer_len++] = *p;
        } else { SetLastError(87); return 0; }
        p++;
    }
    if (!saw_digit) { SetLastError(87); return 0; }
    if (!integer_len) integer[integer_len++] = '0';
    DWORD first = 0;
    while (first + 1 < integer_len && integer[first] == '0') first++;
    if (!leading_zero && integer_len == 1 && integer[0] == '0' && fraction_len)
        first = 1;
    DWORD fraction_use = fraction_len < digits_after ? fraction_len : digits_after;
    for (DWORD i = fraction_use; i < digits_after; ++i) fraction[i] = '0';
    if (fraction_len > digits_after && digits_after < 31 &&
        fraction[digits_after] >= '5') {
        DWORD i = digits_after;
        while (i && fraction[i - 1] == '9') fraction[--i] = '0';
        if (i) fraction[i - 1]++;
        else {
            i = integer_len;
            while (i > first && integer[i - 1] == '9') integer[--i] = '0';
            if (i > first) integer[i - 1]++;
            else if (integer_len < 127) {
                integer[first] = '1';
                for (DWORD j = first + 1; j < integer_len; ++j)
                    integer[j] = '0';
                integer[integer_len++] = '0';
            }
        }
    }

    WCHAR result[1024];
    DWORD used = 0;
    if (negative && negative_order == 0) result[used++] = '(';
    else if (negative && (negative_order == 1 || negative_order == 2)) {
        result[used++] = '-'; if (negative_order == 2) result[used++] = ' ';
    }
    for (DWORD i = first; i < integer_len; ++i) {
        result[used++] = integer[i];
        DWORD remaining = integer_len - i - 1;
        if (grouping && remaining && remaining % grouping == 0)
            for (DWORD j = 0; j < thousand_len; ++j) result[used++] = thousand[j];
    }
    if (digits_after) {
        for (DWORD i = 0; i < decimal_len; ++i) result[used++] = decimal[i];
        for (DWORD i = 0; i < digits_after; ++i) result[used++] = fraction[i];
    }
    if (negative && negative_order == 0) result[used++] = ')';
    else if (negative && (negative_order == 3 || negative_order == 4)) {
        if (negative_order == 4) result[used++] = ' ';
        result[used++] = '-';
    }
    result[used] = 0;
    DWORD required = used + 1;
    if (!capacity) return (int)required;
    if (!output || (DWORD)capacity < required) {
        SetLastError(output ? 122 : 87);
        return 0;
    }
    for (DWORD i = 0; i < required; ++i) output[i] = result[i];
    SetLastError(0);
    return (int)required;
}

/* CompareString returns CSTR_LESS_THAN/EQUAL/GREATER_THAN (1/2/3), never
 * strcmp-style zero on success.  Supporting NORM_IGNORECASE is sufficient for
 * command-line parsers and path matching while SVINDOWS remains ASCII-only. */
__declspec(dllexport) int CompareStringW(DWORD locale, DWORD flags,
                                         const WCHAR *a, int a_len,
                                         const WCHAR *b, int b_len)
{
    (void)locale;
    if (!a || !b) return 0;
    if (a_len < 0) a_len = lstrlenW(a);
    if (b_len < 0) b_len = lstrlenW(b);
    int common = a_len < b_len ? a_len : b_len;
    for (int i = 0; i < common; i++) {
        WCHAR ca = (flags & 1) ? nls_fold_w(a[i]) : a[i];
        WCHAR cb = (flags & 1) ? nls_fold_w(b[i]) : b[i];
        if (ca != cb) return ca < cb ? 1 : 3;
    }
    return a_len == b_len ? 2 : (a_len < b_len ? 1 : 3);
}

__declspec(dllexport) int CompareStringEx(const WCHAR *locale, DWORD flags,
                                         const WCHAR *a, int a_len,
                                         const WCHAR *b, int b_len,
                                         const void *version, void *reserved,
                                         long long sort_handle)
{
    if (!a || !b || a_len < -1 || b_len < -1 || version || reserved ||
        sort_handle) {
        SetLastError(87);
        return 0;
    }
    if (flags & ~1u) {
        SetLastError(1004); /* ERROR_INVALID_FLAGS */
        return 0;
    }
    (void)locale; /* Same locale-independent collation as CompareStringW. */
    return CompareStringW(0, flags, a, a_len, b, b_len);
}

__declspec(dllexport) int CompareStringOrdinal(const WCHAR *a, int a_len,
                                               const WCHAR *b, int b_len,
                                               BOOL ignore_case)
{
    if (!a || !b || a_len < -1 || b_len < -1 ||
        (ignore_case != 0 && ignore_case != 1)) {
        SetLastError(87);
        return 0;
    }
    if (a_len == -1) a_len = lstrlenW(a);
    if (b_len == -1) b_len = lstrlenW(b);
    int common = a_len < b_len ? a_len : b_len;
    for (int i = 0; i < common; i++) {
        WCHAR ca = ignore_case ? nls_fold_w(a[i]) : a[i];
        WCHAR cb = ignore_case ? nls_fold_w(b[i]) : b[i];
        if (ca != cb) return ca < cb ? 1 : 3;
    }
    return a_len == b_len ? 2 : (a_len < b_len ? 1 : 3);
}

__declspec(dllexport) int CompareStringA(DWORD locale, DWORD flags,
                                         const char *a, int a_len,
                                         const char *b, int b_len)
{
    (void)locale;
    if (!a || !b) return 0;
    if (a_len < 0) { a_len = 0; while (a[a_len]) a_len++; }
    if (b_len < 0) { b_len = 0; while (b[b_len]) b_len++; }
    int common = a_len < b_len ? a_len : b_len;
    for (int i = 0; i < common; i++) {
        BYTE ca = (BYTE)a[i], cb = (BYTE)b[i];
        if (flags & 1) { ca = nls_fold_a(ca); cb = nls_fold_a(cb); }
        if (ca != cb) return ca < cb ? 1 : 3;
    }
    return a_len == b_len ? 2 : (a_len < b_len ? 1 : 3);
}

__declspec(dllexport) int FindStringOrdinal(DWORD find_flags,
                                            const WCHAR *source,
                                            int source_len,
                                            const WCHAR *value,
                                            int value_len,
                                            BOOL ignore_case)
{
    if (!source || !value) return -1;
    if (source_len < 0) source_len = lstrlenW(source);
    if (value_len < 0) value_len = lstrlenW(value);
    if (value_len > source_len) return -1;
    int first = 0, last = source_len - value_len, step = 1;
    if (find_flags & 1) { first = last; last = 0; step = -1; }
    for (int pos = first;; pos += step) {
        int i = 0;
        for (; i < value_len; i++) {
            WCHAR a = source[pos + i], b = value[i];
            if (ignore_case) { a = nls_fold_w(a); b = nls_fold_w(b); }
            if (a != b) break;
        }
        if (i == value_len) return pos;
        if (pos == last) break;
    }
    return -1;
}

/* Search flags used by the Win32 editor. Comparison shares the same
 * case mapping as CompareStringW; locale-specific collation is unavailable. */
__declspec(dllexport) int FindNLSString(DWORD locale, DWORD flags,
                                        const WCHAR *source, int source_len,
                                        const WCHAR *value, int value_len,
                                        int *found_len)
{
    enum { STARTS_WITH = 0x100000, ENDS_WITH = 0x200000,
           FROM_START = 0x400000, FROM_END = 0x800000 };
    DWORD direction = flags & 0xf00000;
    if (flags & ~0xf00001u ||
        (direction && (direction & (direction - 1)))) {
        SetLastError(1004); /* ERROR_INVALID_FLAGS */
        return -1;
    }
    if (!source || !value || source_len < -1 || value_len < -1 ||
        !source_len || !value_len) {
        SetLastError(87);
        return -1;
    }
    if (source_len == -1) source_len = lstrlenW(source);
    if (value_len == -1) value_len = lstrlenW(value);
    SetLastError(0);
    if (value_len == 0 || value_len > source_len) return -1;
    int last = source_len - value_len;
    int backward = direction == FROM_END || direction == ENDS_WITH;
    for (int pos = backward ? last : 0; ; pos += backward ? -1 : 1) {
        if (CompareStringW(locale, flags & 1, source + pos, value_len,
                           value, value_len) == 2) {
            if (found_len) *found_len = value_len;
            return pos;
        }
        if (direction == STARTS_WITH || direction == ENDS_WITH ||
            pos == (backward ? 0 : last)) return -1;
    }
}

static DWORD fold_decimal_digit(DWORD codepoint)
{
    /* Each Unicode decimal digit set contains ten consecutive code points. */
    static const DWORD zeroes[] = {
        0x0660, 0x06f0, 0x07c0, 0x0966, 0x09e6, 0x0a66, 0x0ae6, 0x0b66,
        0x0be6, 0x0c66, 0x0ce6, 0x0d66, 0x0de6, 0x0e50, 0x0ed0, 0x0f20,
        0x1040, 0x1090, 0x17e0, 0x1810, 0x1946, 0x19d0, 0x1a80, 0x1a90,
        0x1b50, 0x1bb0, 0x1c40, 0x1c50, 0xa620, 0xa8d0, 0xa900, 0xa9d0,
        0xa9f0, 0xaa50, 0xabf0, 0xff10, 0x104a0, 0x10d30, 0x10d40, 0x11066,
        0x110f0, 0x11136, 0x111d0, 0x112f0, 0x11450, 0x114d0, 0x11650, 0x116c0,
        0x116d0, 0x116da, 0x11730, 0x118e0, 0x11950, 0x11bf0, 0x11c50, 0x11d50,
        0x11da0, 0x11de0, 0x11f50, 0x16130, 0x16a60, 0x16ac0, 0x16b50, 0x16d70,
        0x1ccf0, 0x1d7ce, 0x1d7d8, 0x1d7e2, 0x1d7ec, 0x1d7f6, 0x1e140, 0x1e2f0,
        0x1e4f0, 0x1e5f1, 0x1e950, 0x1fbf0,
    };
    if (codepoint < 128) return codepoint;
    for (unsigned i = 0; i < sizeof(zeroes) / sizeof(*zeroes); ++i)
        if (codepoint - zeroes[i] < 10)
            return '0' + codepoint - zeroes[i];
    return codepoint;
}

__declspec(dllexport) int FoldStringW(DWORD flags, const WCHAR *source,
                                      int length, WCHAR *dest, int capacity)
{
    if (flags != 0x80) { /* MAP_FOLDDIGITS */
        SetLastError(1004);
        return 0;
    }
    if (!source || length < -1 || !length || capacity < 0 ||
        (!dest && capacity)) {
        SetLastError(87);
        return 0;
    }
    if (length == -1) length = lstrlenW(source) + 1;

    /* First determine the output size. Folding supplementary digits can
     * shorten the string, so a forward in-place copy is safe. */
    int written = 0;
    for (int pass = 0; pass < 2; ++pass) {
        written = 0;
        for (int i = 0; i < length; ) {
            DWORD ch = source[i];
            int units = 1;
            if (ch >= 0xd800 && ch <= 0xdbff && i + 1 < length &&
                source[i + 1] >= 0xdc00 && source[i + 1] <= 0xdfff) {
                ch = 0x10000 + ((ch - 0xd800) << 10) + (source[i + 1] - 0xdc00);
                units = 2;
            }
            DWORD folded = fold_decimal_digit(ch);
            if (folded == ch && units == 2) {
                WCHAR trail = source[i + 1];
                if (pass) {
                    dest[written] = source[i];
                    dest[written + 1] = trail;
                }
                written += 2;
            } else {
                if (pass) dest[written] = (WCHAR)folded;
                ++written;
            }
            i += units;
        }
        if (!capacity) return written;
        if (written > capacity) {
            SetLastError(122);
            return 0;
        }
    }
    return written;
}

static int wide_ieq(const WCHAR *a, const WCHAR *b)
{
    while (*a && *b) {
        WCHAR ca = (*a >= 'a' && *a <= 'z') ? (WCHAR)(*a - 32) : *a;
        WCHAR cb = (*b >= 'a' && *b <= 'z') ? (WCHAR)(*b - 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == *b;
}

static DWORD copy_wide_value(const WCHAR *value, WCHAR *out, DWORD size)
{
    DWORD n = (DWORD)lstrlenW(value);
    if (!out || size == 0)
        return n + 1;
    if (size <= n) {
        for (DWORD i = 0; i + 1 < size; i++) out[i] = value[i];
        if (size) out[size - 1] = 0;
        return n + 1;
    }
    for (DWORD i = 0; i <= n; i++) out[i] = value[i];
    return n;
}

static unsigned env_busy;
static WCHAR *owned_environment;
static void env_lock(void)
{
    while (__atomic_exchange_n(&env_busy, 1, __ATOMIC_ACQUIRE))
        __asm__ volatile("pause");
}
static void env_unlock(void) { __atomic_store_n(&env_busy, 0, __ATOMIC_RELEASE); }

static WCHAR *copy_environment(void)
{
    PEB *peb = NtCurrentPeb();
    unsigned char *params = peb ? (unsigned char *)peb->ProcessParameters : 0;
    const WCHAR *source = params ? *(WCHAR **)(params + 0x80) : 0;
    DWORD length = 1;
    if (source && *source) {
        const WCHAR *end = source;
        while (*end) {
            while (*end) end++;
            end++;
        }
        length = (DWORD)(end - source) + 1;
    } else {
        length = 2;
    }
    WCHAR *result = HeapAlloc(GetProcessHeap(), 0,
                              (SIZE_T)length * sizeof(WCHAR));
    if (!result) return 0;
    if (source && *source) {
        for (DWORD i = 0; i < length; i++) result[i] = source[i];
    } else {
        result[0] = 0;
        result[1] = 0;
    }
    return result;
}

__declspec(dllexport) WCHAR *GetEnvironmentStringsW(void)
{
    env_lock();
    WCHAR *result = copy_environment();
    env_unlock();
    return result;
}

static void install_environment(WCHAR **slot, WCHAR *block)
{
    WCHAR *old = owned_environment;
    *slot = owned_environment = block;
    if (old) HeapFree(GetProcessHeap(), 0, old);
}

__declspec(dllexport) BOOL SetEnvironmentStringsW(const WCHAR *block)
{
    if (!block) { SetLastError(87); return 0; }
    env_lock();
    SIZE_T length = 0;
    while (block[length]) {
        while (block[length]) ++length;
        ++length;
    }
    length = length ? length + 1 : 2;
    WCHAR *copy = HeapAlloc(GetProcessHeap(), 8, length * sizeof(WCHAR));
    if (copy) {
        if (*block) memcpy(copy, block, length * sizeof(WCHAR));
        install_environment((WCHAR **)((BYTE *)NtCurrentPeb()->ProcessParameters + 0x80), copy);
    }
    env_unlock();
    if (!copy) SetLastError(8);
    return copy != 0;
}

static int env_compare(const WCHAR *entry, const WCHAR *key)
{
    unsigned i = 0;
    while (key[i] && entry[i] && (!i || entry[i] != '=')) {
        int diff = nls_fold_w(entry[i]) - nls_fold_w(key[i]);
        if (diff) return diff;
        ++i;
    }
    return key[i] ? -1 : entry[i] == '=' ? 0 : 1;
}

__declspec(dllexport) BOOL SetEnvironmentVariableW(const WCHAR *name, const WCHAR *value)
{
    if (!name || !*name) { SetLastError(87); return 0; }
    SIZE_T n = 0, v = 0;
    for (; name[n]; ++n) {
        if (n && name[n] == '=') { SetLastError(87); return 0; }
    }
    if (value) while (value[v]) ++v;
    if (v >= 32767 || n >= 32767) { SetLastError(87); return 0; }
    env_lock();
    WCHAR **slot = (WCHAR **)((BYTE *)NtCurrentPeb()->ProcessParameters + 0x80);
    const WCHAR *base = *slot ? *slot : L"", *end = base;
    int found = 0;
    while (*end) {
        if (!env_compare(end, name)) found = 1;
        while (*end) ++end;
        ++end;
    }
    if (!value && !found) { env_unlock(); SetLastError(203); return 0; }
    WCHAR *block = HeapAlloc(GetProcessHeap(), 8, (end-base+n+v+4)*sizeof(WCHAR));
    if (!block) { env_unlock(); SetLastError(8); return 0; }
    WCHAR *dest = block;
    for (const WCHAR *p = base; ; ) {
        int cmp = *p ? env_compare(p, name) : 1;
        if (value && cmp >= 0) {
            memcpy(dest, name, n*2); dest += n;
            *dest++ = '=';
            memcpy(dest, value, (v+1)*2); dest += v+1;
            value = 0;
        }
        if (!*p) break;
        const WCHAR *next = p;
        while (*next) ++next;
        ++next;
        if (cmp) { memcpy(dest, p, (next-p)*2); dest += next-p; }
        p = next;
    }
    install_environment(slot, block);
    env_unlock();
    SetLastError(0);
    return 1;
}

__declspec(dllexport) BOOL FreeEnvironmentStringsW(WCHAR *block)
{
    return block && HeapFree(GetProcessHeap(), 0, block);
}

static const WCHAR *lookup_environment_value(const WCHAR *name)
{
    static const WCHAR path_name[] = {'P','A','T','H',0};
    static const WCHAR path_value[] =
        {'C',':','\\',';','C',':','\\','u','s','r','\\','b','i','n',';',
         'C',':','\\','w','i','n','d','o','w','s','\\','s','y','s','t','e','m',
         '3','2',0};
    static const WCHAR ext_name[] = {'P','A','T','H','E','X','T',0};
    static const WCHAR ext_value[] =
        {'.','C','O','M',';','.','E','X','E',';','.','B','A','T',';',
         '.','C','M','D',0};
    static const WCHAR root_name[] =
        {'S','Y','S','T','E','M','R','O','O','T',0};
    static const WCHAR root_value[] = {'C',':','\\','W','I','N','D','O','W','S',0};
    PEB *peb = NtCurrentPeb();
    unsigned char *params = peb ? (unsigned char *)peb->ProcessParameters : 0;
    const WCHAR *entry = params ? *(WCHAR **)(params + 0x80) : 0;
    if (name && entry) {
        while (*entry) {
            const WCHAR *key = name, *scan = entry;
            while (*key && *scan && *scan != '=') {
                WCHAR a = (*key >= 'a' && *key <= 'z') ? *key - 32 : *key;
                WCHAR b = (*scan >= 'a' && *scan <= 'z') ? *scan - 32 : *scan;
                if (a != b) break;
                key++; scan++;
            }
            if (!*key && *scan == '=')
                return scan + 1;
            while (*entry) entry++;
            entry++;
        }
    }
    const WCHAR *value = 0;
    if (name && wide_ieq(name, path_name)) value = path_value;
    else if (name && wide_ieq(name, ext_name)) value = ext_value;
    else if (name && wide_ieq(name, root_name)) value = root_value;
    if (!value) {
        SetLastError(203); /* ERROR_ENVVAR_NOT_FOUND */
        return 0;
    }
    return value;
}

__declspec(dllexport) DWORD GetEnvironmentVariableW(const WCHAR *name,
                                                     WCHAR *out, DWORD size)
{
    env_lock();
    const WCHAR *value = lookup_environment_value(name);
    DWORD result = value ? copy_wide_value(value, out, size) : 0;
    env_unlock();
    return result;
}

static DWORD expand_environment_pass(const WCHAR *source, WCHAR *out)
{
    DWORD length = 0;
    while (*source) {
        if (*source == '%') {
            const WCHAR *end = source + 1;
            while (*end && *end != '%') end++;
            if (*end == '%' && end > source + 1 &&
                end - source < 260) {
                WCHAR name[260], value[260];
                DWORD count = (DWORD)(end - source - 1);
                for (DWORD i = 0; i < count; i++) name[i] = source[i + 1];
                name[count] = 0;
                DWORD got = GetEnvironmentVariableW(name, value, 260);
                if (got && got < 260) {
                    for (DWORD i = 0; i < got; i++) {
                        if (out) out[length] = value[i];
                        length++;
                    }
                    source = end + 1;
                    continue;
                }
            }
        }
        if (out) out[length] = *source;
        length++;
        source++;
    }
    if (out) out[length] = 0;
    return length;
}

__declspec(dllexport) DWORD ExpandEnvironmentStringsW(const WCHAR *source,
                                                       WCHAR *out, DWORD size)
{
    if (!source || (size && !out)) {
        SetLastError(87);
        return 0;
    }
    DWORD length = expand_environment_pass(source, 0);
    if (size > length) expand_environment_pass(source, out);
    else if (out && size) out[0] = 0;
    return length + 1;
}

__declspec(dllexport) DWORD GetCurrentDirectoryW(DWORD size, WCHAR *out)
{
    static const WCHAR root[] = {'C',':','\\',0};
    PEB *peb = NtCurrentPeb();
    unsigned char *pp = peb ? (unsigned char *)peb->ProcessParameters : 0;
    if (pp) {
        WCHAR *buffer = *(WCHAR **)(pp + 0x40);
        if (buffer)
            return copy_wide_value(buffer, out, size);
    }
    return copy_wide_value(root, out, size);
}

__declspec(dllexport) DWORD GetCurrentDirectoryA(DWORD size, char *out)
{
    WCHAR wide[260];
    DWORD length = GetCurrentDirectoryW(260, wide);
    if (!length || length >= 260) {
        SetLastError(122);
        return 0;
    }
    if (!out || size <= length) {
        SetLastError(122);
        return length + 1;
    }
    for (DWORD i = 0; i <= length; i++)
        out[i] = wide[i] <= 127 ? (char)wide[i] : '?';
    SetLastError(0);
    return length;
}

__declspec(dllexport) BOOL SetCurrentDirectoryW(const WCHAR *path)
{
    if (!path || !*path) { SetLastError(87); return 0; }
    PEB *peb = NtCurrentPeb();
    unsigned char *pp = peb ? (unsigned char *)peb->ProcessParameters : 0;
    if (!pp) { SetLastError(87); return 0; }
    WCHAR *buffer = *(WCHAR **)(pp + 0x40);
    WORD capacity = *(WORD *)(pp + 0x3a);
    WCHAR canonical[260] = {0};
    DWORD length = 0;
    while (length < 260 && path[length]) {
        canonical[length] = path[length];
        length++;
    }
    if (!buffer || length == 260 || (length + 1) * sizeof(WCHAR) > capacity) {
        SetLastError(122);
        return 0;
    }
    extern NTSTATUS NtSetInformationProcess(HANDLE, DWORD, void *, DWORD);
    NTSTATUS status = NtSetInformationProcess((HANDLE)-1, 0x1002,
                                              canonical, sizeof(canonical));
    if (status < 0) {
        SetLastError(status == (NTSTATUS)0xC0000034L ||
                     status == (NTSTATUS)0xC000003AL ? 3 : 87);
        return 0;
    }
    length = 0;
    while (canonical[length]) length++;
    if ((length + 1) * sizeof(WCHAR) > capacity) {
        SetLastError(122);
        return 0;
    }
    for (DWORD i = 0; i <= length; ++i) buffer[i] = canonical[i];
    *(WORD *)(pp + 0x38) = (WORD)(length * sizeof(WCHAR));
    SetLastError(0);
    return 1;
}

__declspec(dllexport) BOOL SetCurrentDirectoryA(const char *path)
{
    if (!path || !*path) { SetLastError(87); return 0; }
    WCHAR wide[260];
    DWORD length = 0;
    while (length < 260 && path[length]) {
        wide[length] = (unsigned char)path[length];
        length++;
    }
    if (length == 260) { SetLastError(122); return 0; }
    wide[length] = 0;
    return SetCurrentDirectoryW(wide);
}

__declspec(dllexport) DWORD GetFullPathNameW(const WCHAR *path, DWORD size,
                                             WCHAR *out, WCHAR **file_part)
{
    if (file_part) *file_part = 0;
    if (!path || !*path || (size && !out)) {
        SetLastError(87);
        return 0;
    }
    WCHAR joined[520], full[260];
    DWORD n = 0;
    if (path[1] == ':') {
        if (path[2] != '\\' && path[2] != '/') {
            SetLastError(87);
            return 0;
        }
    } else if (path[0] == '\\' || path[0] == '/') {
        joined[n++] = 'C'; joined[n++] = ':';
    } else {
        DWORD cwd = GetCurrentDirectoryW(260, joined);
        if (!cwd || cwd >= 260) { SetLastError(206); return 0; }
        n = cwd;
        if (joined[n - 1] != '\\' && joined[n - 1] != '/')
            joined[n++] = '\\';
    }
    DWORD i = 0;
    while (path[i] && n + 1 < 520) joined[n++] = path[i++];
    if (path[i]) { SetLastError(206); return 0; }
    joined[n] = 0;
    if (joined[0] != 'C' && joined[0] != 'c') {
        SetLastError(3);
        return 0;
    }
    full[0] = 'C'; full[1] = ':'; full[2] = '\\';
    DWORD used = 3, scan = 2;
    while (joined[scan] == '\\' || joined[scan] == '/') scan++;
    while (joined[scan]) {
        DWORD start = scan;
        while (joined[scan] && joined[scan] != '\\' && joined[scan] != '/')
            scan++;
        DWORD count = scan - start;
        while (joined[scan] == '\\' || joined[scan] == '/') scan++;
        if (count == 1 && joined[start] == '.') continue;
        if (count == 2 && joined[start] == '.' && joined[start + 1] == '.') {
            if (used > 3) {
                while (used > 3 && full[used - 1] != '\\') used--;
                if (used > 3) used--;
            }
            continue;
        }
        if (used > 3) {
            if (used + 1 >= 260) { SetLastError(206); return 0; }
            full[used++] = '\\';
        }
        if (used + count >= 260) { SetLastError(206); return 0; }
        for (DWORD j = 0; j < count; j++) full[used++] = joined[start + j];
    }
    full[used] = 0;
    DWORD result = copy_wide_value(full, out, size);
    if (file_part && out && size > used && used > 3) {
        *file_part = out + 3;
        for (DWORD j = 3; j < used; j++)
            if (out[j] == '\\') *file_part = out + j + 1;
    }
    SetLastError(0);
    return result;
}

__declspec(dllexport) DWORD GetFileAttributesW(const WCHAR *path);

static BOOL search_path_candidate(const WCHAR *directory, DWORD dir_length,
                                  const WCHAR *file, const WCHAR *extension,
                                  WCHAR *candidate, DWORD *candidate_length)
{
    DWORD n = 0;
    for (DWORD i = 0; i < dir_length; i++) {
        if (n >= 518) return 0;
        candidate[n++] = directory[i];
    }
    if (n && candidate[n - 1] != '\\' && candidate[n - 1] != '/')
        candidate[n++] = '\\';
    DWORD file_start = n;
    while (*file) {
        if (n >= 518) return 0;
        candidate[n++] = *file++;
    }
    BOOL has_extension = 0;
    for (DWORD i = file_start; i < n; i++) {
        if (candidate[i] == '\\' || candidate[i] == '/') has_extension = 0;
        else if (candidate[i] == '.') has_extension = 1;
    }
    if (!has_extension && extension) {
        while (*extension) {
            if (n >= 518) return 0;
            candidate[n++] = *extension++;
        }
    }
    candidate[n] = 0;
    DWORD attributes = GetFileAttributesW(candidate);
    if (attributes == (DWORD)-1 || (attributes & 0x10)) return 0;
    *candidate_length = n;
    return 1;
}

static BOOL search_path_list(const WCHAR *list, const WCHAR *file,
                             const WCHAR *extension, WCHAR *candidate,
                             DWORD *candidate_length)
{
    if (!list) return 0;
    const WCHAR *segment = list;
    for (;;) {
        const WCHAR *end = segment;
        while (*end && *end != ';') end++;
        if (search_path_candidate(segment, (DWORD)(end - segment), file,
                                  extension, candidate, candidate_length))
            return 1;
        if (!*end) break;
        segment = end + 1;
    }
    return 0;
}

__declspec(dllexport) DWORD SearchPathW(const WCHAR *path, const WCHAR *file,
                                        const WCHAR *extension, DWORD capacity,
                                        WCHAR *out, WCHAR **file_part)
{
    if (file_part) *file_part = 0;
    if (!file || !*file || (capacity && !out)) {
        SetLastError(87);
        return 0;
    }
    WCHAR candidate[520];
    DWORD length = 0;
    BOOL found = 0;
    BOOL qualified = file[0] == '\\' || file[0] == '/' ||
                     (file[0] && file[1] == ':');
    if (!qualified)
        for (const WCHAR *p = file; *p; p++)
            if (*p == '\\' || *p == '/') qualified = 1;
    if (qualified)
        found = search_path_candidate(0, 0, file, extension,
                                      candidate, &length);
    else if (path)
        found = search_path_list(path, file, extension,
                                 candidate, &length);
    else {
        WCHAR current[260], env_path[520];
        static const WCHAR system_dir[] =
            {'C',':','\\','W','i','n','d','o','w','s','\\','S','y','s','t','e','m','3','2',0};
        static const WCHAR windows_dir[] =
            {'C',':','\\','W','i','n','d','o','w','s',0};
        static const WCHAR path_name[] = {'P','A','T','H',0};
        DWORD current_len = GetCurrentDirectoryW(260, current);
        if (current_len && current_len < 260)
            found = search_path_candidate(current, current_len, file,
                                          extension, candidate, &length);
        if (!found)
            found = search_path_candidate(system_dir, lstrlenW(system_dir),
                                          file, extension, candidate, &length);
        if (!found)
            found = search_path_candidate(windows_dir, lstrlenW(windows_dir),
                                          file, extension, candidate, &length);
        if (!found) {
            DWORD env_len = GetEnvironmentVariableW(path_name, env_path, 520);
            if (env_len && env_len < 520)
                found = search_path_list(env_path, file, extension,
                                         candidate, &length);
        }
    }
    if (!found) {
        SetLastError(2);
        return 0;
    }
    if (capacity <= length) return length + 1;
    for (DWORD i = 0; i <= length; i++) out[i] = candidate[i];
    if (file_part) {
        *file_part = out;
        for (DWORD i = 0; i < length; i++)
            if (out[i] == '\\' || out[i] == '/') *file_part = out + i + 1;
    }
    return length;
}

__declspec(dllexport) DWORD GetLongPathNameW(const WCHAR *path, WCHAR *out,
                                             DWORD size)
{
    return copy_wide_value(path, out, size);
}
/* Svindows' FAT-backed namespace does not create 8.3 aliases. For paths that
 * resolve to an existing object, the canonical long spelling is therefore
 * also the only usable spelling returned by this API. */
__declspec(dllexport) DWORD GetShortPathNameW(const WCHAR *path, WCHAR *out,
                                              DWORD size)
{
    if(!path)return 0;DWORD attrs=GetFileAttributesW(path);
    if(attrs==(DWORD)-1)return 0;
    return copy_wide_value(path,out,size);
}

__declspec(dllexport) WCHAR *CharUpperW(WCHAR *text)
{
    ULONGLONG value = (ULONGLONG)text;
    if ((value >> 16) == 0) {
        WCHAR c = (WCHAR)value;
        if (c >= 'a' && c <= 'z') c -= 32;
        return (WCHAR *)(ULONGLONG)c;
    }
    for (WCHAR *p = text; p && *p; p++)
        if (*p >= 'a' && *p <= 'z') *p -= 32;
    return text;
}

static BOOL wide_in_set(WCHAR c, const WCHAR *set)
{
    while (set && *set)
        if (c == *set++) return 1;
    return 0;
}

__declspec(dllexport) BOOL StrTrimW(WCHAR *text, const WCHAR *trim)
{
    if (!text || !trim) return 0;
    int start = 0, len = lstrlenW(text);
    while (start < len && wide_in_set(text[start], trim)) start++;
    while (len > start && wide_in_set(text[len - 1], trim)) len--;
    BOOL changed = start != 0 || text[len] != 0;
    int out = 0;
    while (start < len) text[out++] = text[start++];
    text[out] = 0;
    return changed;
}

/* Format an unsigned value into buf (base 10 or 16); returns the length. */
static int fmt_uint(char *buf, ULONGLONG v, int base, int is_signed,
                    long long sv)
{
    char tmp[24];
    int n = 0, len = 0;
    int neg = 0;
    if (is_signed) {
        if (sv < 0) {
            neg = 1;
            v = (ULONGLONG)(-sv);
        } else {
            v = (ULONGLONG)sv;
        }
    }
    if (v == 0)
        tmp[n++] = '0';
    while (v) {
        int d = (int)(v % base);
        tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v /= base;
    }
    if (neg)
        buf[len++] = '-';
    while (n)
        buf[len++] = tmp[--n];
    return len;
}

/* A small wsprintfA: supports %d %u %x %p %s %c %% (no width/precision). */
__declspec(dllexport) int wsprintfA(char *out, const char *fmt, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int o = 0;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            out[o++] = *p;
            continue;
        }
        p++;
        switch (*p) {
        case 'd': o += fmt_uint(out + o, 0, 10, 1, __builtin_va_arg(ap, int)); break;
        case 'u': o += fmt_uint(out + o, __builtin_va_arg(ap, unsigned), 10, 0, 0); break;
        case 'x': o += fmt_uint(out + o, __builtin_va_arg(ap, unsigned), 16, 0, 0); break;
        case 'p':
            out[o++] = '0'; out[o++] = 'x';
            o += fmt_uint(out + o, (ULONGLONG)__builtin_va_arg(ap, void *), 16, 0, 0);
            break;
        case 'c': out[o++] = (char)__builtin_va_arg(ap, int); break;
        case 's': {
            const char *s = __builtin_va_arg(ap, const char *);
            while (s && *s)
                out[o++] = *s++;
            break;
        }
        case '%': out[o++] = '%'; break;
        default:  out[o++] = '%'; out[o++] = *p; break;
        }
    }
    out[o] = 0;
    __builtin_va_end(ap);
    return o;
}

__declspec(dllexport) WORD GetThreadUILanguage(void)
{
    return GetUserDefaultUILanguage();
}

__declspec(dllexport) ULONGLONG VerSetConditionMask(ULONGLONG mask, DWORD type, BYTE op)
{
    if (!op || !(type & 255)) return mask;
    unsigned field = 31u - __builtin_clz((unsigned)type & 255u);
    return mask | ((ULONGLONG)(op & 7) << (3 * field));
}

__declspec(dllexport) BOOL VerifyVersionInfoA(const void *info, DWORD types, ULONGLONG mask)
{
    typedef struct {
        DWORD size, major, minor, build, platform;
        char csd[128];
        WORD sp_major, sp_minor, suite;
        BYTE product, reserved;
    } VERSION_A;
    VERSION_A current = {sizeof(VERSION_A)};
    const VERSION_A *want = info;
    if (!want || want->size != sizeof(current) || !types || types & ~255u || !mask) {
        SetLastError(87); return 0;
    }
    if (!GetVersionExA(&current)) return 0;
    DWORD actual[] = {current.minor,current.major,current.build,current.platform,
                      current.sp_minor,current.sp_major,current.suite,current.product};
    DWORD desired[] = {want->minor,want->major,want->build,want->platform,
                       want->sp_minor,want->sp_major,want->suite,want->product};
    static const BYTE order[] = {1,0,5,4,2,3,6,7};
    BOOL decided = 0;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned field = order[i];
        if (!(types & (1u << field))) continue;
        DWORD op = (DWORD)(mask >> (field*3)) & 7;
        DWORD a = actual[field], b = desired[field];
        if (field == 6) {
            if (op != 6 && op != 7) { SetLastError(87); return 0; }
            if (op == 6 ? (a & b) != b : b && !(a & b)) goto mismatch;
            continue;
        }
        if (!op || op > 5) { SetLastError(87); return 0; }
        if (i < 4) {
            if (decided) continue;
            DWORD lower = (i < 1 ? 1u : 0) | (i < 2 ? 32u : 0) | (i < 3 ? 16u : 0);
            if (a == b && (types & lower)) continue;
            decided = 1;
        }
        if (!(op == 1 ? a == b : op == 2 ? a > b : op == 3 ? a >= b :
              op == 4 ? a < b : a <= b)) goto mismatch;
    }
    return 1;
mismatch:
    SetLastError(1150);
    return 0;
}

__declspec(dllexport) BOOL EnumUILanguagesW(BOOL (*callback)(WCHAR *, long long),
                                             DWORD flags, long long param)
{
    if (!callback) { SetLastError(87); return 0; }
    if (flags && flags != 4 && flags != 8) { SetLastError(1004); return 0; }
    WCHAR name[] = L"en-US", id[] = L"0409";
    callback(flags == 8 ? name : id, param);
    return 1;
}

__declspec(dllexport) BOOL NeedCurrentDirectoryForExePathW(const WCHAR *name)
{
    if (!name) return 0;
    for (; *name; ++name) if (*name == '\\') return 1;
    env_lock();
    BOOL search = !lookup_environment_value(L"NoDefaultCurrentDirectoryInExePath");
    env_unlock();
    return search;
}

/* Only the installed US English locale and its default aliases are valid. */
__declspec(dllexport) BOOL SetThreadLocale(DWORD locale)
{
    if (locale == 0x400 || locale == 0x800 || locale == LANG_ENGLISH_US) return 1;
    SetLastError(87);
    return 0;
}


__declspec(dllexport) DWORD GetSystemWindowsDirectoryW(WCHAR *out, DWORD capacity)
{
    return GetWindowsDirectoryW(out, capacity);
}
