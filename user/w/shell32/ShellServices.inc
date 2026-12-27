/* A shell service is an in-process IOleCommandTarget. COM calls can
 * reenter the shell, so reserve the slot before activation or shutdown. */
typedef struct SERVICE_TARGET SERVICE_TARGET;
struct SERVICE_TARGET {
    const struct {
        HRESULT (*Query)(SERVICE_TARGET *, const SHELL_GUID *, void **);
        DWORD (*AddRef)(SERVICE_TARGET *);
        DWORD (*Release)(SERVICE_TARGET *);
        HRESULT (*QueryStatus)(SERVICE_TARGET *, const SHELL_GUID *, DWORD, void *, void *);
        HRESULT (*Exec)(SERVICE_TARGET *, const SHELL_GUID *, DWORD, DWORD, void *, void *);
    } *methods;
};
typedef struct {
    SHELL_GUID clsid;
    SERVICE_TARGET *target;
    DWORD thread;
    BOOL busy;
} SHELL_SERVICE;
static SHELL_SERVICE services[32];
static BYTE service_busy;

static void service_enter(void)
{
    while (__atomic_test_and_set(&service_busy, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
}

static void service_leave(void)
{ __atomic_clear(&service_busy, __ATOMIC_RELEASE); }

__declspec(dllexport) HRESULT SHEnableServiceObject(const SHELL_GUID *clsid, BOOL enable)
{
    static const SHELL_GUID iid_command = {0xb722bccb,0x4e68,0x101b,
        {0xa2,0xbc,0,0xaa,0,0x40,0x47,0x70}};
    static const SHELL_GUID group = {0x214d2,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    if (!clsid) return SHELL_E_POINTER;
    DWORD thread = GetCurrentThreadId();
    SHELL_SERVICE *slot = NULL, *empty = NULL;
    service_enter();
    for (unsigned i = 0; i < sizeof(services) / sizeof(*services); ++i) {
        if (!services[i].thread) { if (!empty) empty = &services[i]; continue; }
        if (equal_guid(&services[i].clsid, clsid)) { slot = &services[i]; break; }
    }
    if (slot && slot->busy) { service_leave(); return (HRESULT)0x800700aau; }
    if (!!slot == !!enable) { service_leave(); return 1; }
    if (!slot) {
        if (!empty) { service_leave(); return (HRESULT)0x8007000eu; }
        slot = empty;
        slot->clsid = *clsid;
        slot->thread = thread;
    } else if (slot->thread != thread) {
        service_leave();
        return (HRESULT)0x8001010eu; /* RPC_E_WRONG_THREAD */
    }
    slot->busy = TRUE;
    SERVICE_TARGET *target = slot->target;
    service_leave();

    HRESULT hr = S_OK;
    if (enable) hr = CoCreateInstance(clsid, NULL, 1, &iid_command, (void **)&target);
    if (hr >= 0 && !target) hr = SHELL_E_NOINTERFACE;
    if (hr >= 0)
        hr = target->methods->Exec(target, &group, enable ? 2 : 3, 0, NULL, NULL);
    if ((enable && hr < 0) || (!enable && hr >= 0)) {
        if (target) target->methods->Release(target);
        target = NULL;
    }
    service_enter();
    slot->target = target;
    if (!target) slot->thread = 0;
    slot->busy = FALSE;
    service_leave();
    return hr;
}

__declspec(dllimport) HANDLE OpenSCManagerW(const WCHAR *, const WCHAR *, DWORD);
__declspec(dllimport) HANDLE OpenServiceW(HANDLE, const WCHAR *, DWORD);
__declspec(dllimport) BOOL QueryServiceStatus(HANDLE, DWORD *);
__declspec(dllimport) BOOL CloseServiceHandle(HANDLE);

BOOL IsSearchEnabled(void)
{
    HANDLE manager = OpenSCManagerW(NULL, NULL, 1 /* SC_MANAGER_CONNECT */);
    if (!manager) return FALSE;
    HANDLE service = OpenServiceW(manager, L"WSearch", 4 /* SERVICE_QUERY_STATUS */);
    CloseServiceHandle(manager);
    if (!service) return FALSE;
    DWORD status[7];
    BOOL running = QueryServiceStatus(service, status) && status[1] == 4;
    CloseServiceHandle(service);
    return running;
}

HRESULT SHLaunchSearch(HWND owner, const void *scope, const WCHAR *query)
{
    return shell_search_window(owner, scope, query);
}

__declspec(dllimport) HMODULE LoadLibraryW(const WCHAR *);
__declspec(dllimport) void *GetProcAddress(HMODULE, const char *);
__declspec(dllimport) BOOL FreeLibrary(HMODULE);
__declspec(dllimport) DWORD GetSystemDirectoryW(WCHAR *, DWORD);

HRESULT SHStartNetConnectionDialogW(HWND owner, const WCHAR *remote, DWORD type)
{
    typedef struct {
        DWORD scope, type, display, usage;
        const WCHAR *local, *remote, *comment, *provider;
    } NETWORK_RESOURCE;
    typedef struct {
        DWORD size;
        HWND owner;
        NETWORK_RESOURCE *resource;
        DWORD flags, device;
    } CONNECTION_DIALOG;
    if (type != 1 && type != 2) return (HRESULT)0x80070057u;
    WCHAR path[MAX_PATH];
    DWORD length = GetSystemDirectoryW(path, MAX_PATH);
    static const WCHAR library[] = L"\\mpr.dll";
    if (!length || length > MAX_PATH - sizeof(library) / sizeof(*library)) return E_FAIL;
    copy_path(path + length, library);
    HMODULE provider = LoadLibraryW(path);
    if (!provider) return (HRESULT)0x800704c6u; /* ERROR_NO_NETWORK */
    DWORD result = 127;
    if (remote && *remote) {
        DWORD (*connect)(CONNECTION_DIALOG *) = (void *)GetProcAddress(provider, "WNetConnectionDialog1W");
        NETWORK_RESOURCE resource = {0, type, 0, 0, NULL, remote};
        CONNECTION_DIALOG dialog = {sizeof(dialog), owner, &resource, 1 /* CONNDLG_RO_PATH */};
        if (connect) result = connect(&dialog);
    } else {
        DWORD (*browse)(HWND, DWORD) = (void *)GetProcAddress(provider, "WNetConnectionDialog");
        if (browse) result = browse(owner, type);
    }
    FreeLibrary(provider);
    if (result == (DWORD)-1) result = 1223; /* ERROR_CANCELLED */
    return result ? (HRESULT)(0x80070000u | (result & 0xffff)) : S_OK;
}

/* ExplorerFrame brackets its message dispatch with these calls. A successful
 * InitThread on an initialized DirectUI thread acquires a reference. Balance
 * exactly that reference after the outer dispatch, including nested loops. */
__declspec(dllimport) DWORD TlsAlloc(void);
__declspec(dllimport) BOOL TlsFree(DWORD);
__declspec(dllimport) void *TlsGetValue(DWORD);
__declspec(dllimport) BOOL TlsSetValue(DWORD, void *);
static DWORD dui_slot = (DWORD)-1;

typedef struct {
    UINT depth;
    HRESULT (*uninit)(void);
} DUI_SCOPE;

HRESULT DUI_Shell32_StartDeferUninitialization(void)
{
    DWORD slot = __atomic_load_n(&dui_slot, __ATOMIC_ACQUIRE);
    if (slot == (DWORD)-1) {
        DWORD fresh = TlsAlloc();
        if (fresh == (DWORD)-1) return (HRESULT)0x8007000eu;
        if (__atomic_compare_exchange_n(&dui_slot, &slot, fresh, FALSE,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            slot = fresh;
        else TlsFree(fresh);
    }
    DUI_SCOPE *scope = TlsGetValue(slot);
    if (scope) { ++scope->depth; return S_OK; }
    HMODULE module = GetModuleHandleW(L"dui70.dll");
    if (!module) return (HRESULT)0x8007007eu;
    HRESULT (*init)(DWORD) = (void *)GetProcAddress(module, "InitThread");
    HRESULT (*uninit)(void) = (void *)GetProcAddress(module, "UnInitThread");
    if (!init || !uninit) return (HRESULT)0x8007007fu;
    scope = CoTaskMemAlloc(sizeof(*scope));
    if (!scope) return (HRESULT)0x8007000eu;
    *scope = (DUI_SCOPE){1, uninit};
    HRESULT hr = init(0);
    if (hr >= 0 && TlsSetValue(slot, scope)) return hr;
    if (hr >= 0) { uninit(); hr = (HRESULT)0x8007000eu; }
    CoTaskMemFree(scope);
    return hr;
}

HRESULT DUI_Shell32_EndDeferUninitialization(void)
{
    DWORD slot = __atomic_load_n(&dui_slot, __ATOMIC_ACQUIRE);
    DUI_SCOPE *scope = slot == (DWORD)-1 ? NULL : TlsGetValue(slot);
    if (!scope) return (HRESULT)0x8000ffffu;
    if (scope->depth > 1) { --scope->depth; return S_OK; }
    if (!TlsSetValue(slot, NULL)) return E_FAIL;
    HRESULT hr = scope->uninit();
    CoTaskMemFree(scope);
    return hr;
}
