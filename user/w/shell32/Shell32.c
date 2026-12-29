/* Small shell32 compatibility surface needed to load the Windows 7 inbox
 * calculator. Keep the API contract Win32-shaped; optional shell integration
 * reports the same unsupported result instead of pretending to launch a verb.
 */
#include "../comctl32/TaskDialog.h"

typedef LONG HRESULT;

__declspec(dllimport) BOOL CreateDirectoryW(const WCHAR *path,
                                            void *security);
__declspec(dllimport) void SetLastError(DWORD error);
__declspec(dllimport) DWORD GetLastError(void);
__declspec(dllexport) int SHCreateDirectory(HWND owner, const WCHAR *path);

#define S_OK ((HRESULT)0)
#define E_FAIL ((HRESULT)0x80004005u)
#define MAX_PATH 260

#include "CommandLine.inc"

__declspec(dllimport) DWORD GetVersion(void);

static WCHAR *copy_path(WCHAR *out, const WCHAR *src)
{
    unsigned i = 0;
    if (!out || !src) return 0;
    while (src[i] && i + 1 < MAX_PATH) { out[i] = src[i]; i++; }
    if (src[i]) return 0;
    out[i] = 0;
    return out;
}

static const WCHAR *folder_path(int folder)
{
    static const WCHAR root[] = { 'C', ':', '\\', 0 };
    static const WCHAR profile[] = {
        'C', ':', '\\', 'U','s','e','r','s','\\','u','s','e','r',0
    };
    static const WCHAR appdata[] = {
        'C', ':', '\\', 'U','s','e','r','s','\\','u','s','e','r',
        '\\','A','p','p','D','a','t','a','\\','R','o','a','m','i','n','g',0
    };
    static const WCHAR localappdata[] = {
        'C', ':', '\\', 'U','s','e','r','s','\\','u','s','e','r',
        '\\','A','p','p','D','a','t','a','\\','L','o','c','a','l',0
    };
    switch (folder & 0xff) {
    case 0x02: return L"C:\\Users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs";
    case 0x07: return L"C:\\Users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs\\Startup";
    case 0x0b: return L"C:\\Users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu";
    case 0x17: return L"C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs";
    case 0x18: return L"C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\Startup";
    case 0x16: return L"C:\\ProgramData\\Microsoft\\Windows\\Start Menu";
    case 0x00: /* CSIDL_DESKTOP */
    case 0x10: return L"C:\\Users\\user\\Desktop";
    case 0x19: return L"C:\\Users\\Public\\Desktop";
    case 0x05: /* CSIDL_PERSONAL */

    case 0x28: /* CSIDL_PROFILE */
        return profile;
    case 0x1a: /* CSIDL_APPDATA */
        return appdata;
    case 0x1c: /* CSIDL_LOCAL_APPDATA */
        return localappdata;
    default:
        return root;
    }
}

__declspec(dllexport) BOOL SHGetSpecialFolderPathW(HWND owner,
                    WCHAR *path, int folder, BOOL create)
{
    (void)owner;
    if (create) (void)SHCreateDirectory(0, folder_path(folder));
    return copy_path(path, folder_path(folder)) != 0;
}

__declspec(dllexport) HRESULT SHGetFolderPathW(HWND owner, int folder,
                    HANDLE token, DWORD flags, WCHAR *path)
{
    (void)owner; (void)token; (void)flags;
    return copy_path(path, folder_path(folder)) ? S_OK : E_FAIL;
}

__declspec(dllexport) HRESULT SHGetFolderPathEx(const void *known_folder,
    DWORD flags, HANDLE token, WCHAR *path, unsigned capacity)
{
    static const WCHAR root[] = { 'C',':','\\',0 };
    (void)known_folder;(void)flags;(void)token;
    if(!path||capacity<4)return E_FAIL;
    copy_path(path,root);
    return S_OK;
}

static WCHAR *about_decimal(WCHAR *out, DWORD value)
{
    WCHAR digits[10];
    unsigned count = 0;
    do {
        digits[count++] = L'0' + value % 10;
        value /= 10;
    } while (value);
    while (count) *out++ = digits[--count];
    return out;
}

/* Adapted from the ShellAboutW / AboutDlgProc flow in Wine 10.0,
 * dlls/shell32/shell32_main.c (Marcus Meissner and Juergen Schmied).
 * Use Svindows' task dialog for the modal loop and dialog controls. */
__declspec(dllexport) BOOL ShellAboutW(HWND owner, const WCHAR *app,
                                       const WCHAR *message, HICON icon)
{
    WCHAR caption[256];
    const WCHAR *name = app ? app : L"Svindows";
    const WCHAR *split = name;
    while (*split && *split != L'#') ++split;

    unsigned length = 0;
    if (*split != L'#') {
        const WCHAR *prefix = L"About ";
        while (*prefix) caption[length++] = *prefix++;
    }
    for (const WCHAR *p = name; p < split && length + 1 < sizeof(caption) / sizeof(*caption); ++p)
        caption[length++] = *p;
    caption[length] = 0;
    if (*split == L'#') name = split + 1;

    DWORD version = GetVersion();
    WCHAR content[1024];
    WCHAR *out = content;
    const WCHAR *version_label = L"Svindows compatibility version ";
    while (*version_label) *out++ = *version_label++;
    out = about_decimal(out, (version & 0xff));
    *out++ = L'.';
    out = about_decimal(out, ((version >> 8) & 0xff));
    const WCHAR *build = L" (Build ";
    while (*build) *out++ = *build++;
    out = about_decimal(out, HIWORD(version) & 0x7fff);
    *out++ = L')';
    if (message && *message) {
        *out++ = L'\n';
        while (*message && out < content + sizeof(content) / sizeof(*content) - 1)
            *out++ = *message++;
    }
    *out = 0;

    SV_TASK_CONFIG config = {0};
    config.Size = sizeof(config);
    config.Owner = owner;
    config.Flags = TDF_ALLOW_DIALOG_CANCELLATION | (icon ? TDF_USE_HICON_MAIN : 0);
    config.CommonButtons = TDCBF_OK_BUTTON;
    config.Title = caption;
    config.MainIcon = icon;
    config.Instruction = name;
    config.Content = content;
    return TaskDialogIndirect(&config, 0, 0, 0) == S_OK;
}

__declspec(dllexport) int SHCreateDirectory(HWND owner, const WCHAR *path)
{
    (void)owner;
    if (!path) return 87;
    if (CreateDirectoryW(path, 0)) return 0;
    return (int)GetLastError();
}

typedef struct _SHELLEXECUTEINFOW {
    DWORD cbSize, fMask;
    HWND hwnd;
    const WCHAR *lpVerb, *lpFile, *lpParameters, *lpDirectory;
    int nShow;
    HANDLE hInstApp;
    void *lpIDList;
    const WCHAR *lpClass;
    HANDLE hkeyClass;
    DWORD dwHotKey;
    union { HANDLE hIcon; HANDLE hMonitor; } DUMMYUNIONNAME;
    HANDLE hProcess;
} SHELLEXECUTEINFOW;

typedef struct {
    HANDLE Process, Thread;
    DWORD ProcessId, ThreadId;
} SHELL_EXEC_PROCESS;
__declspec(dllimport) BOOL CreateProcessW(const WCHAR *, WCHAR *, void *, void *,
    BOOL, DWORD, void *, const WCHAR *, void *, SHELL_EXEC_PROCESS *);
__declspec(dllimport) DWORD SearchPathW(const WCHAR *, const WCHAR *, const WCHAR *,
    DWORD, WCHAR *, WCHAR **);
__declspec(dllimport) BOOL CloseHandle(HANDLE);
__declspec(dllimport) int CompareStringOrdinal(const WCHAR *, int, const WCHAR *, int, BOOL);

static BOOL shell_execute_failed(SHELLEXECUTEINFOW *info, DWORD error)
{
    DWORD instance = 31; /* SE_ERR_NOASSOC */
    if (error == 2 || error == 3 || error == 5 || error == 8) instance = error;
    else if (error == 193) instance = 11; /* SE_ERR_BADFORMAT */
    info->hInstApp = (HANDLE)(UINT_PTR)instance;
    SetLastError(error);
    return FALSE;
}

__declspec(dllimport) DWORD GetFileAttributesW(const WCHAR *);
static HRESULT shell_open_directory(const WCHAR *path, int show);

static BOOL shell_id_path(const void *, WCHAR *);
static BOOL desktop_link_target(const WCHAR *, WCHAR *);

__declspec(dllexport) BOOL ShellExecuteExW(SHELLEXECUTEINFOW *info)
{
    if (!info || info->cbSize != sizeof(*info)) {
        SetLastError(87);
        return FALSE;
    }
    info->hProcess = NULL;
    WCHAR path[MAX_PATH], target[MAX_PATH];
    const WCHAR *file = info->lpFile;
    if (info->fMask & 1) { /* SEE_MASK_IDLIST */
        if (!info->lpIDList || !shell_id_path(info->lpIDList,path))
            return shell_execute_failed(info,1155);
        file = path;
    }
    if (!file || !*file) return shell_execute_failed(info, 87);
    unsigned n=0;
    while (file[n]) ++n;
    if (n>4 && CompareStringOrdinal(file+n-4,-1,L".lnk",-1,TRUE)==2) {
        if (!desktop_link_target(file,target)) return shell_execute_failed(info,1155);
        file=target;
    }
    DWORD attrs = GetFileAttributesW(file);
    BOOL directory = attrs != (DWORD)-1 && (attrs & 0x10);
    if (((info->fMask & 0x0e) && (info->fMask & 0x0f)!=0x0d) ||
        (info->lpVerb && *info->lpVerb &&
         CompareStringOrdinal(info->lpVerb, -1, L"open", -1, TRUE) != 2 &&
         !(directory && CompareStringOrdinal(info->lpVerb, -1, L"explore", -1, TRUE) == 2))) {
        DWORD error = info->lpVerb &&
            CompareStringOrdinal(info->lpVerb, -1, L"runas", -1, TRUE) == 2 ? 5 : 1155;
        return shell_execute_failed(info, error);
    }

    if (directory) {
        HRESULT hr = shell_open_directory(file, info->nShow);
        if (hr < 0)
            return shell_execute_failed(info, ((DWORD)hr >> 16) == 0x8007 ? (WORD)hr : 1155);
        info->hInstApp = (HANDLE)(UINT_PTR)33;
        return TRUE;
    }

    WCHAR executable[MAX_PATH];
    DWORD length = SearchPathW(info->lpDirectory, file, L".exe",
                               MAX_PATH, executable, NULL);
    if (!length && info->lpDirectory)
        length = SearchPathW(NULL, file, L".exe", MAX_PATH, executable, NULL);
    if (!length || length >= MAX_PATH)
        return shell_execute_failed(info, length ? 206 : GetLastError());
    if (length < 4 || CompareStringOrdinal(executable + length - 4, 4,
                                          L".exe", 4, TRUE) != 2)
        return shell_execute_failed(info, 1155);

    WCHAR command[MAX_PATH];
    if (length + 3 > MAX_PATH) return shell_execute_failed(info, 206);
    unsigned used = 0;
    command[used++] = '"';
    for (unsigned i = 0; i < length; ++i) command[used++] = executable[i];
    command[used++] = '"';
    if (info->lpParameters && *info->lpParameters) {
        if (used + 1 >= MAX_PATH) return shell_execute_failed(info, 206);
        command[used++] = ' ';
        for (const WCHAR *p = info->lpParameters; *p; ++p) {
            if (used + 1 >= MAX_PATH) return shell_execute_failed(info, 206);
            command[used++] = *p;
        }
    }
    command[used] = 0;

    SHELL_EXEC_PROCESS child;
    if (!CreateProcessW(executable, command, NULL, NULL, FALSE, 0,
                        NULL, info->lpDirectory, NULL, &child))
        return shell_execute_failed(info, GetLastError());
    if (child.Thread) CloseHandle(child.Thread);
    if (info->fMask & 0x40) info->hProcess = child.Process; /* SEE_MASK_NOCLOSEPROCESS */
    else CloseHandle(child.Process);
    info->hInstApp = (HANDLE)(UINT_PTR)33;
    return TRUE;
}

__declspec(dllexport) HINSTANCE ShellExecuteW(HWND owner, const WCHAR *verb,
    const WCHAR *file, const WCHAR *parameters, const WCHAR *directory, int show)
{
    SHELLEXECUTEINFOW info = {0};
    info.cbSize = sizeof(info);
    info.hwnd = owner;
    info.lpVerb = verb;
    info.lpFile = file;
    info.lpParameters = parameters;
    info.lpDirectory = directory;
    info.nShow = show;
    ShellExecuteExW(&info);
    return (HINSTANCE)info.hInstApp;
}

__declspec(dllimport) long GetWindowLongW(HWND window, int index);
__declspec(dllimport) long SetWindowLongW(HWND window, int index, long value);
__declspec(dllimport) void *GlobalLock(HANDLE memory);
__declspec(dllimport) BOOL GlobalUnlock(HANDLE memory);
__declspec(dllimport) unsigned long long GlobalSize(HANDLE memory);
__declspec(dllimport) HANDLE GlobalFree(HANDLE memory);

typedef struct {
    DWORD FileOffset;
    long X, Y;
    BOOL NonClient, Wide;
} DROPFILES;

__declspec(dllexport) void DragAcceptFiles(HWND window, BOOL accept)
{
    const int exstyle = -20; /* GWL_EXSTYLE */
    const long accept_files = 0x10; /* WS_EX_ACCEPTFILES */
    long style = GetWindowLongW(window, exstyle);
    style = accept ? style | accept_files : style & ~accept_files;
    SetWindowLongW(window, exstyle, style);
}

__declspec(dllexport) unsigned DragQueryFileW(HANDLE drop, unsigned index,
    WCHAR *out, unsigned capacity)
{
    unsigned long long size = GlobalSize(drop);
    if (size < sizeof(DROPFILES) || size == (unsigned long long)-1) return 0;
    const DROPFILES *files = GlobalLock(drop);
    if (!files) return 0;
    unsigned result = 0;
    unsigned offset = files->FileOffset;
    if (offset >= sizeof(*files) && offset < size && (!files->Wide || !(offset & 1))) {
        const unsigned char *names = (const unsigned char *)files + offset;
        unsigned step = files->Wide ? sizeof(WCHAR) : 1;
        unsigned long long length = (size - offset) / step;
        unsigned count = 0;
        for (unsigned long long start = 0; start < length;) {
            unsigned long long end = start;
            while (end < length && (files->Wide ? ((const WCHAR *)names)[end] : names[end]))
                end++;
            if (end == start || end == length) break;
            if (index == count) {
                result = (unsigned)(end - start);
                if (out && capacity) {
                    if (result >= capacity) result = capacity - 1;
                    for (unsigned i = 0; i < result; i++)
                        out[i] = files->Wide ? ((const WCHAR *)names)[start + i] : names[start + i];
                    out[result] = 0;
                }
                break;
            }
            count++;
            start = end + 1;
        }
        if (index == (unsigned)-1) result = count;
    }
    GlobalUnlock(drop);
    return result;
}

__declspec(dllexport) void DragFinish(HANDLE drop)
{
    GlobalFree(drop);
}

__declspec(dllimport) void *CoTaskMemAlloc(unsigned long long bytes);
__declspec(dllimport) void CoTaskMemFree(void *memory);
__declspec(dllimport) DWORD GetFullPathNameW(const WCHAR *, DWORD, WCHAR *, WCHAR **);
__declspec(dllimport) HICON LoadIconW(HANDLE, const WCHAR *);
__declspec(dllimport) HANDLE CopyImage(HANDLE, unsigned, int, int, unsigned);

typedef struct {
    DWORD Data1;
    unsigned short Data2, Data3;
    unsigned char Data4[8];
} SHELL_GUID;

typedef struct SHELL_ITEM SHELL_ITEM;
typedef struct {
    HRESULT (*QueryInterface)(SHELL_ITEM *, const SHELL_GUID *, void **);
    DWORD (*AddRef)(SHELL_ITEM *);
    DWORD (*Release)(SHELL_ITEM *);
    HRESULT (*BindToHandler)(SHELL_ITEM *, void *, const SHELL_GUID *,
                            const SHELL_GUID *, void **);
    HRESULT (*GetParent)(SHELL_ITEM *, SHELL_ITEM **);
    HRESULT (*GetDisplayName)(SHELL_ITEM *, DWORD, WCHAR **);
    HRESULT (*GetAttributes)(SHELL_ITEM *, DWORD, DWORD *);
    HRESULT (*Compare)(SHELL_ITEM *, SHELL_ITEM *, DWORD, int *);
} SHELL_ITEM_VTABLE;

static void release_window_store(void *object);
struct SHELL_ITEM {
    /* Keep the interface pointer first for COM callers. */
    const SHELL_ITEM_VTABLE *Vtable;
    DWORD References, Attributes;
    struct WINDOW_STORE *temporary;
    WCHAR Path[MAX_PATH];
};

static const SHELL_GUID iid_shell_item2 = {0x7e9fb0d3,0x919f,0x4307,
    {0xab,0x2e,0x9b,0x18,0x60,0x31,0x0c,0x93}};
static const SHELL_GUID iid_shell_item = {0x43826d1e, 0xe718, 0x42ee,
    {0xbc, 0x55, 0xa1, 0xe2, 0x61, 0xc3, 0x7b, 0xfe}};
static const SHELL_GUID iid_unknown = {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
__declspec(dllimport) BOOL IsWindow(HWND window);

typedef struct SHELL_PROCESS_REFERENCE SHELL_PROCESS_REFERENCE;
struct SHELL_PROCESS_REFERENCE {
    const struct {
        HRESULT (*Query)(SHELL_PROCESS_REFERENCE *, const SHELL_GUID *, void **);
        DWORD (*AddRef)(SHELL_PROCESS_REFERENCE *);
        DWORD (*Release)(SHELL_PROCESS_REFERENCE *);
    } *Methods;
};
static SHELL_PROCESS_REFERENCE *shell_process_reference;

void SHSetInstanceExplorer(SHELL_PROCESS_REFERENCE *reference)
{
    /* The shell owns the reference and clears it before releasing it. */
    __atomic_store_n(&shell_process_reference, reference, __ATOMIC_RELEASE);
}

__declspec(dllexport) HRESULT SHGetInstanceExplorer(SHELL_PROCESS_REFERENCE **out)
{
    if (!out) return (HRESULT)0x80004003u;
    SHELL_PROCESS_REFERENCE *reference =
        __atomic_load_n(&shell_process_reference, __ATOMIC_ACQUIRE);
    *out = reference;
    if (!reference) return E_FAIL;
    reference->Methods->AddRef(reference);
    return S_OK;
}

__declspec(dllimport) HRESULT CLSIDFromString(const WCHAR *, SHELL_GUID *);
__declspec(dllimport) HRESULT CoCreateInstance(const SHELL_GUID *, void *, DWORD,
    const SHELL_GUID *, void **);

HRESULT SHCoCreateInstance(const WCHAR *name, const SHELL_GUID *clsid,
    void *outer, const SHELL_GUID *iid, void **out)
{
    if (!out) return (HRESULT)0x80004003u;
    *out = NULL;
    if (!iid || (!clsid && !name)) return (HRESULT)0x80070057u;
    SHELL_GUID parsed;
    if (!clsid) {
        HRESULT status = CLSIDFromString(name, &parsed);
        if (status < 0) return status;
        clsid = &parsed;
    }
    return CoCreateInstance(clsid, outer, 1 /* CLSCTX_INPROC_SERVER */, iid, out);
}

__declspec(dllimport) BOOL SetPropW(HWND, const WCHAR *, HANDLE);
__declspec(dllimport) HANDLE GetPropW(HWND, const WCHAR *);
__declspec(dllimport) HANDLE RemovePropW(HWND, const WCHAR *);
static const WCHAR previous_limit[] = L"SvShell.EditLimit";

HRESULT SHLimitInputEdit(HWND edit, void *folder)
{
    (void)folder;
    if (!IsWindow(edit)) return (HRESULT)0x80070578u;
    WCHAR name[16];
    if (!GetClassNameW(edit, name, 16) || CompareStringOrdinal(name, -1, L"Edit", -1, TRUE) != 2)
        return (HRESULT)0x80070057u;
    if (GetPropW(edit, previous_limit)) return 1;
    UINT_PTR old = SendMessageW(edit, 0xd5 /* EM_GETLIMITTEXT */, 0, 0);
    if (!SetPropW(edit, previous_limit, (HANDLE)(old + 1))) return E_FAIL;
    if (old > 255) SendMessageW(edit, 0xc5 /* EM_LIMITTEXT */, 255, 0);
    return S_OK;
}

void SHLimitInputEndSubclass(HWND edit)
{
    if (!IsWindow(edit)) return;
    UINT_PTR saved = (UINT_PTR)RemovePropW(edit, previous_limit);
    if (saved) SendMessageW(edit, 0xc5, saved - 1, 0);
}

HRESULT SHCreateFilter(const WCHAR *name, const WCHAR *description,
    const WCHAR *query, DWORD flags, void *condition, const SHELL_GUID *iid, void **out)
{
    (void)name; (void)description; (void)query; (void)flags; (void)condition; (void)iid;
    if (!out) return (HRESULT)0x80004003u;
    *out = NULL;
    return (HRESULT)0x80004001u; /* Structured search provider unavailable. */
}

HRESULT SHCreateConditionFactory(const SHELL_GUID *iid, void **out)
{
    if (!out) return (HRESULT)0x80004003u;
    *out = NULL;
    if (!iid) return (HRESULT)0x80070057u;
    return (HRESULT)0x80004001u;
}

HRESULT RunInstallUninstallStubs(HWND owner)
{
    (void)owner;
    /* No Active Setup provider is installed. */
    return (HRESULT)0x80004001u;
}

#define SHELL_E_POINTER ((HRESULT)0x80004003u)
#define SHELL_E_NOTIMPL ((HRESULT)0x80004001u)
#define SHELL_E_NOINTERFACE ((HRESULT)0x80004002u)

static BOOL equal_guid(const SHELL_GUID *a, const SHELL_GUID *b)
{
    if (!a || a->Data1 != b->Data1 || a->Data2 != b->Data2 || a->Data3 != b->Data3)
        return 0;
    for (unsigned i = 0; i < sizeof(a->Data4); i++)
        if (a->Data4[i] != b->Data4[i]) return 0;
    return 1;
}

static const struct { int csidl; SHELL_GUID Id; const WCHAR *Path; } known_folders[] = {
    {0x10, {0xb4bfcc3a,0xdb2c,0x424c,{0xb0,0x29,0x7f,0xe9,0x9a,0x87,0xc6,0x41}}, L"C:\\Users\\user\\Desktop"},
    {0x5, {0xfdd39ad0,0x238f,0x46af,{0xad,0xb4,0x6c,0x85,0x48,0x03,0x69,0xc7}}, L"C:\\Users\\user\\Documents"},
    {0x28, {0x5e6c858f,0x0e22,0x4760,{0x9a,0xfe,0xea,0x33,0x17,0xb6,0x71,0x73}}, L"C:\\Users\\user"},
    {0x1a, {0x3eb685db,0x65f9,0x4cf6,{0xa0,0x3a,0xe3,0xef,0x65,0x72,0x9f,0x3d}}, L"C:\\Users\\user\\AppData\\Roaming"},
    {0x1c, {0xf1b32785,0x6fba,0x4fcf,{0x9d,0x55,0x7b,0x8e,0x7f,0x15,0x70,0x91}}, L"C:\\Users\\user\\AppData\\Local"},
    {0x24, {0xf38bf404,0x1d43,0x42f2,{0x93,0x05,0x67,0xde,0x0b,0x28,0xfc,0x23}}, L"C:\\Windows"},
    {0x25, {0x1ac14e77,0x02e7,0x4e5d,{0xb7,0x44,0x2e,0xb1,0xae,0x51,0x98,0xb7}}, L"C:\\Windows\\System32"}
};

static const WCHAR *known_folder_path(const SHELL_GUID *id)
{
    for (unsigned i = 0; i < sizeof(known_folders) / sizeof(known_folders[0]); ++i)
        if (equal_guid(id, &known_folders[i].Id)) return known_folders[i].Path;
    return NULL;
}

__declspec(dllexport) HRESULT SHGetKnownFolderPath(const SHELL_GUID *id,
    DWORD flags, HANDLE token, WCHAR **out)
{
    enum { Create = 0x8000, DontVerify = 0x4000, DefaultPath = 0x0400 };
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (token || flags & ~(Create | DontVerify | DefaultPath)) return SHELL_E_NOTIMPL;
    const WCHAR *path = known_folder_path(id);
    if (!path) return (HRESULT)0x80070057u;
    WCHAR local[MAX_PATH];
    copy_path(local, path);
    unsigned length = 0;
    while (local[length]) ++length;
    if (flags & Create) {
        for (unsigned i = 3; i <= length; ++i) {
            if (local[i] && local[i] != '\\') continue;
            WCHAR separator = local[i];
            local[i] = 0;
            BOOL exists = (GetFileAttributesW(local) & 0x10) &&
                          GetFileAttributesW(local) != (DWORD)-1;
            DWORD error = 0;
            if (!exists && !CreateDirectoryW(local, NULL)) error = GetLastError();
            local[i] = separator;
            if (error && error != 183) return (HRESULT)(0x80070000u | (error & 0xffff));
        }
    }
    if (!(flags & DontVerify)) {
        DWORD attributes = GetFileAttributesW(local);
        if (attributes == (DWORD)-1 || !(attributes & 0x10))
            return (HRESULT)0x80070003u;
    }
    WCHAR *copy = CoTaskMemAlloc((length + 1) * sizeof(*copy));
    if (!copy) return (HRESULT)0x8007000eu;
    copy_path(copy, local);
    *out = copy;
    return S_OK;
}

static DWORD shell_item_add_ref(SHELL_ITEM *item)
{
    return __atomic_add_fetch(&item->References, 1, __ATOMIC_RELAXED);
}

static DWORD shell_item_release(SHELL_ITEM *item)
{
    DWORD count = __atomic_sub_fetch(&item->References, 1, __ATOMIC_ACQ_REL);
    if (!count) {
        if (item->temporary) release_window_store(item->temporary);
        CoTaskMemFree(item);
    }
    return count;
}

static HRESULT shell_item_query(SHELL_ITEM *item, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = 0;
    if (!equal_guid(iid, &iid_shell_item) && !equal_guid(iid, &iid_shell_item2) &&
        !equal_guid(iid, &iid_unknown))
        return SHELL_E_NOINTERFACE;
    *out = item;
    shell_item_add_ref(item);
    return S_OK;
}



__declspec(dllimport) int StringFromGUID2(const SHELL_GUID *, WCHAR *, int);

/* Desktop namespace parsing names are not file system paths. Keep the
 * canonical ::{CLSID} name and use the GUID item form when exporting PIDLs. */
static BOOL namespace_guid(const WCHAR *name, SHELL_GUID *guid)
{
    if (!name) return FALSE;
    if (name[0] == 's' || name[0] == 'S') {
        const WCHAR *prefix = L"shell:";
        for (unsigned i = 0; prefix[i]; ++i) {
            WCHAR c = *name++;
            if (c >= 'A' && c <= 'Z') c += 'a'-'A';
            if (c != prefix[i]) return FALSE;
        }
    }
    if (name[0] != ':' || name[1] != ':' || name[2] != '{') return FALSE;
    unsigned n = 2;
    while (n <= 40 && name[n]) ++n;
    return n == 40 && name[39] == '}' && CLSIDFromString(name+2,guid) == S_OK;
}

static BOOL namespace_name(const SHELL_GUID *guid, WCHAR *name)
{
    name[0] = name[1] = ':';
    return StringFromGUID2(guid,name+2,39) == 39;
}

static HRESULT make_shell_item(const WCHAR *path, SHELL_ITEM **out);

static const WCHAR *item_basename(const WCHAR *path)
{
    const WCHAR *name = path;
    for (const WCHAR *p = path; *p; p++)
        if (*p == '\\' && p[1]) name = p + 1;
    return name;
}

static HRESULT shell_item_parent(SHELL_ITEM *item, SHELL_ITEM **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = 0;
    const WCHAR *name = item_basename(item->Path);
    if (name == item->Path || !*name) return (HRESULT)0x80070490u;
    WCHAR parent[MAX_PATH];
    unsigned n = (unsigned)(name - item->Path);
    if (n > 3) n--;
    for (unsigned i = 0; i < n; i++) parent[i] = item->Path[i];
    parent[n] = 0;
    return make_shell_item(parent, out);
}

static HRESULT shell_item_name(SHELL_ITEM *item, DWORD format, WCHAR **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = 0;
    const WCHAR *text;
    switch (format) {
    case 0: /* SIGDN_NORMALDISPLAY */
    case 0x80080001u: /* SIGDN_PARENTRELATIVEEDITING */
        text = item_basename(item->Path);
        break;
    case 0x80058000u: /* SIGDN_FILESYSPATH */
        if (!(item->Attributes & 0x40000000u)) return E_FAIL;
        /* fall through */
    case 0x80028000u: /* SIGDN_DESKTOPABSOLUTEPARSING */
        text = item->Path;
        break;
    default: return SHELL_E_NOTIMPL;
    }
    unsigned size = 1;
    while (text[size - 1]) size++;
    WCHAR *copy = CoTaskMemAlloc(size * sizeof(*copy));
    if (!copy) return (HRESULT)0x8007000eu;
    for (unsigned i = 0; i < size; i++) copy[i] = text[i];
    if (!format && size>5 && CompareStringOrdinal(copy+size-5,-1,L".lnk",-1,TRUE)==2)
        copy[size-5]=0;
    *out = copy;
    return S_OK;
}

static HRESULT shell_item_attributes(SHELL_ITEM *item, DWORD mask, DWORD *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = item->Attributes & mask;
    return *out == mask ? S_OK : 1; /* S_FALSE */
}

static HRESULT shell_item_compare(SHELL_ITEM *item, SHELL_ITEM *other, DWORD hint, int *order)
{
    (void)hint;
    if (!other || !order) return SHELL_E_POINTER;
    WCHAR *path = 0;
    HRESULT status = other->Vtable->GetDisplayName(other, 0x80028000u, &path);
    if (status < 0) return status;
    int result = CompareStringOrdinal(item->Path, -1, path, -1, 1);
    CoTaskMemFree(path);
    if (!result) return E_FAIL;
    *order = result - 2;
    return S_OK;
}

static const SHELL_ITEM_VTABLE *item_methods(void);

static HRESULT make_shell_item(const WCHAR *path, SHELL_ITEM **out)
{
    WCHAR full[MAX_PATH];
    SHELL_GUID guid;
    DWORD flags;
    if (namespace_guid(path,&guid)) {
        if (!namespace_name(&guid,full)) return E_FAIL;
        flags = 0x20000000u; /* SFGAO_FOLDER */
    } else {
        DWORD size = GetFullPathNameW(path, MAX_PATH, full, 0);
        if (!size || size >= MAX_PATH) return (HRESULT)0x80070057u;
        DWORD attributes = GetFileAttributesW(full);
        if (attributes == (DWORD)-1) return (HRESULT)0x80070002u;
        flags = 0x40000000u; /* SFGAO_FILESYSTEM */
        if (attributes & 0x10) flags |= 0x20000000u;
    }
    SHELL_ITEM *item = CoTaskMemAlloc(sizeof(*item));
    if (!item) return (HRESULT)0x8007000eu;
    item->Vtable = item_methods();
    item->temporary = NULL;
    item->References = 1;
    item->Attributes = flags; /* SFGAO_FOLDER */
    copy_path(item->Path, full);
    *out = item;
    return S_OK;
}

__declspec(dllexport) HRESULT SHCreateItemFromParsingName(const WCHAR *name,
    void *context, const SHELL_GUID *iid, void **out)
{
    (void)context;
    if (!out) return SHELL_E_POINTER;
    *out = 0;
    SHELL_ITEM *item = 0;
    HRESULT status = make_shell_item(name, &item);
    if (status < 0) return status;
    status = shell_item_query(item, iid, out);
    shell_item_release(item);
    return status;
}

/* Filesystem PIDLs store a directory followed by its child. Each item
 * starts with its byte size, and a zero size ends the list. */
typedef struct {
    unsigned short Size;
    WCHAR Name[];
} FS_ITEM_ID;

typedef struct {
    WORD size;
    BYTE type, order;
    SHELL_GUID guid;
    WORD end;
} NAMESPACE_ID;

static BOOL namespace_id(const FS_ITEM_ID *id)
{
    return id && id->Size == 20 && ((const BYTE *)id)[2] == 0x1f &&
           ((const BYTE *)id)[3] == 0x50;
}

static const FS_ITEM_ID *fs_next(const FS_ITEM_ID *id)
{
    return (const FS_ITEM_ID *)((const unsigned char *)id + id->Size);
}

unsigned ILGetSize(const FS_ITEM_ID *id)
{
    if (!id) return 0;
    unsigned size = sizeof(id->Size);
    for (; id->Size; id = fs_next(id)) {
        if (id->Size < sizeof(id->Size) || size > 0xffffffffu - id->Size) return 0;
        size += id->Size;
    }
    return size;
}

BOOL ILIsParent(const FS_ITEM_ID *parent, const FS_ITEM_ID *child, BOOL immediate)
{
    if (!parent || !child) return FALSE;
    while (parent->Size) {
        unsigned size = parent->Size;
        if (size < sizeof(parent->Size) || size != child->Size) return FALSE;
        const unsigned char *a = (const unsigned char *)parent;
        const unsigned char *b = (const unsigned char *)child;
        for (unsigned i = sizeof(parent->Size); i < size; ++i)
            if (a[i] != b[i]) return FALSE;
        parent = fs_next(parent);
        child = fs_next(child);
    }
    return !immediate || (child->Size >= sizeof(child->Size) && !fs_next(child)->Size);
}

const FS_ITEM_ID *SHLogILFromFSIL(const FS_ITEM_ID *id)
{
    (void)id;
    /* No namespace provider converts a physical PIDL to a logical PIDL. */
    return NULL;
}

/* Explorer uses this ordinal to compare paths obtained from two PIDLs. */
int ShellComparePathW(const WCHAR *left, const WCHAR *right)
{
    return CompareStringOrdinal(left, -1, right, -1, TRUE);
}

/* The Programs namespace merges the profile and common Start Menu.
 * Keep the virtual root as a namespace PIDL. Only its children have paths. */
static const SHELL_GUID programs_folder_id =
    {0x865e5e76,0xad83,0x4dca,{0xa1,0x09,0x50,0xdc,0x21,0x13,0xce,0x9a}};

static BOOL programs_root(const WCHAR *path)
{
    SHELL_GUID guid;
    return namespace_guid(path,&guid) && equal_guid(&guid,&programs_folder_id);
}

static BOOL programs_id(const FS_ITEM_ID *id)
{
    if (!namespace_id(id)) return FALSE;
    SHELL_GUID guid;
    for (unsigned i=0;i<sizeof(guid);++i) ((BYTE *)&guid)[i]=((const BYTE *)id)[4+i];
    return equal_guid(&guid,&programs_folder_id);
}

static BOOL fs_append_path(WCHAR *path, const FS_ITEM_ID *id, BOOL single)
{
    if (programs_root(path)) {
        if (!id || !id->Size) return FALSE;
        WCHAR local[MAX_PATH];
        copy_path(local,folder_path(2));
        if (!fs_append_path(local,id,single)) return FALSE;
        if (GetFileAttributesW(local)!=(DWORD)-1) return copy_path(path,local)!=NULL;
        copy_path(path,folder_path(0x17));
    }
    unsigned length = 0;
    while (path[length]) length++;
    while (id && id->Size) {
        if ((id->Size & 1) || id->Size < 4 || id->Size > 2 * MAX_PATH + 2)
            return 0;
        unsigned count = id->Size / 2 - 2;
        BOOL separator = length && path[length - 1] != '\\';
        if (!count || id->Name[count] || length + count + separator >= MAX_PATH)
            return 0;
        if (separator) path[length++] = '\\';
        for (unsigned i = 0; i < count; i++) path[length++] = id->Name[i];
        path[length] = 0;
        if (single) break;
        id = fs_next(id);
    }
    return length != 0;
}

static FS_ITEM_ID *fs_write_id(FS_ITEM_ID *id, const WCHAR *name, unsigned length)
{
    id->Size = (unsigned short)((length + 2) * sizeof(WCHAR));
    for (unsigned i = 0; i < length; i++) id->Name[i] = name[i];
    id->Name[length] = 0;
    return (FS_ITEM_ID *)((unsigned char *)id + id->Size);
}

FS_ITEM_ID *ILClone(const FS_ITEM_ID *id)
{
    unsigned size = ILGetSize(id);
    if (!size) return NULL;
    unsigned char *copy = CoTaskMemAlloc(size);
    if (!copy) return NULL;
    const unsigned char *source = (const unsigned char *)id;
    for (unsigned i = 0; i < size; ++i) copy[i] = source[i];
    return (FS_ITEM_ID *)copy;
}

__declspec(dllexport) BOOL SHGetPathFromIDListW(const FS_ITEM_ID *id, WCHAR *path)
{
    if (!path) return FALSE;
    path[0] = 0;
    if (namespace_id(id)) {
        if (!programs_id(id) || !fs_next(id)->Size) return FALSE;
        WCHAR root[MAX_PATH];
        return namespace_name(&programs_folder_id,root) &&
               fs_append_path(root,fs_next(id),FALSE) && copy_path(path,root)!=NULL;
    }
    WCHAR decoded[MAX_PATH];
    decoded[0] = 0;
    return fs_append_path(decoded, id, FALSE) && copy_path(path, decoded) != NULL;
}

__declspec(dllimport) int WideCharToMultiByte(UINT codepage, DWORD flags,
    const WCHAR *text, int length, char *out, int capacity,
    const char *fallback, BOOL *used_fallback);

static BOOL shell_id_path(const void *id, WCHAR *path)
{ return SHGetPathFromIDListW(id,path); }

__declspec(dllexport) BOOL SHGetPathFromIDListA(const FS_ITEM_ID *id, char *path)
{
    if (!path) return FALSE;
    path[0] = 0;
    WCHAR wide[MAX_PATH];
    if (!SHGetPathFromIDListW(id, wide)) return FALSE;
    char decoded[MAX_PATH];
    int count = WideCharToMultiByte(0, 0, wide, -1, decoded, MAX_PATH, NULL, NULL);
    if (!count) return FALSE;
    for (int i = 0; i < count; ++i) path[i] = decoded[i];
    return TRUE;
}

__declspec(dllexport) HRESULT SHCreateItemFromIDList(const FS_ITEM_ID *id,
    const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    WCHAR path[MAX_PATH];
    if (namespace_id(id) && !fs_next(id)->Size) {
        SHELL_GUID guid;
        for (unsigned i=0; i<sizeof(guid); ++i) ((BYTE *)&guid)[i] = ((const BYTE *)id)[4+i];
        if (!namespace_name(&guid,path)) return E_FAIL;
    } else if (!SHGetPathFromIDListW(id, path)) return (HRESULT)0x80070057u;
    return SHCreateItemFromParsingName(path, NULL, iid, out);
}

__declspec(dllexport) HRESULT SHParseDisplayName(const WCHAR *name, void *context,
    void **out, unsigned mask, unsigned *attributes)
{
    (void)context;
    if (attributes) *attributes = 0;
    if (!out) return SHELL_E_POINTER;
    *out = 0;
    SHELL_GUID guid;
    if (namespace_guid(name,&guid)) {
        NAMESPACE_ID *id = CoTaskMemAlloc(sizeof(*id));
        if (!id) return (HRESULT)0x8007000eu;
        id->size = 20;
        id->type = 0x1f;
        id->order = 0x50;
        id->guid = guid;
        id->end = 0;
        *out = id;
        if (attributes) *attributes = mask & 0x20000000u;
        return S_OK;
    }
    SHELL_ITEM *item;
    HRESULT status = make_shell_item(name, &item);
    if (status < 0) return status;
    const WCHAR *child = item_basename(item->Path);
    unsigned parent_length = (unsigned)(child - item->Path), length = 0;
    while (child[length]) length++;
    FS_ITEM_ID *id = CoTaskMemAlloc((parent_length + length + 5) * sizeof(WCHAR));
    if (id) {
        FS_ITEM_ID *end = id;
        if (parent_length) end = fs_write_id(end, item->Path, parent_length);
        fs_write_id(end, child, length)->Size = 0;
        *out = id;
        if (attributes) *attributes = item->Attributes & mask;
    }
    shell_item_release(item);
    return id ? S_OK : (HRESULT)0x8007000eu;
}

__declspec(dllexport) HRESULT SHILCreateFromPath(const WCHAR *path,
    void **id, unsigned *attributes)
{
    unsigned requested = attributes ? *attributes : 0;
    return SHParseDisplayName(path, NULL, id, requested, attributes);
}

__declspec(dllexport) HRESULT SHGetSpecialFolderLocation(HWND window, int folder, void **out)
{
    (void)window;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!(folder & 0xff)) {
        /* Desktop is the empty absolute PIDL. */
        FS_ITEM_ID *root = CoTaskMemAlloc(sizeof(*root));
        if (!root) return (HRESULT)0x8007000eu;
        root->Size = 0;
        *out = root;
        return S_OK;
    }
    return SHParseDisplayName(folder_path(folder), NULL, out, 0, NULL);
}

__declspec(dllexport) HRESULT SHGetFolderLocation(HWND window, int folder,
    HANDLE token, DWORD reserved, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (reserved) return (HRESULT)0x80070057u;
    if (token) return SHELL_E_NOTIMPL;
    return SHGetSpecialFolderLocation(window, folder, out);
}

FS_ITEM_ID *SHCloneSpecialIDList(HWND window, int folder, BOOL create)
{
    if (create && (folder & 0xff)) SHCreateDirectory(window, folder_path(folder));
    void *out = NULL;
    return SHGetSpecialFolderLocation(window, folder, &out) < 0 ? NULL : out;
}

FS_ITEM_ID *ILCreateFromPathW(const WCHAR *path)
{
    void *out = NULL;
    return SHParseDisplayName(path, NULL, &out, 0, NULL) < 0 ? NULL : out;
}

__declspec(dllexport) HRESULT SHGetKnownFolderIDList(const SHELL_GUID *id,
    DWORD flags, HANDLE token, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    WCHAR *path;
    HRESULT status = SHGetKnownFolderPath(id, flags, token, &path);
    if (status < 0) return status;
    status = SHParseDisplayName(path, NULL, out, 0, NULL);
    CoTaskMemFree(path);
    return status;
}

__declspec(dllimport) DWORD GetPrivateProfileStringW(const WCHAR *, const WCHAR *,
    const WCHAR *, WCHAR *, DWORD, const WCHAR *);

__declspec(dllexport) HRESULT SHGetLocalizedName(const WCHAR *path,
    WCHAR *module, UINT capacity, int *resource)
{
    if (!path || !module || !capacity || !resource) return (HRESULT)0x80070057u;
    *module = 0;
    *resource = 0;
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == (DWORD)-1) return (HRESULT)0x80070002u;
    const WCHAR *section = L".ShellClassInfo", *key = L"LocalizedResourceName";
    WCHAR ini[MAX_PATH];
    if (!copy_path(ini, path)) return (HRESULT)0x800700ceu;
    unsigned length = 0, base = 0;
    while (ini[length]) {
        if (ini[length] == '\\' || ini[length] == '/') base = length + 1;
        ++length;
    }
    if (!(attributes & 0x10)) {
        section = L"LocalizedFileNames";
        key = path + base;
        length = base;
    }
    if (length && ini[length - 1] != '\\' && ini[length - 1] != '/') {
        if (length + 1 >= MAX_PATH) return (HRESULT)0x800700ceu;
        ini[length++] = '\\';
    }
    const WCHAR suffix[] = L"desktop.ini";
    if (length + sizeof(suffix) / sizeof(WCHAR) > MAX_PATH) return (HRESULT)0x800700ceu;
    for (unsigned i = 0; i < sizeof(suffix) / sizeof(WCHAR); ++i) ini[length + i] = suffix[i];
    WCHAR entry[MAX_PATH];
    DWORD count = GetPrivateProfileStringW(section, key, L"", entry, MAX_PATH, ini);
    if (!count || entry[0] != '@') return (HRESULT)0x80070490u;
    WCHAR *comma = NULL;
    for (WCHAR *p = entry + 1; *p; ++p) if (*p == ',') comma = p;
    if (!comma || comma == entry + 1 || comma[1] != '-' || !comma[2])
        return (HRESULT)0x8007000du;
    int number = 0;
    for (const WCHAR *p = comma + 2; *p; ++p) {
        if (*p < '0' || *p > '9' || number > 6553) return (HRESULT)0x8007000du;
        number = number * 10 + *p - '0';
    }
    if (!number || number > 65535) return (HRESULT)0x8007000du;
    unsigned chars = comma - entry - 1;
    if (chars >= capacity) return (HRESULT)0x8007007au;
    for (unsigned i = 0; i < chars; ++i) module[i] = entry[i + 1];
    module[chars] = 0;
    *resource = number;
    return S_OK;
}

typedef struct FS_FOLDER FS_FOLDER;
typedef struct {
    unsigned Type;
    union { WCHAR *Wide; unsigned Offset; char Ansi[MAX_PATH]; } Value;
} FS_STRRET;
typedef struct {
    HRESULT (*QueryInterface)(FS_FOLDER *, const SHELL_GUID *, void **);
    DWORD (*AddRef)(FS_FOLDER *);
    DWORD (*Release)(FS_FOLDER *);
    HRESULT (*ParseDisplayName)(FS_FOLDER *, ...);
    HRESULT (*EnumObjects)(FS_FOLDER *, HWND, DWORD, void **);
    HRESULT (*BindToObject)(FS_FOLDER *, const FS_ITEM_ID *, void *, const SHELL_GUID *, void **);
    HRESULT (*BindToStorage)(FS_FOLDER *, ...);
    HRESULT (*CompareIDs)(FS_FOLDER *, ...);
    HRESULT (*CreateViewObject)(FS_FOLDER *, HWND, const SHELL_GUID *, void **);
    HRESULT (*GetAttributesOf)(FS_FOLDER *, UINT, const FS_ITEM_ID *const *, DWORD *);
    HRESULT (*GetUIObjectOf)(FS_FOLDER *, HWND, UINT, const FS_ITEM_ID *const *, const SHELL_GUID *, UINT *, void **);
    HRESULT (*GetDisplayNameOf)(FS_FOLDER *, const FS_ITEM_ID *, DWORD, FS_STRRET *);
    HRESULT (*SetNameOf)(FS_FOLDER *, ...);
} FS_FOLDER_VTABLE;
struct FS_FOLDER {
    const FS_FOLDER_VTABLE *Vtable;
    const void *Persist;
    DWORD References;
    WCHAR Path[MAX_PATH];
};

static const SHELL_GUID iid_shell_folder = {0x000214e6, 0, 0,
    {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};

static DWORD fs_folder_retain(FS_FOLDER *folder)
{
    return __atomic_add_fetch(&folder->References, 1, __ATOMIC_RELAXED);
}

static DWORD fs_folder_release(FS_FOLDER *folder)
{
    DWORD count = __atomic_sub_fetch(&folder->References, 1, __ATOMIC_ACQ_REL);
    if (!count) CoTaskMemFree(folder);
    return count;
}

static FS_FOLDER *fs_persist_owner(void *self)
{
    return (FS_FOLDER *)((BYTE *)self - __builtin_offsetof(FS_FOLDER,Persist));
}

static HRESULT fs_folder_query(FS_FOLDER *folder, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = 0;
    static const SHELL_GUID persist={0x10c,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    static const SHELL_GUID persist_folder={0x214ea,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    static const SHELL_GUID persist_folder2={0x1ac3d9f0,0x175c,0x11d1,{0x95,0xbe,0,0x60,0x97,0x97,0xea,0x4f}};
    if (!iid) return SHELL_E_NOINTERFACE;
    if (equal_guid(iid,&iid_shell_folder) || equal_guid(iid,&iid_unknown)) *out=folder;
    else if (equal_guid(iid,&persist) || equal_guid(iid,&persist_folder) ||
             equal_guid(iid,&persist_folder2)) *out=&folder->Persist;
    else return SHELL_E_NOINTERFACE;
    fs_folder_retain(folder);
    return S_OK;
}

static HRESULT fs_persist_query(void *self, const SHELL_GUID *iid, void **out)
{
    return fs_folder_query(fs_persist_owner(self),iid,out);
}
static DWORD fs_persist_add(void *self) { return fs_folder_retain(fs_persist_owner(self)); }
static DWORD fs_persist_release(void *self) { return fs_folder_release(fs_persist_owner(self)); }
static HRESULT fs_persist_class(void *self, SHELL_GUID *out)
{
    (void)self;
    if (!out) return SHELL_E_POINTER;
    *out = (SHELL_GUID){0xf3364ba0,0x65b9,0x11ce,{0xa9,0xba,0,0xaa,0,0x4a,0xe8,0x37}};
    return S_OK;
}
static HRESULT fs_persist_initialize(void *self, const FS_ITEM_ID *id)
{
    WCHAR path[MAX_PATH]; path[0]=0;
    if (!id || (id->Size && !SHGetPathFromIDListW(id,path))) return (HRESULT)0x80070057u;
    if (path[0]) {
        DWORD attr=GetFileAttributesW(path);
        if (attr==(DWORD)-1 || !(attr&16)) return (HRESULT)0x80070003u;
    }
    copy_path(fs_persist_owner(self)->Path,path);
    return S_OK;
}
static HRESULT fs_persist_current(void *self, FS_ITEM_ID **out)
{
    if (!out) return SHELL_E_POINTER;
    const WCHAR *path=fs_persist_owner(self)->Path;
    FS_ITEM_ID desktop={0};
    *out=path[0] ? ILCreateFromPathW(path) : ILClone(&desktop);
    return *out ? S_OK : E_FAIL;
}
static const void *const fs_persist_methods[] = {
    fs_persist_query, fs_persist_add, fs_persist_release, fs_persist_class,
    fs_persist_initialize, fs_persist_current
};

static HRESULT fs_folder_unsupported(FS_FOLDER *folder, ...)
{
    (void)folder;
    return SHELL_E_NOTIMPL;
}

static HRESULT fs_folder_name(FS_FOLDER *folder, const FS_ITEM_ID *id,
                              DWORD flags, FS_STRRET *out)
{
    if (!out) return SHELL_E_POINTER;
    SHELL_ITEM item;
    item.Attributes = 0x40000000u; /* SFGAO_FILESYSTEM */
    copy_path(item.Path, folder->Path);
    if (!id || !fs_append_path(item.Path, id, 0)) return E_FAIL;
    out->Type = 0; /* STRRET_WSTR */
    return shell_item_name(&item, (flags & 0x8000) && !(flags & 1) ?
                           0x80058000u : 0, &out->Value.Wide);
}

static HRESULT fs_folder_attributes(FS_FOLDER *folder, UINT count,
    const FS_ITEM_ID *const *items, DWORD *mask)
{
    if (!mask || (count && !items)) return (HRESULT)0x80070057u;
    DWORD result = *mask ? *mask : 0xffffffffu;
    for (UINT i = 0; i < (count ? count : 1); ++i) {
        WCHAR path[MAX_PATH];
        copy_path(path, folder->Path);
        if (count && (!items[i] || !fs_append_path(path, items[i], FALSE)))
            return (HRESULT)0x80070057u;
        if (!path[0] || programs_root(path)) {
            result &= 0x20000000u; /* the desktop namespace root */
            continue;
        }
        DWORD attrs = GetFileAttributesW(path);
        if (attrs == (DWORD)-1) return (HRESULT)0x80070002u;
        DWORD flags = 0x40000000u; /* SFGAO_FILESYSTEM */
        if (attrs & 0x10) flags |= 0x20000000u | 0x00800000u; /* FOLDER, FILESYSANCESTOR */
        else flags |= 0x00400000u; /* STREAM */
        if (attrs & 1) flags |= 0x40000u;
        if (attrs & 2) flags |= 0x80000u;
        if (attrs & 4) flags |= 0x1000u;
        result &= flags;
    }
    *mask = result;
    return S_OK;
}

static HRESULT fs_folder_bind(FS_FOLDER *folder, const FS_ITEM_ID *id,
    void *context, const SHELL_GUID *iid, void **out);

static HRESULT fs_folder_enum(FS_FOLDER *, HWND, DWORD, void **);

static HRESULT fs_create_view(FS_FOLDER *, HWND, const SHELL_GUID *, void **);

#include "ShellContextMenu.inc"

static const FS_FOLDER_VTABLE fs_folder_vtable = {
    fs_folder_query, fs_folder_retain, fs_folder_release,
    fs_folder_unsupported, fs_folder_enum, fs_folder_bind,
    fs_folder_unsupported, fs_folder_unsupported, fs_create_view,
    fs_folder_attributes, fs_folder_ui, fs_folder_name, fs_folder_unsupported
};

__declspec(dllexport) HRESULT SHBindToParent(const FS_ITEM_ID *id,
    const SHELL_GUID *iid, void **parent, const FS_ITEM_ID **last_item)
{
    if (last_item) *last_item = 0;
    if (!parent) return SHELL_E_POINTER;
    *parent = 0;
    if (!id || !id->Size) return E_FAIL;
    WCHAR path[MAX_PATH], validated[MAX_PATH];
    path[0] = validated[0] = 0;
    while (id->Size) {
        if (!fs_append_path(validated, id, 1)) return E_FAIL;
        const FS_ITEM_ID *next = fs_next(id);
        if (!next->Size) break;
        copy_path(path, validated);
        id = next;
    }
    FS_FOLDER *folder = CoTaskMemAlloc(sizeof(*folder));
    if (!folder) return (HRESULT)0x8007000eu;
    folder->Vtable = &fs_folder_vtable;
    folder->Persist = fs_persist_methods;
    folder->References = 1;
    copy_path(folder->Path, path);
    HRESULT status = fs_folder_query(folder, iid, parent);
    fs_folder_release(folder);
    if (status == S_OK && last_item) *last_item = id;
    return status;
}

__declspec(dllexport) HRESULT SHCreateShellItem(const FS_ITEM_ID *parent_id,
    FS_FOLDER *folder, const FS_ITEM_ID *child, SHELL_ITEM **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = 0;
    if (!child) return (HRESULT)0x80070057u;
    if (folder && !parent_id) {
        FS_STRRET name;
        HRESULT status = folder->Vtable->GetDisplayNameOf(folder, child, 0x8000, &name);
        if (status < 0) return status;
        if (name.Type != 0) return SHELL_E_NOTIMPL;
        status = make_shell_item(name.Value.Wide, out);
        CoTaskMemFree(name.Value.Wide);
        return status;
    }
    WCHAR path[MAX_PATH];
    path[0] = 0;
    if ((parent_id && !fs_append_path(path, parent_id, 0)) ||
        !fs_append_path(path, child, 0))
        return (HRESULT)0x80070057u;
    return make_shell_item(path, out);
}

__declspec(dllexport) HRESULT SHCreateItemWithParent(const FS_ITEM_ID *parent_id,
    FS_FOLDER *folder, const FS_ITEM_ID *child, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    SHELL_ITEM *item;
    HRESULT status = SHCreateShellItem(parent_id, folder, child, &item);
    if (status < 0) return status;
    status = shell_item_query(item, iid, out);
    shell_item_release(item);
    return status;
}

__declspec(dllexport) HRESULT SHBindToFolderIDListParentEx(FS_FOLDER *root,
    const FS_ITEM_ID *id, void *context, const SHELL_GUID *iid, void **out,
    const FS_ITEM_ID **last_item)
{
    if (!root) return SHBindToParent(id, iid, out, last_item);
    if (last_item) *last_item = NULL;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    unsigned size = ILGetSize(id);
    if (size <= sizeof(id->Size)) return (HRESULT)0x80070057u;
    const FS_ITEM_ID *last = id;
    while (fs_next(last)->Size) last = fs_next(last);
    HRESULT status;
    if (last == id) {
        status = root->Vtable->QueryInterface(root, iid, out);
    } else {
        unsigned bytes = (const unsigned char *)last - (const unsigned char *)id;
        unsigned char *parent = CoTaskMemAlloc(bytes + sizeof(id->Size));
        if (!parent) return (HRESULT)0x8007000eu;
        const unsigned char *source = (const unsigned char *)id;
        for (unsigned i = 0; i < bytes; ++i) parent[i] = source[i];
        parent[bytes] = parent[bytes + 1] = 0;
        status = root->Vtable->BindToObject(root, (const FS_ITEM_ID *)parent,
                                           context, iid, out);
        CoTaskMemFree(parent);
    }
    if (status >= 0 && last_item) *last_item = last;
    return status;
}

__declspec(dllexport) HRESULT SHBindToFolderIDListParent(FS_FOLDER *root,
    const FS_ITEM_ID *id, const SHELL_GUID *iid, void **out,
    const FS_ITEM_ID **last_item)
{
    return SHBindToFolderIDListParentEx(root, id, NULL, iid, out, last_item);
}

__declspec(dllexport) HRESULT SHBindToObject(FS_FOLDER *root,
    const FS_ITEM_ID *id, void *context, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (root) {
        if (!id || !id->Size) return root->Vtable->QueryInterface(root, iid, out);
        return root->Vtable->BindToObject(root, id, context, iid, out);
    }

    WCHAR path[MAX_PATH];
    path[0] = 0;
    if (programs_id(id) && !fs_next(id)->Size) {
        if (!namespace_name(&programs_folder_id,path)) return E_FAIL;
    } else if (id && id->Size) {
        if (!SHGetPathFromIDListW(id, path)) return (HRESULT)0x80070057u;
        DWORD attributes = GetFileAttributesW(path);
        if (attributes == (DWORD)-1 || !(attributes & 0x10))
            return (HRESULT)0x80070003u;
    }
    FS_FOLDER *folder = CoTaskMemAlloc(sizeof(*folder));
    if (!folder) return (HRESULT)0x8007000eu;
    folder->Vtable = &fs_folder_vtable;
    folder->Persist = fs_persist_methods;
    folder->References = 1;
    copy_path(folder->Path, path);
    HRESULT status = fs_folder_query(folder, iid, out);
    fs_folder_release(folder);
    return status;
}

static HRESULT fs_folder_bind(FS_FOLDER *folder, const FS_ITEM_ID *id,
    void *context, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!id || !id->Size || !iid) return (HRESULT)0x80070057u;
    if (!folder->Path[0]) return SHBindToObject(NULL, id, context, iid, out);
    WCHAR path[MAX_PATH];
    copy_path(path, folder->Path);
    if (!fs_append_path(path, id, FALSE)) return (HRESULT)0x80070057u;
    void *full = NULL;
    HRESULT hr = SHParseDisplayName(path, context, &full, 0, NULL);
    if (hr >= 0) {
        hr = SHBindToObject(NULL, full, context, iid, out);
        CoTaskMemFree(full);
    }
    return hr;
}


__declspec(dllexport) void ILFree(void *item_id_list)
{ CoTaskMemFree(item_id_list); }

#include "ShellItemArray.inc"
#include "ShellDataObject.inc"
#include "ShellDesktop.inc"
#include "ShellSettings.inc"
#include "ShellIdList.inc"

__declspec(dllexport) void SHAddToRecentDocs(unsigned format, const void *item)
{
    /* The shell does not maintain a recent-items folder. */
    (void)format;
    (void)item;
}

#include "ShellNotify.inc"

__declspec(dllimport) HANDLE LoadImageW(HINSTANCE, const WCHAR *, UINT, int, int, UINT);
__declspec(dllexport) UINT ExtractIconExW(const WCHAR *, int, HICON *, HICON *, UINT);
BOOL FileIconInit(BOOL);
static int cache_file_icon(const WCHAR *, int);
typedef struct {
    DWORD Size;
    HANDLE Icon;
    int SystemIndex, ResourceIndex;
    WCHAR Path[MAX_PATH];
} SHELL_STOCK_ICON_INFO;
_Static_assert(sizeof(SHELL_STOCK_ICON_INFO) == 544, "SHSTOCKICONINFO x64");

__declspec(dllexport) HRESULT SHGetStockIconInfo(int id, unsigned flags,
                                                SHELL_STOCK_ICON_INFO *info)
{
    if (!info || info->Size != sizeof(*info) || id < 0 || id >= 181)
        return (HRESULT)0x80070057u;
    int resource = id == 3 || id == 4 ? 4 : 1;
    info->Icon = NULL;
    info->ResourceIndex = -resource;
    info->SystemIndex = -1;
    copy_path(info->Path, L"C:\\Windows\\System32\\shell32.dll");
    if (flags & 0x4000) { /* SHGSI_SYSICONINDEX */
        if (!FileIconInit(TRUE)) return (HRESULT)0x8007000eu;
        info->SystemIndex = cache_file_icon(info->Path, -resource);
        if (info->SystemIndex < 0) return (HRESULT)0x80004005u;
    }
    if (flags & 0x100) { /* SHGSI_ICON */
        int size = flags & 1 ? 16 : 32;
        info->Icon = LoadImageW(GetModuleHandleW(L"shell32.dll"),
                                (const WCHAR *)(UINT_PTR)resource, 1, size, size, 0);
        if (!info->Icon) return (HRESULT)0x80004005u;
    }
    return S_OK;
}

typedef struct {
    HICON icon;
    int icon_index;
    DWORD attributes;
    WCHAR display_name[MAX_PATH], type_name[80];
} SHELL_FILE_INFO;

__declspec(dllexport) unsigned long long SHGetFileInfoW(const WCHAR *path,
    DWORD file_attributes, SHELL_FILE_INFO *info, unsigned size, unsigned flags)
{
    enum {
        SmallIcon = 1, UseFileAttributes = 0x10, Icon = 0x100,
        DisplayName = 0x200, TypeName = 0x400, Attributes = 0x800
    };
    unsigned supported = SmallIcon | UseFileAttributes | Icon |
                         DisplayName | TypeName | Attributes;
    if (!path || !*path || !info || size < sizeof(*info) || (flags & ~supported))
        return 0;
    if (!(flags & UseFileAttributes)) {
        file_attributes = GetFileAttributesW(path);
        if (file_attributes == (DWORD)-1) return 0;
    }
    const WCHAR *leaf = path;
    for (const WCHAR *p = path; *p; ++p)
        if ((p[0] == '\\' || p[0] == '/') && p[1])
            leaf = p + 1;
    if (flags & DisplayName)
        copy_path(info->display_name, leaf);
    if (flags & TypeName) {
        const WCHAR *type = file_attributes & 0x10 ? L"File folder" : L"File";
        unsigned i = 0;
        for (; type[i]; ++i) info->type_name[i] = type[i];
        info->type_name[i] = 0;
    }
    if (flags & Attributes) {
        info->attributes = 0x40000000u; /* SFGAO_FILESYSTEM */
        if (file_attributes & 0x10) info->attributes |= 0x20000000u; /* SFGAO_FOLDER */
        if (file_attributes & 1) info->attributes |= 0x40000u; /* SFGAO_READONLY */
    }
    if (flags & Icon) {
        info->icon = NULL;
        info->icon_index = 0;
        unsigned n = 0;
        while (leaf[n]) ++n;
        if (!(flags & UseFileAttributes) && !(file_attributes & 16) && n > 4 &&
            CompareStringOrdinal(leaf+n-4,-1,L".exe",-1,TRUE)==2)
            ExtractIconExW(path, 0, flags & SmallIcon ? NULL : &info->icon,
                           flags & SmallIcon ? &info->icon : NULL, 1);
        if (!info->icon) {
            SHELL_STOCK_ICON_INFO stock;
            stock.Size = sizeof(stock);
            if (SHGetStockIconInfo(file_attributes & 16 ? 3 : 0,
                                   Icon | (flags & SmallIcon), &stock) != S_OK) return 0;
            info->icon = stock.Icon;
        }
    }
    return 1;
}

#include "TaskSupport.inc"
#include "ShellExplorer.inc"
#include "ShellFileOperation.inc"
#include "ShellSearch.inc"
#include "ShellServices.inc"
#include "ShellWindowProperties.inc"
#include "ShellCondition.inc"
static HRESULT shell_item_bind(SHELL_ITEM *item, void *ctx, const SHELL_GUID *handler,
                               const SHELL_GUID *iid, void **out)
{
    static const SHELL_GUID sf_object = {
        0x3981e224,0xf559,0x11d3,{0x8e,0x3a,0,0xc0,0x4f,0x68,0x37,0xd5}
    };
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!handler || !iid) return (HRESULT)0x80070057u;
    SHELL_GUID sf_view = sf_object;
    sf_view.Data1 = 0x3981e226;
    BOOL view = equal_guid(handler, &sf_view);
    if (!view && !equal_guid(handler, &sf_object)) return (HRESULT)0x800401e6u; /* MK_E_NOOBJECT */
    void *pidl = NULL;
    HRESULT hr = SHParseDisplayName(item->Path, ctx, &pidl, 0, NULL);
    if (hr < 0) return hr;
    if (view) {
        FS_FOLDER *folder = NULL;
        hr = SHBindToObject(NULL, pidl, ctx, &iid_shell_folder, (void **)&folder);
        if (hr >= 0) {
            hr = folder->Vtable->CreateViewObject(folder, NULL, iid, out);
            folder->Vtable->Release(folder);
        }
    } else hr = SHBindToObject(NULL, pidl, ctx, iid, out);
    CoTaskMemFree(pidl);
    return hr;
}

#include "ShellItemProperties.inc"
#include "ShellCommands.inc"
#include "ShellIconExtract.inc"
#include "ShellDesktopView.inc"
#include "ShellFolderView.inc"
#include "ShellLinks.inc"
#include "ShellSelection.inc"
#include "ShellFolderTypes.inc"
#include "ShellCategories.inc"
#include "ShellPins.inc"
#include "ShellFolderEnum.inc"
