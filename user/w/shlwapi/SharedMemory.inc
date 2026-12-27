/* SHLWAPI sections start with the byte count; callers see only the payload. */
enum {
    ShellSectionWrite = 0x0002,
    ShellSectionRead = 0x0004,
    ShellProcessDupHandle = 0x0040,
    ShellDuplicateCloseSource = 0x0001,
    ShellDuplicateSameAccess = 0x0002
};

#define SHELL_CURRENT_PROCESS ((void *)~0ull)

__declspec(dllimport) unsigned long GetCurrentProcessId(void);
__declspec(dllimport) void *OpenProcess(unsigned long, int, unsigned long);
__declspec(dllimport) int DuplicateHandle(void *, void *, void *, void **,
    unsigned long, int, unsigned long);
__declspec(dllimport) long NtClose(void *);
__declspec(dllimport) long NtCreateSection(void **, unsigned long, void *,
    const long long *, unsigned long, unsigned long, void *);
__declspec(dllimport) long NtMapViewOfSection(void *, void *, void **,
    unsigned long long, unsigned long long, const long long *, unsigned long long *,
    unsigned long, unsigned long, unsigned long);
__declspec(dllimport) long NtUnmapViewOfSection(void *, const void *);
__declspec(dllimport) unsigned long RtlNtStatusToDosError(long);

void *SHMapHandle(void *handle, unsigned long source_pid, unsigned long target_pid,
    unsigned long access, unsigned long options)
{
    if (!handle) {
        SetLastError(6); /* ERROR_INVALID_HANDLE */
        return 0;
    }
    unsigned long current = GetCurrentProcessId();
    void *source = source_pid == current ? SHELL_CURRENT_PROCESS :
        OpenProcess(ShellProcessDupHandle, 0, source_pid);
    if (!source) return 0;
    void *target = target_pid == current ? SHELL_CURRENT_PROCESS :
        OpenProcess(ShellProcessDupHandle, 0, target_pid);
    void *copy = 0;
    if (target) {
        if (!DuplicateHandle(source, handle, target, &copy, access, 0, options))
            copy = 0;
        if (target != SHELL_CURRENT_PROCESS) NtClose(target);
    }
    if (source != SHELL_CURRENT_PROCESS) NtClose(source);
    return copy;
}

static void *shell_map_section(void *section, int writable, unsigned long long *size)
{
    void *base = 0;
    *size = 0;
    long status = NtMapViewOfSection(section, SHELL_CURRENT_PROCESS, &base,
        0, 0, 0, size, 2 /* ViewUnmap */, 0,
        writable ? 0x04 /* PAGE_READWRITE */ : 0x02 /* PAGE_READONLY */);
    if (status < 0) {
        SetLastError(RtlNtStatusToDosError(status));
        return 0;
    }
    return base;
}

void *SHAllocShared(const void *data, unsigned long bytes, unsigned long owner_pid)
{
    long long section_size = (long long)bytes + sizeof(unsigned long);
    void *section = 0;
    long status = NtCreateSection(&section, ShellSectionRead | ShellSectionWrite,
        0, &section_size, 0x04 /* PAGE_READWRITE */, 0x08000000 /* SEC_COMMIT */, 0);
    if (status < 0) {
        SetLastError(RtlNtStatusToDosError(status));
        return 0;
    }

    unsigned long long view_size;
    unsigned long *header = shell_map_section(section, 1, &view_size);
    void *shared = 0;
    if (header) {
        *header = bytes;
        if (data) {
            unsigned char *payload = (unsigned char *)(header + 1);
            const unsigned char *source = data;
            for (unsigned long i = 0; i < bytes; ++i) payload[i] = source[i];
        }
        status = NtUnmapViewOfSection(SHELL_CURRENT_PROCESS, header);
        if (status >= 0)
            shared = SHMapHandle(section, GetCurrentProcessId(), owner_pid, 0,
                                 ShellDuplicateSameAccess);
        else SetLastError(RtlNtStatusToDosError(status));
    }
    NtClose(section);
    return shared;
}

void *SHLockSharedEx(void *shared, unsigned long owner_pid, int writable)
{
    unsigned long access = ShellSectionRead | (writable ? ShellSectionWrite : 0);
    void *local = SHMapHandle(shared, owner_pid, GetCurrentProcessId(), access, 0);
    if (!local) return 0;

    unsigned long long size;
    const unsigned long *header = shell_map_section(local, writable, &size);
    NtClose(local);
    if (!header) return 0;
    if (size < sizeof(*header) || *header > size - sizeof(*header)) {
        NtUnmapViewOfSection(SHELL_CURRENT_PROCESS, header);
        SetLastError(13); /* ERROR_INVALID_DATA */
        return 0;
    }
    return (void *)(header + 1);
}

void *SHLockShared(void *shared, unsigned long owner_pid)
{
    return SHLockSharedEx(shared, owner_pid, 1);
}

int SHUnlockShared(void *data)
{
    unsigned long long address = (unsigned long long)data;
    if (address < sizeof(unsigned long) || (address & 0xffff) != sizeof(unsigned long)) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return 0;
    }
    long status = NtUnmapViewOfSection(SHELL_CURRENT_PROCESS,
        (const void *)(address - sizeof(unsigned long)));
    if (status < 0) SetLastError(RtlNtStatusToDosError(status));
    return status >= 0;
}

int SHFreeShared(void *shared, unsigned long owner_pid)
{
    if (!shared) return 1;
    unsigned long current = GetCurrentProcessId();
    void *local = owner_pid == current ? shared :
        SHMapHandle(shared, owner_pid, current, 0,
                    ShellDuplicateSameAccess | ShellDuplicateCloseSource);
    if (!local) return 0;
    long status = NtClose(local);
    if (status < 0) SetLastError(RtlNtStatusToDosError(status));
    return status >= 0;
}
