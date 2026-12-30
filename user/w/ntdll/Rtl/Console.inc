#include "../../../../kernel/include/abi/ConsoleHost.h"

extern NTSTATUS NtCreateUserProcessSimple(const char *, const char *, HANDLE *,
    DWORD *, HANDLE, HANDLE, HANDLE, const char *, const char *, DWORD);
extern NTSTATUS NtClose(HANDLE);
extern NTSTATUS NtTerminateProcess(HANDLE, NTSTATUS);

/* The kernel has already installed the console and each standard handle.
 * Bring up its renderer before acquiring the loader lock or running user TLS.
 * Inherited, detached and windowless processes do not need a new renderer. */
void LdrpInitializeConsole(void)
{
    BYTE *peb = (BYTE *)read_teb_qword(0x60);
    BYTE *params = *(BYTE **)(peb + 0x20);
    if (!params || *(DWORD *)(params + 0x18) != CON_START_HOST) return;
    HANDLE console = *(HANDLE *)(params + 0x10);
    const char *path = "C:\\WINDOWS\\SYSTEM32\\conhost.exe";
    HANDLE host;
    DWORD pid;
    NTSTATUS status = NtCreateUserProcessSimple(path, path, &host, &pid,
        console, console, console, "C:\\", 0, 0);
    if (NT_SUCCESS(status)) NtClose(host);
    else NtTerminateProcess((HANDLE)-1, status);
}
