/* Single interactive session host for the Windows 7 DWM LPC client. */
typedef void *HANDLE;
typedef unsigned long DWORD;
typedef unsigned short WORD;
typedef unsigned long long U64;
typedef struct { HANDLE process, thread; DWORD pid, tid; } PROCESS_INFO;
typedef struct { WORD length, maximum; const WORD *text; } STRING;
typedef struct { DWORD size; HANDLE root; STRING *name; DWORD flags; void *sd, *qos; } ATTRS;
typedef struct {
    WORD length, total, type, offset;
    U64 pid, tid;
    DWORD id, padding;
    U64 view;
    DWORD method;
    long status;
    union {
        WORD port[59];
        struct { DWORD session, pid; HANDLE process; } host;
        unsigned char raw[464];
    };
} MESSAGE;
_Static_assert(sizeof(MESSAGE) == 512 && __builtin_offsetof(MESSAGE,port) == 48, "LPC layout");
#define IMPORT __declspec(dllimport)
IMPORT long NtCreateWaitablePort(HANDLE *, ATTRS *, DWORD, DWORD, DWORD);
IMPORT long NtReplyWaitReceivePort(HANDLE, void **, MESSAGE *, MESSAGE *);
IMPORT long NtAcceptConnectPort(HANDLE *, void *, MESSAGE *, int, void *, void *);
IMPORT long NtCompleteConnectPort(HANDLE);
IMPORT long NtReplyPort(HANDLE, MESSAGE *);
IMPORT long NtDisplayString(const char *);
IMPORT U64 SvNtUserSessionPort(HANDLE, HANDLE, DWORD);
IMPORT int SetEvent(HANDLE);
IMPORT HANDLE CreateEventW(void *, int, int, const WORD *);
IMPORT int CreateProcessW(const WORD *, WORD *, void *, void *, int, DWORD, void *,
                          const WORD *, void *, PROCESS_INFO *);
IMPORT DWORD GetCurrentProcessId(void);
IMPORT HANDLE OpenProcess(DWORD, int, DWORD);
IMPORT int DuplicateHandle(HANDLE,HANDLE,HANDLE,HANDLE *,DWORD,int,DWORD);
IMPORT int CloseHandle(HANDLE);
IMPORT DWORD WaitForMultipleObjects(DWORD,const HANDLE *,int,DWORD);
IMPORT int GetExitCodeProcess(HANDLE,DWORD *);
IMPORT void ExitProcess(DWORD);

static int register_client(MESSAGE *msg, PROCESS_INFO *child)
{
    if (msg->length != 8 + sizeof(msg->port) || msg->port[58] || msg->port[0] != '\\')
        return 0;
    HANDLE self = OpenProcess(0x100000,0,GetCurrentProcessId()), remote = 0;
    if (!self) return 0;
    int ok = DuplicateHandle((HANDLE)-1,self,child->process,&remote,0x100000,0,0);
    CloseHandle(self);
    if (!ok) return 0;
    msg->host.session = 0;
    msg->host.pid = GetCurrentProcessId();
    msg->host.process = remote;
    return 1;
}

static DWORD run(void)
{
    static const WORD path[] = L"\\UxSmsApiPort";
    STRING name = {sizeof(path)-2,sizeof(path),path};
    ATTRS attrs = {sizeof(attrs),0,&name,0,0,0};
    HANDLE port, server = 0;
    long status = NtCreateWaitablePort(&port,&attrs,64,sizeof(MESSAGE),8192);
    if (status < 0) { NtDisplayString("[uxsms] listener failed"); return status; }
    HANDLE ready = CreateEventW(0,1,0,L"DwmStartupEvent");
    if (!ready) return 1;
    HANDLE listening = CreateEventW(0,1,0,L"UxSmsListenerReady");
    if (!listening) return 1;
    PROCESS_INFO child = {0};
    /* A compositor can register the session before requesting the service.
     * Authorize only the kernel-recorded owner, never a PID from LPC data. */
    child.pid = (DWORD)SvNtUserSessionPort(0,0,2);
    static WORD program[] = L"C:\\WINDOWS7\\DWM.EXE";
    static DWORD startup[26] = {104};
    /* Publish the listener before the launched child can register. The
     * port queues connects until the host enters its receive loop. */
    if (!SetEvent(listening)) return 2;
    if (child.pid) {
        child.process = OpenProcess(0x00101040u,0,child.pid);
        if (!child.process) return 2;
        NtDisplayString("[uxsms] attached to session owner");
    } else {
        if (!CreateProcessW(program,program,0,0,0,0,0,0,startup,&child)) return 2;
        CloseHandle(child.thread);
    }
    HANDLE waits[] = {child.process,port,ready};
    DWORD count = 3;
    int registered = 0;
    for (;;) {
        DWORD result = WaitForMultipleObjects(count,waits,0,0xffffffff);
        if (!result) {
            DWORD code;
            return GetExitCodeProcess(child.process,&code) ? code : 3;
        }
        if (result == 2) {
            NtDisplayString("[uxsms] startup event signalled");
            count = 2;
            continue;
        }
        if (result != 1) return 4;
        MESSAGE msg;
        status = NtReplyWaitReceivePort(port,0,0,&msg);
        if (status < 0) return status;
        if (msg.type == 10) {
            int accept = !server && msg.pid == child.pid;
            status = NtAcceptConnectPort(&server,0,&msg,accept,0,0);
            if (!accept) continue;
            if (status < 0 || NtCompleteConnectPort(server) < 0) return 5;
            NtDisplayString("[uxsms] session client connected");
            continue;
        }
        if (msg.type != 1 || !server || msg.pid != child.pid) continue;
        msg.status = (long)0x80004001;
        if (msg.length >= 8 && msg.method == 1 && !registered) {
            registered = register_client(&msg,&child);
            msg.status = registered ? 0 : (long)0x80004005;
            NtDisplayString(registered ? "[uxsms] session registered" : "[uxsms] registration failed");
        } else NtDisplayString("[uxsms] unknown request");
        msg.length = 8 + (msg.status ? 0 : sizeof(msg.host));
        msg.total = 40 + msg.length;
        status = NtReplyPort(server,&msg);
        if (status < 0) return status;
    }
}

void start(void) { ExitProcess(run()); }
