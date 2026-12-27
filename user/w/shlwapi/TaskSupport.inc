__declspec(dllimport) void SetLastError(unsigned long);
__declspec(dllimport) void *GetProcessHeap(void);
__declspec(dllimport) void *HeapAlloc(void *, unsigned long, unsigned long long);
__declspec(dllimport) int HeapFree(void *, unsigned long, void *);
__declspec(dllimport) void *CreateThread(void *, unsigned long long,
    unsigned long (*)(void *), void *, unsigned long, unsigned long *);
__declspec(dllimport) int CloseHandle(void *);

__declspec(dllimport) void *CreateEventW(void *, int, int, const WCHAR *);
__declspec(dllimport) int SetEvent(void *);
__declspec(dllimport) unsigned long WaitForMultipleObjects(unsigned long, void *const *, int, unsigned long);
__declspec(dllimport) long CoInitializeEx(void *, unsigned long);
__declspec(dllimport) void CoUninitialize(void);
__declspec(dllimport) long OleInitialize(void *);
__declspec(dllimport) void OleUninitialize(void);
__declspec(dllimport) void *GetModuleHandleW(const WCHAR *);

enum {
    CTF_INSIST = 1, CTF_THREAD_REF = 2, CTF_PROCESS_REF = 4,
    CTF_COINIT_STA = 8, CTF_OLEINITIALIZE = 0x800, CTF_COINIT_MTA = 0x1000
};

typedef struct {
    unsigned long (*Procedure)(void *), (*Callback)(void *);
    void *Data, *Ready;
    unsigned long Flags;
    SHELL_UNKNOWN *ThreadRef, *ProcessRef;
} SHELL_THREAD;

static void shell_thread_release(SHELL_THREAD *thread)
{
    if (thread->ThreadRef) thread->ThreadRef->Methods->Release(thread->ThreadRef);
    if (thread->ProcessRef) thread->ProcessRef->Methods->Release(thread->ProcessRef);
}

static unsigned long shell_thread_start(void *parameter)
{
    SHELL_THREAD thread = *(SHELL_THREAD *)parameter;
    HeapFree(GetProcessHeap(), 0, parameter);
    int com = 0, ole = 0;
    if (thread.Flags & (CTF_COINIT_STA | CTF_COINIT_MTA)) {
        unsigned long mode = (thread.Flags & CTF_COINIT_MTA) ? 4 : 6;
        com = CoInitializeEx(0, mode) >= 0;
    }
    if (thread.Flags & CTF_OLEINITIALIZE) ole = OleInitialize(0) >= 0;
    if (thread.Callback) thread.Callback(thread.Data);
    /* The caller can consume the callback's output as soon as we signal. */
    SetEvent(thread.Ready);
    unsigned long result = thread.Procedure(thread.Data);
    shell_thread_release(&thread);
    if (ole) OleUninitialize();
    if (com) CoUninitialize();
    return result;
}

__declspec(dllexport) int SHCreateThread(unsigned long (*procedure)(void *),
    void *data, unsigned long flags, unsigned long (*callback)(void *))
{
    if (!procedure) { SetLastError(87); return 0; }
    void *ready = CreateEventW(0, 0, 0, 0);
    if (ready) {
        SHELL_THREAD *thread = HeapAlloc(GetProcessHeap(), 0, sizeof(*thread));
        if (thread) {
            *thread = (SHELL_THREAD){procedure, callback, data, ready, flags, 0, 0};
            if (flags & CTF_THREAD_REF) SHGetThreadRef(&thread->ThreadRef);
            if (flags & CTF_PROCESS_REF) {
                void *shell = GetModuleHandleW((const WCHAR *)L"shell32.dll");
                long (*get_ref)(SHELL_UNKNOWN **) = shell
                    ? GetProcAddress(shell, "SHGetInstanceExplorer") : 0;
                if (get_ref) get_ref(&thread->ProcessRef);
            }
            void *worker = CreateThread(0, 0, shell_thread_start, thread, 0, 0);
            if (worker) {
                void *handles[] = {ready, worker};
                unsigned long status = WaitForMultipleObjects(2, handles, 0, 0xffffffffu);
                CloseHandle(worker);
                CloseHandle(ready);
                return status == 0;
            }
            shell_thread_release(thread);
            HeapFree(GetProcessHeap(), 0, thread);
        }
        CloseHandle(ready);
    }
    if (callback || !(flags & CTF_INSIST)) return 0;
    procedure(data);
    return 1;
}

__declspec(dllexport) int StrCmpICW(const WCHAR *a, const WCHAR *b)
{ return CompareStringOrdinal(a, -1, b, -1, 1) - 2; }

__declspec(dllexport) int SHGetFileDescriptionW(const WCHAR *path,
    const WCHAR *version_key, const WCHAR *display_name, WCHAR *out, unsigned *capacity)
{
    (void)path; (void)version_key; (void)display_name;
    if (out && capacity && *capacity) out[0] = 0;
    SetLastError(50); /* Executable version-description lookup is unavailable. */
    return 0;
}
__declspec(dllexport) int SHWindowsPolicy(const void *policy)
{
    (void)policy;
    SetLastError(50); /* No group-policy provider is installed. */
    return 0;
}
