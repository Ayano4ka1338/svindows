typedef unsigned short WCHAR;

#include "PathText.inc"

__declspec(dllimport) unsigned long GetFileAttributesW(const WCHAR *);
__declspec(dllimport) unsigned GetDriveTypeW(const WCHAR *);

__declspec(dllexport) int PathIsNetworkPathW(const WCHAR *path)
{
    if (PathIsUNCW(path)) return 1;
    if (PathGetDriveNumberW(path) < 0) return 0;
    WCHAR root[] = {path[0], ':', '\\', 0};
    return GetDriveTypeW(root) == 4; /* DRIVE_REMOTE */
}
__declspec(dllimport) unsigned long SearchPathW(const WCHAR *, const WCHAR *,
    const WCHAR *, unsigned long, WCHAR *, WCHAR **);
__declspec(dllimport) unsigned long GetFullPathNameW(const WCHAR *, unsigned long,
    WCHAR *, WCHAR **);

__declspec(dllexport) int PathSearchAndQualifyW(const WCHAR *path, WCHAR *buffer,
                                              unsigned capacity)
{
    if (!path || !buffer || !capacity) return 0;
    unsigned long length = SearchPathW(0, path, 0, capacity, buffer, 0);
    if (!length)
        length = GetFullPathNameW(path, capacity, buffer, 0);
    return length && length < capacity;
}

__declspec(dllexport) int PathFileExistsW(const WCHAR *path)
{
    return path && *path && GetFileAttributesW(path) != (unsigned long)-1;
}

__declspec(dllexport) int PathIsDirectoryW(const WCHAR *path)
{
    if (!path || !*path) return 0;
    unsigned long attributes = GetFileAttributesW(path);
    return attributes == (unsigned long)-1 ? 0 : (int)(attributes & 0x10);
}
#include "UrlPath.inc"

/* The Windows 7 calculator imports SHLWAPI ordinal 225, which is
 * SHStripMneumonicW. Remove mnemonic markers in place; doubled ampersands
 * represent one literal ampersand. */
__declspec(dllexport) WCHAR *SHStripMneumonicW(WCHAR *text)
{
    if (!text) return 0;
    WCHAR *read = text, *write = text;
    while (*read) {
        if (*read == '&') {
            read++;
            if (*read != '&') continue;
        }
        *write++ = *read++;
    }
    *write = 0;
    return text;
}

__declspec(dllimport) void *CoTaskMemAlloc(unsigned long long bytes);
__declspec(dllimport) int CompareStringOrdinal(const WCHAR *a, int a_len,
    const WCHAR *b, int b_len, int ignore_case);

__declspec(dllimport) int CompareStringW(unsigned long locale,
    unsigned long flags, const WCHAR *a, int a_len, const WCHAR *b, int b_len);
__declspec(dllimport) int CompareStringA(unsigned long locale,
    unsigned long flags, const char *a, int a_len, const char *b, int b_len);

__declspec(dllexport) int ChrCmpIW(WCHAR a, WCHAR b)
{
    return CompareStringW(0x0400, 1, &a, 1, &b, 1) != 2;
}

int StrCmpICA(const char *a, const char *b)
{
    return CompareStringA(0x0400, 1, a, -1, b, -1) - 2;
}

static int compare_strings(const WCHAR *a, const WCHAR *b, int count,
    unsigned long flags)
{
    if (count < 0)
        return CompareStringW(0x0400, flags, a, -1, b, -1) - 2;

    int a_len = 0, b_len = 0;
    while (a_len < count && a[a_len]) ++a_len;
    while (b_len < count && b[b_len]) ++b_len;
    return CompareStringW(0x0400, flags, a, a_len, b, b_len) - 2;
}

__declspec(dllexport) int StrCmpW(const WCHAR *a, const WCHAR *b)
{
    return compare_strings(a, b, -1, 0);
}

int StrCmpCW(const WCHAR *a, const WCHAR *b)
{
    return CompareStringOrdinal(a, -1, b, -1, 0) - 2;
}

int ShlwapiWideCompare(const WCHAR *left, const WCHAR *right)
{
    while (*left && *left == *right) { ++left; ++right; }
    return (int)*left - (int)*right;
}

unsigned long long ShlwapiWideLength(const WCHAR *text)
{
    const WCHAR *end = text;
    while (*end) ++end;
    return end - text;
}

int StrCmpNICW(const WCHAR *a, const WCHAR *b, int count)
{
    if (count < 0) return CompareStringOrdinal(a, -1, b, -1, 1) - 2;
    int left = 0, right = 0;
    while (left < count && a[left]) ++left;
    while (right < count && b[right]) ++right;
    return CompareStringOrdinal(a, left, b, right, 1) - 2;
}

__declspec(dllexport) int StrCmpIW(const WCHAR *a, const WCHAR *b)
{
    return compare_strings(a, b, -1, 1);
}

__declspec(dllexport) int PathCommonPrefixW(const WCHAR *a, const WCHAR *b, WCHAR *out)
{
    if (!a || !b) {
        if (out) *out = 0;
        return 0;
    }
    int a_unc = a[0] == '\\' && a[1] == '\\';
    int b_unc = b[0] == '\\' && b[1] == '\\';
    if (a_unc != b_unc) {
        if (out) *out = 0;
        return 0;
    }
    unsigned common = 0;
    for (unsigned i = a_unc ? 2 : 0;; ++i) {
        if ((!a[i] || a[i] == '\\') && (!b[i] || b[i] == '\\')) common = i;
        if (!a[i] || !b[i] || CompareStringOrdinal(a + i, 1, b + i, 1, 1) != 2)
            break;
    }
    unsigned length = common == 2 ? 3 : common; /* Win32 drive-prefix convention. */
    if (out) {
        for (unsigned i = 0; i < common; ++i) out[i] = a[i];
        if (length != common) out[common] = a[common];
        out[length] = 0;
    }
    return (int)length;
}

__declspec(dllexport) int PathIsPrefixW(const WCHAR *prefix, const WCHAR *path)
{
    if (!prefix || !path) return 0;
    unsigned length = 0;
    while (prefix[length]) ++length;
    return (unsigned)PathCommonPrefixW(path, prefix, 0) == length;
}

__declspec(dllexport) int StrCmpNW(const WCHAR *a, const WCHAR *b, int count)
{
    return compare_strings(a, b, count, 0);
}

__declspec(dllexport) int StrCmpNIW(const WCHAR *a, const WCHAR *b, int count)
{
    return compare_strings(a, b, count, 1); /* NORM_IGNORECASE */
}

__declspec(dllexport) int PathIsFileSpecW(const WCHAR *path)
{
    if (!path) return 0;
    for (; *path; path++)
        if (*path == '\\' || *path == '/' || *path == ':') return 0;
    return 1;
}

#include "RegistryCommands.inc"
#include "SharedMemory.inc"

__declspec(dllimport) void *LoadLibraryW(const WCHAR *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) int FreeLibrary(void *);
__declspec(dllimport) int StringFromGUID2(const void *, WCHAR *, int);
__declspec(dllimport) unsigned long SvNtShellGlobalCounter(unsigned, unsigned);

unsigned long SHGlobalCounterGetValue(unsigned counter)
{ return SvNtShellGlobalCounter(counter, 0); }

unsigned long SHGlobalCounterIncrement(unsigned counter)
{ return SvNtShellGlobalCounter(counter, 1); }

unsigned long SHGlobalCounterDecrement(unsigned counter)
{ return SvNtShellGlobalCounter(counter, 2); }

unsigned long SHGetObjectCompatFlags(void *object, const void *clsid)
{
    (void)object;
    static const struct { const WCHAR *Name; unsigned long Flag; } flags[] = {
        {L"OTNEEDSSFCACHE", 0x0001}, {L"NO_WEBVIEW", 0x0002},
        {L"UNBINDABLE", 0x0004}, {L"PINDLL", 0x0008},
        {L"NEEDSFILESYSANCESTOR", 0x0010}, {L"NOTAFILESYSTEM", 0x0020},
        {L"CTXMENU_NOVERBS", 0x0040}, {L"CTXMENU_LIMITEDQI", 0x0080},
        {L"COCREATESHELLFOLDERONLY", 0x0100}, {L"NEEDSSTORAGEANCESTOR", 0x0200},
        {L"NOLEGACYWEBVIEW", 0x0400}, {L"CTXMENU_XPQCMFLAGS", 0x1000},
        {L"NOIPROPERTYSTORE", 0x2000}
    };
    WCHAR id[39], key[260];
    if (!StringFromGUID2(clsid, id, 39)) return 0;
    key[0] = 0;
    if (!PathAppendW(key, L"Software\\Microsoft\\Windows\\CurrentVersion\\ShellCompatibility\\Objects") ||
        !PathAppendW(key, id)) return 0;
    unsigned long result = 0;
    void *opened;
    if (RegOpenKeyExW(SHELL_LOCAL_MACHINE, key, 0, 0x20019, &opened)) return 0;
    for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        unsigned long bytes = 0;
        if (!RegGetValueW(opened, 0, flags[i].Name, 0xffff, 0, 0, &bytes))
            result |= flags[i].Flag;
    }
    RegCloseKey(opened);
    return result;
}

void *SHPinDllOfCLSID(const void *clsid)
{
    WCHAR id[39], key[260], module[260];
    if (!StringFromGUID2(clsid, id, 39)) return 0;
    key[0] = 0;
    if (!PathAppendW(key, L"CLSID") || !PathAppendW(key, id) ||
        !PathAppendW(key, L"InProcServer32") || shell_class_string(key, module))
        return 0;
    return LoadLibraryW(module);
}

/* Windows 7 Explorer uses ordinal 571 for the Run command's executable path. */
long ShlwapiExecuteCommand(void *owner, const void *reserved, const WCHAR *file,
    const WCHAR *parameters, unsigned long flags, const char *verb)
{
    if (reserved || (flags & ~0x04000500ul)) return (long)0x80004001u;
    const WCHAR *wide_verb = 0;
    if (verb) {
        const char *runas = "runas";
        while (*verb && *verb == *runas) { ++verb; ++runas; }
        if (*verb || *runas) return (long)0x80004001u;
        wide_verb = L"runas";
    }

    void *module = LoadLibraryW(L"shell32.dll");
    if (!module) return shell_registry_hresult((long)GetLastError());
    typedef void *(*SHELL_EXECUTE_PROC)(void *, const WCHAR *, const WCHAR *,
        const WCHAR *, const WCHAR *, int);
    SHELL_EXECUTE_PROC execute = (SHELL_EXECUTE_PROC)GetProcAddress(module, "ShellExecuteW");
    long result = (long)0x80004001u;
    if (execute) {
        void *instance = execute(owner, wide_verb, file, parameters, 0, 1);
        unsigned long error = GetLastError();
        result = (unsigned long long)instance > 32 ? 0 :
                 shell_registry_hresult(error ? (long)error : 31);
    }
    FreeLibrary(module);
    return result;
}

__declspec(dllexport) long SHStrDupW(const WCHAR *text, WCHAR **copy)
{
    if (!copy) return (long)0x80070057u;
    *copy = 0;
    if (!text) return (long)0x80070057u;
    unsigned long long length = 0;
    while (text[length]) length++;
    WCHAR *buffer = CoTaskMemAlloc((length + 1) * sizeof(*buffer));
    if (!buffer) return (long)0x8007000eu;
    for (unsigned long long i = 0; i <= length; i++) buffer[i] = text[i];
    *copy = buffer;
    return 0;
}

__declspec(dllexport) unsigned long ShlwapiOrdinal628(void *a,void *b,void *c,void *d)
{ (void)a;(void)b;(void)c;(void)d;return 0; }

__declspec(dllexport) const WCHAR *StrChrW(const WCHAR *text, WCHAR ch)
{
    if (!text) return 0;
    while (*text && *text != ch) text++;
    return *text == ch ? text : 0;
}

__declspec(dllexport) const WCHAR *StrChrIW(const WCHAR *text, WCHAR ch)
{
    if (!text) return 0;
    for (; *text; text++)
        if (CompareStringOrdinal(text, 1, &ch, 1, 1) == 2) return text;
    return ch ? 0 : text;
}

__declspec(dllexport) const WCHAR *StrRChrW(const WCHAR *start, const WCHAR *end,
    WCHAR ch)
{
    if (!start) return 0;
    const WCHAR *match = 0;
    for (; (!end || start < end) && *start; start++)
        if (*start == ch) match = start;
    if ((!end || start < end) && !*start && !ch) return start;
    return match;
}

__declspec(dllexport) const WCHAR *StrStrIW(const WCHAR *text, const WCHAR *find)
{
    if (!text || !find) return 0;
    if (!*find) return text;
    for (; *text; text++) {
        int i = 0;
        while (text[i] && find[i] &&
               CompareStringOrdinal(text + i, 1, find + i, 1, 1) == 2) i++;
        if (!find[i]) return text;
    }
    return 0;
}

__declspec(dllexport) int StrToIntW(const WCHAR *text)
{
    if (!text) return 0;
    while (*text == ' ' || (*text >= 9 && *text <= 13)) text++;
    int negative = *text == '-';
    if (negative || *text == '+') text++;
    unsigned value = 0;
    while (*text >= '0' && *text <= '9') value = value * 10 + (*text++ - '0');
    return (int)(negative ? 0u - value : value);
}

__declspec(dllexport) int PathParseIconLocationW(WCHAR *path)
{
    if (!path) return 0;
    WCHAR *comma = path;
    while (*comma && *comma != ',') ++comma;
    int index = 0;
    if (*comma) {
        *comma++ = 0;
        index = StrToIntW(comma);
    }
    PathUnquoteSpacesW(path);
    PathRemoveBlanksW(path);
    return index;
}

typedef struct { unsigned char Bytes[16]; } SHELL_IID;
typedef struct { const SHELL_IID *Id; unsigned long Offset; } SHELL_QITAB;
typedef struct SHELL_UNKNOWN SHELL_UNKNOWN;
typedef struct {
    long (*Query)(SHELL_UNKNOWN *, const SHELL_IID *, void **);
    unsigned long (*AddRef)(SHELL_UNKNOWN *);
    unsigned long (*Release)(SHELL_UNKNOWN *);
} SHELL_UNKNOWN_VTABLE;
struct SHELL_UNKNOWN { const SHELL_UNKNOWN_VTABLE *Methods; };

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*SetSite)(void *, SHELL_UNKNOWN *);
    long (*GetSite)(void *, const SHELL_IID *, void **);
} SHELL_OBJECT_SITE_METHODS;

static const SHELL_IID shell_object_site_iid = {{
    0xa3,0x01,0x48,0xfc,0xa9,0x2b,0xcf,0x11,0xa2,0x29,0x00,0xaa,0x00,0x3d,0x73,0x52
}};

long IUnknown_GetSite(SHELL_UNKNOWN *object, const SHELL_IID *iid, void **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!object || !iid) return (long)0x80070057u;
    SHELL_UNKNOWN *site = 0;
    long status = object->Methods->Query(object, &shell_object_site_iid, (void **)&site);
    if (status < 0 || !site) return status < 0 ? status : (long)0x80004002u;
    const SHELL_OBJECT_SITE_METHODS *methods = (const SHELL_OBJECT_SITE_METHODS *)site->Methods;
    status = methods->GetSite(site, iid, out);
    site->Methods->Release(site);
    if (status < 0) *out = 0;
    return status;
}

long IUnknown_SetSite(SHELL_UNKNOWN *object, SHELL_UNKNOWN *value)
{
    if (!object) return (long)0x80070057u;
    SHELL_UNKNOWN *site = 0;
    long status = object->Methods->Query(object, &shell_object_site_iid, (void **)&site);
    if (status < 0 || !site) return status < 0 ? status : (long)0x80004002u;
    const SHELL_OBJECT_SITE_METHODS *methods = (const SHELL_OBJECT_SITE_METHODS *)site->Methods;
    status = methods->SetSite(site, value);
    site->Methods->Release(site);
    return status;
}

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*EnumConnectionPoints)(void *, void **);
    long (*FindConnectionPoint)(void *, const SHELL_IID *, void **);
} SHELL_CONNECTION_CONTAINER;

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*GetConnectionInterface)(void *, SHELL_IID *);
    long (*GetConnectionPointContainer)(void *, void **);
    long (*Advise)(void *, SHELL_UNKNOWN *, unsigned long *);
    long (*Unadvise)(void *, unsigned long);
} SHELL_CONNECTION_POINT;

long ConnectToConnectionPoint(SHELL_UNKNOWN *sink, const SHELL_IID *iid,
    int connect, SHELL_UNKNOWN *object, unsigned long *cookie, SHELL_UNKNOWN **out)
{
    static const SHELL_IID container_iid = {{
        0x84,0xb2,0x96,0xb1,0xb4,0xba,0x1a,0x10,0xb6,0x9c,0,0xaa,0,0x34,0x1d,0x07
    }};
    if (out) *out = 0;
    if (!object || (connect && !sink)) return (long)0x80004005u;
    if (!iid || !cookie) return (long)0x80004003u;
    SHELL_UNKNOWN *container = 0;
    long status = object->Methods->Query(object, &container_iid, (void **)&container);
    if (status < 0 || !container) return status < 0 ? status : (long)0x80004002u;
    const SHELL_CONNECTION_CONTAINER *methods =
        (const SHELL_CONNECTION_CONTAINER *)container->Methods;
    SHELL_UNKNOWN *point = 0;
    status = methods->FindConnectionPoint(container, iid, (void **)&point);
    if (status >= 0 && point) {
        const SHELL_CONNECTION_POINT *connection =
            (const SHELL_CONNECTION_POINT *)point->Methods;
        status = connect ? connection->Advise(point, sink, cookie) :
                           connection->Unadvise(point, *cookie);
        if (status < 0) *cookie = 0;
        if (status >= 0 && out) *out = point;
        else point->Methods->Release(point);
    }
    container->Methods->Release(container);
    return status;
}

typedef struct SHELL_STREAM SHELL_STREAM;
typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*Read)(SHELL_STREAM *, void *, unsigned long, unsigned long *);
    long (*Write)(SHELL_STREAM *, const void *, unsigned long, unsigned long *);
    long (*Seek)(SHELL_STREAM *, long long, unsigned long, unsigned long long *);
} SHELL_STREAM_METHODS;
struct SHELL_STREAM { const SHELL_STREAM_METHODS *Methods; };

long IStream_Read(SHELL_STREAM *stream, void *data, unsigned long bytes)
{
    if (!stream) return (long)0x80004003u;
    unsigned long read = 0;
    long status = stream->Methods->Read(stream, data, bytes, &read);
    if (status < 0) return status;
    return read == bytes ? 0 : (long)0x80004005u;
}

long IStream_Write(SHELL_STREAM *stream, const void *data, unsigned long bytes)
{
    if (!stream) return (long)0x80004003u;
    unsigned long written = 0;
    long status = stream->Methods->Write(stream, data, bytes, &written);
    if (status < 0) return status;
    return written == bytes ? 0 : (long)0x80004005u;
}

long IStream_Reset(SHELL_STREAM *stream)
{
    return stream ? stream->Methods->Seek(stream, 0, 0, 0) : (long)0x80004003u;
}

__declspec(dllimport) long CreateStreamOnHGlobal(void *, int, SHELL_STREAM **);
__declspec(dllimport) void CoTaskMemFree(void *);
#include "StrRet.inc"

__declspec(dllimport) int WideCharToMultiByte(unsigned, unsigned long,
    const WCHAR *, int, char *, int, const char *, int *);

int SHAnsiToUnicode(const char *text, WCHAR *out, int capacity)
{
    if (!text || !out || capacity <= 0) return 0;
    int result = MultiByteToWideChar(0, 0, text, -1, out, capacity);
    if (!result) out[0] = 0;
    return result;
}

int SHUnicodeToAnsi(const WCHAR *text, char *out, int capacity)
{
    if (!text || !out || capacity <= 0) return 0;
    int result = WideCharToMultiByte(0, 0, text, -1, out, capacity, 0, 0);
    if (!result) out[0] = 0;
    return result;
}

__declspec(dllexport) long SHStrDupA(const char *text, WCHAR **out)
{
    if (!out) return (long)0x80070057u;
    *out = 0;
    if (!text) return (long)0x80070057u;
    int chars = MultiByteToWideChar(0, 0, text, -1, 0, 0);
    if (!chars) return (long)0x80070459u;
    WCHAR *wide = CoTaskMemAlloc((unsigned long long)chars * sizeof(*wide));
    if (!wide) return (long)0x8007000eu;
    if (!MultiByteToWideChar(0, 0, text, -1, wide, chars)) {
        CoTaskMemFree(wide);
        return (long)0x80070459u;
    }
    *out = wide;
    return 0;
}
__declspec(dllimport) void *CreateFileW(const WCHAR *, unsigned long, unsigned long,
    void *, unsigned long, unsigned long, void *);
__declspec(dllimport) int GetFileSizeEx(void *, long long *);
__declspec(dllimport) int ReadFile(void *, void *, unsigned long, unsigned long *, void *);

static long shell_stream_from_bytes(const void *data, unsigned long size,
    SHELL_STREAM **out)
{
    long status = CreateStreamOnHGlobal(0, 1, out);
    if (status < 0) return status;
    status = IStream_Write(*out, data, size);
    if (status >= 0) status = IStream_Reset(*out);
    if (status < 0) {
        (*out)->Methods->Unknown.Release((SHELL_UNKNOWN *)*out);
        *out = 0;
    }
    return status;
}

SHELL_STREAM *SHCreateMemStream(const unsigned char *data, unsigned long size)
{
    SHELL_STREAM *stream = 0;
    if (!size || data) shell_stream_from_bytes(data, size, &stream);
    return stream;
}

__declspec(dllexport) long SHCreateStreamOnFileW(const WCHAR *path,
    unsigned long mode, SHELL_STREAM **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!path || !*path) return (long)0x80070057u;
    if (mode & ~0x70ul) return (long)0x80004001u;
    unsigned long share = mode & 0x70;
    if (share && (share < 0x10 || share > 0x40)) return (long)0x80070057u;
    unsigned long file_share = share == 0x10 ? 0 : share == 0x20 ? 2 :
                               share == 0x30 ? 1 : 3;
    void *file = CreateFileW(path, 0x80000000u, file_share, 0, 3, 0, 0);
    if (file == (void *)~0ull) return shell_registry_hresult((long)GetLastError());

    long long length = 0;
    long status = CreateStreamOnHGlobal(0, 1, out);
    if (status >= 0 && !GetFileSizeEx(file, &length))
        status = shell_registry_hresult((long)GetLastError());
    unsigned char chunk[1024];
    while (status >= 0 && length > 0) {
        unsigned long want = length < sizeof(chunk) ? (unsigned long)length : sizeof(chunk);
        unsigned long read = 0;
        if (!ReadFile(file, chunk, want, &read, 0) || !read) {
            status = (long)0x8003001eu; /* STG_E_READFAULT */
            break;
        }
        status = IStream_Write(*out, chunk, read);
        length -= read;
    }
    CloseHandle(file);
    if (status >= 0) status = IStream_Reset(*out);
    if (status < 0 && *out) {
        (*out)->Methods->Unknown.Release((SHELL_UNKNOWN *)*out);
        *out = 0;
    }
    return status;
}

__declspec(dllexport) SHELL_STREAM *SHOpenRegStream2W(void *root,
    const WCHAR *key, const WCHAR *name, unsigned long mode)
{
    if (mode & 3) return 0; /* Registry stream write-back is unavailable. */
    unsigned long size = 0, type;
    if (RegGetValueW(root, key, name, 0x8, &type, 0, &size) || type != 3)
        return 0;
    unsigned long capacity = size;
    unsigned char *data = size ? CoTaskMemAlloc(size) : 0;
    if (size && !data) return 0;
    long status = RegGetValueW(root, key, name, 0x8, &type, data, &size);
    SHELL_STREAM *stream = 0;
    if (!status && type == 3 && size <= capacity &&
        !CreateStreamOnHGlobal(0, 1, &stream)) {
        if (IStream_Write(stream, data, size) || IStream_Reset(stream)) {
            stream->Methods->Unknown.Release((SHELL_UNKNOWN *)stream);
            stream = 0;
        }
    }
    CoTaskMemFree(data);
    return stream;
}

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*QueryStatus)(void *, const SHELL_IID *, unsigned long, void *, void *);
    long (*Exec)(void *, const SHELL_IID *, unsigned long, unsigned long, void *, void *);
} SHELL_COMMAND_METHODS;

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*GetWindow)(void *, void **);
} SHELL_WINDOW_METHODS;

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*QueryService)(void *, const SHELL_IID *, const SHELL_IID *, void **);
} SHELL_SERVICE_METHODS;

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*UIActivateIO)(void *, int, void *);
    long (*HasFocusIO)(void *);
    long (*TranslateAcceleratorIO)(void *, void *);
} SHELL_INPUT_METHODS;

static const SHELL_IID shell_input_iid = {{
    0xaa,0x4f,0x28,0x68,0x48,0x6a,0xd0,0x11,0x8c,0x78,0,0xc0,0x4f,0xd9,0x18,0xb4
}};

unsigned long SHGetMachineInfo(unsigned long flags)
{
    (void)flags;
    return 0; /* The current hardware profile has no docking device. */
}

long IUnknown_TranslateAcceleratorIO(SHELL_UNKNOWN *object, void *message)
{
    if (!object) return (long)0x80070057u;
    SHELL_UNKNOWN *input = 0;
    long status = object->Methods->Query(object, &shell_input_iid, (void **)&input);
    if (status < 0 || !input) return status;
    const SHELL_INPUT_METHODS *methods = (const SHELL_INPUT_METHODS *)input->Methods;
    status = methods->TranslateAcceleratorIO(input, message);
    methods->Unknown.Release(input);
    return status;
}

long IUnknown_UIActivateIO(SHELL_UNKNOWN *object, int active, void *message)
{
    if (!object) return (long)0x80004005u;
    SHELL_UNKNOWN *input = 0;
    long status = object->Methods->Query(object, &shell_input_iid, (void **)&input);
    if (status < 0 || !input) return status;
    const SHELL_INPUT_METHODS *methods = (const SHELL_INPUT_METHODS *)input->Methods;
    status = methods->UIActivateIO(input, active, message);
    methods->Unknown.Release(input);
    return status;
}

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*OnFocusChangeIS)(void *, SHELL_UNKNOWN *, int);
} SHELL_INPUT_SITE_METHODS;

long IUnknown_OnFocusChangeIS(SHELL_UNKNOWN *object, SHELL_UNKNOWN *focus, int active)
{
    static const SHELL_IID site_iid = {{
        0x92,0x83,0xdb,0xf1,0x31,0x73,0xd0,0x11,0x8c,0x99,0,0xa0,0xc9,0x2d,0xbf,0xe8
    }};
    if (!object) return (long)0x80070057u;
    SHELL_UNKNOWN *site = 0;
    long status = object->Methods->Query(object, &site_iid, (void **)&site);
    if (status < 0 || !site) return status;
    const SHELL_INPUT_SITE_METHODS *methods = (const SHELL_INPUT_SITE_METHODS *)site->Methods;
    status = methods->OnFocusChangeIS(site, focus, active);
    methods->Unknown.Release(site);
    return status;
}

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*ParseDisplayName)(void *, void *, void *, WCHAR *, unsigned long *, void **, unsigned long *);
    void (*Reserved[6])(void);
    long (*GetUIObjectOf)(void *, void *, unsigned, const void *const *,
                          const SHELL_IID *, unsigned *, void **);
} SHELL_FOLDER_METHODS;

typedef struct {
    unsigned long Size, Mask;
    void *Window;
    const char *Verb, *Parameters, *Directory;
    int Show;
    unsigned long Hotkey;
    void *Icon;
} SHELL_INVOKE_COMMAND;

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*QueryContextMenu)(void *, void *, unsigned, unsigned, unsigned, unsigned);
    long (*InvokeCommand)(void *, const SHELL_INVOKE_COMMAND *);
} SHELL_CONTEXT_MENU_METHODS;

__declspec(dllimport) void *CreatePopupMenu(void);
__declspec(dllimport) int DestroyMenu(void *);
__declspec(dllimport) unsigned GetMenuDefaultItem(void *, unsigned, unsigned);

long SHInvokeCommandOnContextMenu(void *owner, SHELL_UNKNOWN *site, SHELL_UNKNOWN *context,
                                  unsigned flags, const char *verb)
{
    if (!context) return (long)0x80070057u;
    const SHELL_CONTEXT_MENU_METHODS *methods = (const SHELL_CONTEXT_MENU_METHODS *)context->Methods;
    void *menu = CreatePopupMenu();
    if (!menu) return (long)0x8007000eu;
    if (site) IUnknown_SetSite(context, site);
    unsigned query_flags = 0x100u | (verb ? 0x800u : 1u);
    long status = methods->QueryContextMenu(context, menu, 0, 1, 0x7fff, query_flags);
    if (status >= 0 && !verb) {
        unsigned command = GetMenuDefaultItem(menu, 0, 0);
        if (!command || command > 0x7fff) status = (long)0x80070490u;
        else verb = (const char *)(unsigned long long)(command - 1);
    }
    if (status >= 0) {
        SHELL_INVOKE_COMMAND invoke = {sizeof(invoke), flags | (owner ? 0 : 0x400u),
                                       owner, verb, 0, 0, 1, 0, 0};
        status = methods->InvokeCommand(context, &invoke);
    }
    if (site) IUnknown_SetSite(context, 0);
    DestroyMenu(menu);
    return status;
}

long SHInvokeDefaultCommand(void *owner, SHELL_UNKNOWN *folder, const void *item)
{
    static const SHELL_IID context_iid = {{
        0xe4,0x14,0x02,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46
    }};
    if (!folder) return (long)0x80004005u;
    const SHELL_FOLDER_METHODS *folder_methods = (const SHELL_FOLDER_METHODS *)folder->Methods;
    SHELL_UNKNOWN *context = 0;
    long status = folder_methods->GetUIObjectOf(folder, owner, 1, &item,
                                                  &context_iid, 0, (void **)&context);
    if (status < 0 || !context) return status < 0 ? status : (long)0x80004002u;
    status = SHInvokeCommandOnContextMenu(owner, 0, context, 0x100000, 0);
    context->Methods->Release(context);
    return status;
}

__declspec(dllimport) long CLSIDFromString(const WCHAR *, SHELL_IID *);

int GUIDFromStringW(const WCHAR *text, SHELL_IID *guid)
{
    unsigned length = 0;
    if (!text || !guid || *text != '{') return 0;
    while (length < 38 && text[length]) ++length;
    if (length != 38 || text[37] != '}' || text[38] ||
        text[9] != '-' || text[14] != '-' || text[19] != '-' || text[24] != '-')
        return 0;
    return CLSIDFromString(text, guid) == 0;
}

/* Match Wine's SHLWAPI rounding and its hue value for grays. */
__declspec(dllexport) void ColorRGBToHLS(unsigned long color, unsigned short *hue,
    unsigned short *lightness, unsigned short *saturation)
{
    int red = color & 0xff, green = (color >> 8) & 0xff, blue = (color >> 16) & 0xff;
    int maximum = red > green ? red : green;
    int minimum = red < green ? red : green;
    if (blue > maximum) maximum = blue;
    if (blue < minimum) minimum = blue;

    int sum = maximum + minimum, range = maximum - minimum;
    int light = (sum * 240 + 255) / 510;
    int tint = 160, intensity = 0;
    if (range) {
        int divisor = light <= 120 ? sum : 510 - sum;
        intensity = (range * 240 + divisor / 2) / divisor;
        int red_delta = ((maximum - red) * 40 + range / 2) / range;
        int green_delta = ((maximum - green) * 40 + range / 2) / range;
        int blue_delta = ((maximum - blue) * 40 + range / 2) / range;
        if (red == maximum) tint = blue_delta - green_delta;
        else if (green == maximum) tint = 80 + red_delta - blue_delta;
        else tint = 160 + green_delta - red_delta;
        if (tint < 0) tint += 240;
    }

    if (hue) *hue = (unsigned short)tint;
    if (lightness) *lightness = (unsigned short)light;
    if (saturation) *saturation = (unsigned short)intensity;
}

long SHGetSignatureInfo(const WCHAR *path, unsigned long flags, void *info)
{
    (void)path; (void)flags; (void)info;
    return (long)0x80004001u; /* No Authenticode verification provider. */
}

long SHWindowsPolicyGetValue(const void *policy, void *data, unsigned long *size)
{
    (void)policy; (void)data; (void)size;
    return (long)0x80070002u; /* No configured group policy. */
}

/* The Windows 7 shell uses these SHLWAPI COM helpers by ordinal. */
static const SHELL_IID shell_command_target_iid = {{
    0xcb,0xbc,0x22,0xb7,0x68,0x4e,0x1b,0x10,0xa2,0xbc,0,0xaa,0,0x40,0x47,0x70
}};

long IUnknown_Exec(SHELL_UNKNOWN *object, const SHELL_IID *group,
    unsigned long command, unsigned long options, void *input, void *output)
{
    if (!object) return (long)0x80004005u;
    SHELL_UNKNOWN *target = 0;
    long result = object->Methods->Query(object, &shell_command_target_iid, (void **)&target);
    if (result < 0 || !target) return result;
    const SHELL_COMMAND_METHODS *methods = (const SHELL_COMMAND_METHODS *)target->Methods;
    result = methods->Exec(target, group, command, options, input, output);
    methods->Unknown.Release(target);
    return result;
}

long IUnknown_QueryStatus(SHELL_UNKNOWN *object, const SHELL_IID *group,
    unsigned long count, void *commands, void *text)
{
    if (!object) return (long)0x80004005u;
    SHELL_UNKNOWN *target = 0;
    long result = object->Methods->Query(object, &shell_command_target_iid, (void **)&target);
    if (result < 0 || !target) return result;
    const SHELL_COMMAND_METHODS *methods = (const SHELL_COMMAND_METHODS *)target->Methods;
    result = methods->QueryStatus(target, group, count, commands, text);
    methods->Unknown.Release(target);
    return result;
}

long IUnknown_GetWindow(SHELL_UNKNOWN *object, void **window)
{
    static const SHELL_IID window_iids[] = {
        {{0x14,0x01,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}}, /* IOleWindow */
        {{0xe3,0x14,0x02,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}}, /* IShellView */
        {{0xed,0xc9,0xea,0x79,0xf9,0xba,0xce,0x11,0x8c,0x82,0,0xaa,0,0x4b,0xa9,0x0b}}
    };
    if (!window) return (long)0x80004003u;
    *window = 0;
    if (!object) return (long)0x80004005u;
    long result = (long)0x80004002u;
    for (unsigned i = 0; i < sizeof(window_iids) / sizeof(window_iids[0]); ++i) {
        SHELL_UNKNOWN *ole_window = 0;
        result = object->Methods->Query(object, &window_iids[i], (void **)&ole_window);
        if (result < 0 || !ole_window) continue;
        const SHELL_WINDOW_METHODS *methods = (const SHELL_WINDOW_METHODS *)ole_window->Methods;
        result = methods->GetWindow(ole_window, window);
        methods->Unknown.Release(ole_window);
        break;
    }
    return result;
}

long IUnknown_QueryService(SHELL_UNKNOWN *object, const SHELL_IID *service,
    const SHELL_IID *iid, void **out)
{
    static const SHELL_IID provider_iid = {{
        0xc1,0x40,0x51,0x6d,0x36,0x74,0xce,0x11,0x80,0x34,0,0xaa,0,0x60,0x09,0xfa
    }};
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!object) return (long)0x80004002u;
    SHELL_UNKNOWN *provider = 0;
    long result = object->Methods->Query(object, &provider_iid, (void **)&provider);
    if (result < 0) return result;
    const SHELL_SERVICE_METHODS *methods = (const SHELL_SERVICE_METHODS *)provider->Methods;
    result = methods->QueryService(provider, service, iid, out);
    methods->Unknown.Release(provider);
    return result;
}

long IUnknown_QueryServiceExec(SHELL_UNKNOWN *object, const SHELL_IID *service,
    const SHELL_IID *group, unsigned long command, unsigned long options,
    void *input, void *output)
{
    SHELL_UNKNOWN *target = 0;
    long result = IUnknown_QueryService(object, service, &shell_command_target_iid,
                                         (void **)&target);
    if (result < 0 || !target) return result;
    const SHELL_COMMAND_METHODS *methods = (const SHELL_COMMAND_METHODS *)target->Methods;
    result = methods->Exec(target, group, command, options, input, output);
    methods->Unknown.Release(target);
    return result;
}

void IUnknown_Set(SHELL_UNKNOWN **destination, SHELL_UNKNOWN *object)
{
    if (!destination) return;
    SHELL_UNKNOWN *previous = *destination;
    if (object) object->Methods->AddRef(object);
    *destination = object;
    if (previous) previous->Methods->Release(previous);
}

static int shell_same_iid(const SHELL_IID *a, const SHELL_IID *b)
{
    for (unsigned i = 0; i < 16; i++) if (a->Bytes[i] != b->Bytes[i]) return 0;
    return 1;
}
#include "QueryAssociations.inc"
#include "ThreadRef.inc"

typedef struct {
    SHELL_UNKNOWN_VTABLE Unknown;
    long (*GetClassID)(void *, SHELL_IID *);
} SHELL_PERSIST_METHODS;

long IUnknown_GetClassID(SHELL_UNKNOWN *object, SHELL_IID *clsid)
{
    static const SHELL_IID persist_iids[] = {
        {{0x0c,0x01,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}},
        {{0xea,0x14,0x02,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}}
    };
    if (!clsid) return (long)0x80004003u;
    for (unsigned i = 0; i < sizeof(clsid->Bytes); ++i) clsid->Bytes[i] = 0;
    if (!object) return (long)0x80004005u;
    SHELL_UNKNOWN *persist = 0;
    long status = object->Methods->Query(object, &persist_iids[0], (void **)&persist);
    if (status < 0)
        status = object->Methods->Query(object, &persist_iids[1], (void **)&persist);
    if (status < 0 || !persist) return status < 0 ? status : (long)0x80004002u;
    const SHELL_PERSIST_METHODS *methods = (const SHELL_PERSIST_METHODS *)persist->Methods;
    status = methods->GetClassID(persist, clsid);
    persist->Methods->Release(persist);
    return status;
}
__declspec(dllexport) long QISearch(void *object, const SHELL_QITAB *table,
    const SHELL_IID *id, void **out)
{
    static const SHELL_IID unknown = {{0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}};
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!object || !table || !id) return (long)0x80070057u;
    int identity = shell_same_iid(id, &unknown);
    for (; table->Id; table++) {
        if (identity || shell_same_iid(id, table->Id)) {
            SHELL_UNKNOWN *found = (SHELL_UNKNOWN *)((char *)object + table->Offset);
            found->Methods->AddRef(found);
            *out = found;
            return 0;
        }
    }
    return (long)0x80004002u;
}

__declspec(dllimport) int LoadStringW(void *, unsigned, WCHAR *, int);
__declspec(dllimport) void *LoadLibraryExW(const WCHAR *, void *, unsigned long);

long SHLoadIndirectString(const WCHAR *source, WCHAR *out, unsigned capacity, void **reserved)
{
    if (!source || !out || !capacity || reserved) return (long)0x80070057u;
    if (*source != '@') {
        unsigned length = 0;
        while (length + 1 < capacity && source[length]) {
            out[length] = source[length];
            ++length;
        }
        int truncated = source[length] != 0;
        out[length] = 0;
        return truncated ? (long)0x8007007au : 0;
    }

    WCHAR path[260];
    unsigned length = 0, comma = 0;
    for (const WCHAR *p = source + 1; *p; ++p) {
        if (length + 1 == 260) return (long)0x800700ceu;
        if (*p == ',') comma = length;
        path[length++] = *p;
    }
    path[length] = 0;
    if (!comma || path[comma + 1] != '-') return (long)0x80070057u;
    unsigned id = 0;
    const WCHAR *digits = path + comma + 2;
    if (!*digits) return (long)0x80070057u;
    for (; *digits; ++digits) {
        if (*digits < '0' || *digits > '9' || id > 6553) return (long)0x80070057u;
        id = id * 10 + (*digits - '0');
    }
    if (!id || id > 65535) return (long)0x80070057u;
    path[comma] = 0;
    PathUnquoteSpacesW(path);
    WCHAR expanded[260];
    unsigned long needed = ExpandEnvironmentStringsW(path, expanded, 260);
    if (!needed || needed > 260) return (long)0x800700ceu;
    void *module = LoadLibraryExW(expanded, 0, 2 /* LOAD_LIBRARY_AS_DATAFILE */);
    if (!module) return shell_registry_hresult((long)GetLastError());
    int copied = LoadStringW(module, id, out, (int)capacity);
    FreeLibrary(module);
    return copied ? 0 : (long)0x80070716u; /* ERROR_RESOURCE_NAME_NOT_FOUND */
}

long SHLoadRegUIStringW(void *key, const WCHAR *name, WCHAR *out, unsigned capacity)
{
    if (!out || !capacity || capacity > 0x7fffffffu) return (long)0x80070057u;
    unsigned long bytes = capacity * sizeof(WCHAR), type;
    long status = RegGetValueW(key, 0, name, 6, &type, out, &bytes);
    if (status) return shell_registry_hresult(status);
    if ((type != 1 && type != 2) || !bytes || bytes % sizeof(WCHAR))
        return (long)0x8007000du;
    out[capacity - 1] = 0;
    return SHLoadIndirectString(out, out, capacity, 0);
}
__declspec(dllimport) int GetWindowTextW(void *, WCHAR *, int);
__declspec(dllimport) int MessageBoxW(void *, const WCHAR *, const WCHAR *, unsigned);
typedef long long (*SHELL_DIALOG_PROC)(void *, unsigned, unsigned long long, long long);
__declspec(dllimport) long long DialogBoxParamW(void *, const WCHAR *, void *,
    SHELL_DIALOG_PROC, long long);
__declspec(dllimport) unsigned long FormatMessageW(unsigned long, const void *,
    unsigned long, unsigned long, WCHAR *, unsigned long, void *);
__declspec(dllimport) void *LocalFree(void *);
__declspec(dllimport) void CoTaskMemFree(void *);
__declspec(dllimport) void SetLastError(unsigned long);

long long SHMessageBoxCheckExW(void *owner, void *instance, const WCHAR *resource,
    SHELL_DIALOG_PROC proc, long long param, long long default_result, const WCHAR *id)
{
    static const WCHAR key[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\DontShowMeThisDialogAgain";
    if (id && *id && SHRegGetBoolUSValueW(key, id, 0, 0)) return default_result;
    return DialogBoxParamW(instance, resource, owner, proc, param);
}

typedef struct {
    unsigned Message;
    unsigned long long WParam;
    long long LParam;
    int Failed;
    unsigned long Error;
} SHELL_BROADCAST;

__declspec(dllimport) int EnumWindows(int (*callback)(void *, long long), long long);
__declspec(dllimport) int EnumChildWindows(void *, int (*callback)(void *, long long), long long);
__declspec(dllimport) int PostMessageW(void *, unsigned, unsigned long long, long long);
__declspec(dllimport) long long SendMessageW(void *, unsigned, unsigned long long, long long);
__declspec(dllimport) void *LoadMenuW(void *, const WCHAR *);
__declspec(dllimport) void *GetSubMenu(void *, int);
__declspec(dllimport) int RemoveMenu(void *, unsigned, unsigned);
__declspec(dllimport) int IsChild(void *, void *);
__declspec(dllimport) void *GetDC(void *);
__declspec(dllimport) int ReleaseDC(void *, void *);
__declspec(dllimport) int GetDeviceCaps(void *, int);
__declspec(dllimport) long GetWindowLongW(void *, int);
__declspec(dllimport) long SetWindowLongW(void *, int, long);
__declspec(dllimport) unsigned long SetBkColor(void *, unsigned long);
__declspec(dllimport) int ExtTextOutW(void *, int, int, unsigned, const void *,
    const WCHAR *, unsigned, const int *);
__declspec(dllimport) long long SendMessageTimeoutW(void *, unsigned,
    unsigned long long, long long, unsigned, unsigned, unsigned long long *);

int SHIsChildOrSelf(void *parent, void *child)
{
    /* Wine matches the native predicate for distinct non-null windows. */
    return !parent || !child || (parent != child && !IsChild(parent, child));
}

unsigned long SHGetCurColorRes(void)
{
    void *dc = GetDC(0);
    if (!dc) return 0;
    int depth = GetDeviceCaps(dc, 12) * GetDeviceCaps(dc, 14); /* BITSPIXEL * PLANES */
    ReleaseDC(0, dc);
    return depth > 0 ? (unsigned long)depth : 0;
}

long SHSetWindowBits(void *window, int index, unsigned mask, unsigned bits)
{
    long old = GetWindowLongW(window, index);
    long updated = (long)(((unsigned long)old & ~mask) | (bits & mask));
    return updated == old ? old : SetWindowLongW(window, index, updated);
}

unsigned long SHFillRectClr(void *dc, const void *rect, unsigned long color)
{
    unsigned long previous = SetBkColor(dc, color);
    ExtTextOutW(dc, 0, 0, 2 /* ETO_OPAQUE */, rect, L"", 0, 0);
    SetBkColor(dc, previous);
    return 0;
}

static int shell_broadcast_one(void *window, long long context)
{
    SHELL_BROADCAST *broadcast = (SHELL_BROADCAST *)context;
    if (!SendMessageTimeoutW(window, broadcast->Message, broadcast->WParam,
                             broadcast->LParam, 2, 2000, 0)) {
        broadcast->Failed = 1;
        broadcast->Error = GetLastError();
    }
    return 1;
}

unsigned long SHSendMessageBroadcastW(unsigned message, unsigned long long wparam,
    long long lparam)
{
    SHELL_BROADCAST broadcast = {message, wparam, lparam, 0, 0};
    if (!EnumWindows(shell_broadcast_one, (long long)&broadcast)) return 0;
    SetLastError(broadcast.Error);
    return !broadcast.Failed;
}

void *SHLoadMenuPopup(void *instance, const WCHAR *resource)
{
    void *menu = LoadMenuW(instance, resource);
    if (!menu) return 0;
    void *popup = GetSubMenu(menu, 0);
    if (popup && !RemoveMenu(menu, 0, 0x400 /* MF_BYPOSITION */)) popup = 0;
    DestroyMenu(menu);
    return popup;
}

typedef struct {
    unsigned Message;
    unsigned long long WParam;
    long long LParam;
    int Send;
} SHELL_CHILD_MESSAGE;

static int shell_propagate_one(void *window, long long context)
{
    const SHELL_CHILD_MESSAGE *message = (const SHELL_CHILD_MESSAGE *)context;
    if (message->Send)
        SendMessageW(window, message->Message, message->WParam, message->LParam);
    else PostMessageW(window, message->Message, message->WParam, message->LParam);
    return 1;
}

void SHPropagateMessage(void *parent, unsigned message, unsigned long long wparam,
    long long lparam, int send)
{
    SHELL_CHILD_MESSAGE args = {message, wparam, lparam, send};
    if (parent) EnumChildWindows(parent, shell_propagate_one, (long long)&args);
}

__declspec(dllexport) int ShellMessageBoxW(void *instance, void *owner,
    const WCHAR *text, const WCHAR *title, unsigned flags, ...)
{
    WCHAR title_resource[512];
    WCHAR *text_resource = 0;
    unsigned long long text_id = (unsigned long long)text;
    unsigned long long title_id = (unsigned long long)title;
    if (text_id <= 0xffff) {
        const WCHAR *raw = 0;
        int count = LoadStringW(instance, (unsigned)text_id, (WCHAR *)&raw, 0);
        if (!count) return 0;
        text_resource = CoTaskMemAlloc(((unsigned long long)count + 1) * sizeof(WCHAR));
        if (!text_resource) { SetLastError(8); return 0; }
        for (int i = 0; i < count; i++) text_resource[i] = raw[i];
        text_resource[count] = 0;
        text = text_resource;
    }
    if (title_id && title_id <= 0xffff) {
        if (!LoadStringW(instance, (unsigned)title_id, title_resource, 512)) {
            CoTaskMemFree(text_resource); return 0;
        }
        title = title_resource;
    } else if (owner) {
        title_resource[0] = 0;
        GetWindowTextW(owner, title_resource, 512);
        title = title_resource;
    }
    WCHAR *message = 0;
    __builtin_va_list args;
    __builtin_va_start(args, flags);
    unsigned long length = FormatMessageW(0x500, text, 0, 0,
                                          (WCHAR *)&message, 0, &args);
    __builtin_va_end(args);
    CoTaskMemFree(text_resource);
    if (!length) return 0;
    int result = MessageBoxW(owner, message, title ? title : L"", flags);
    LocalFree(message);
    return result;
}

__declspec(dllimport) int GetVersionExW(void *);
__declspec(dllimport) int GetProductInfo(unsigned long, unsigned long,
    unsigned long, unsigned long, unsigned long *);
__declspec(dllexport) int IsOS(unsigned long feature)
{
    struct {
        unsigned long Size,Major,Minor,Build,Platform;
        WCHAR ServicePack[128];
    } version;
    version.Size=sizeof(version);
    if (!GetVersionExW(&version) || version.Platform!=2) return 0;
    switch (feature) {
    case 1: return 1; /* OS_NT */
    case 3: return version.Major>=4;
    case 7: return version.Major>=5;
    case 18: return version.Major>5 || (version.Major==5 && version.Minor>=1);
    case 8: case 20: {
        unsigned long product=0;
        return GetProductInfo(version.Major,version.Minor,0,0,&product) && product==0x30;
    }
    default:
        /* No terminal server/client, fast user switching, domain membership,
         * WOW64 or specialized Windows edition is installed in Svindows. */
        return 0;
    }
}

#include "TaskSupport.inc"
#include "AppCompat.inc"
#include "ExplorerHelpers.inc"
#include "PropertyBag.inc"
#include "Dispatch.inc"
