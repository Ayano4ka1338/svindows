/* The boot FAT image is the sole mounted DOS volume, C:. No directory mount
 * points or volume GUID aliases are currently installed by the I/O manager. */
__declspec(dllexport) UINT GetDriveTypeW(const WCHAR *root)
{
    if (!root || (root[0]=='\\' && !root[1])) return 3; /* DRIVE_FIXED */
    if ((root[0]=='C' || root[0]=='c') && root[1]==':' &&
        root[2]=='\\' && !root[3]) return 3;
    return 1; /* DRIVE_NO_ROOT_DIR */
}
__declspec(dllexport) HANDLE FindFirstVolumeMountPointW(const WCHAR *root,
    WCHAR *name, DWORD capacity)
{
    if (!root || !name || !capacity) SetLastError(87);
    else if (GetDriveTypeW(root)!=3) SetLastError(3);
    else { name[0]=0; SetLastError(18); } /* ERROR_NO_MORE_FILES */
    return (HANDLE)(ULONGLONG)-1;
}
__declspec(dllexport) BOOL FindNextVolumeMountPointW(HANDLE enumeration,
    WCHAR *name, DWORD capacity)
{
    (void)enumeration; (void)name; (void)capacity;
    SetLastError(6); /* No successful enumeration handle can have been issued. */
    return 0;
}
__declspec(dllexport) BOOL FindVolumeMountPointClose(HANDLE enumeration)
{ (void)enumeration; SetLastError(6); return 0; }
__declspec(dllexport) BOOL GetVolumeNameForVolumeMountPointW(const WCHAR *root,
    WCHAR *volume, DWORD capacity)
{
    (void)root; (void)volume; (void)capacity;
    SetLastError(50);
    return 0;
}
__declspec(dllexport) BOOL DeleteVolumeMountPointW(const WCHAR *mount)
{
    (void)mount;
    SetLastError(4390); /* ERROR_NOT_A_REPARSE_POINT */
    return 0;
}

__declspec(dllexport) BOOL GetVolumePathNameW(const WCHAR *name, WCHAR *out, DWORD capacity)
{
    WCHAR full[260];
    if (!name || !*name || !out) { SetLastError(87); return 0; }
    DWORD n = GetFullPathNameW(name, 260, full, 0);
    if (!n || n >= 260) return 0;
    if (full[1] != ':' || (full[0] != 'C' && full[0] != 'c')) {
        SetLastError(3);
        return 0;
    }
    if (capacity < 3) { SetLastError(234); return 0; }
    out[0] = 'C'; out[1] = ':';
    if (capacity > 3) out[2] = '\\';
    out[capacity > 3 ? 3 : 2] = 0;
    return 1;
}

__declspec(dllexport) BOOL CreateSymbolicLinkW(const WCHAR *link, const WCHAR *target,
                                              DWORD flags)
{
    if (!link || !*link || !target || !*target || flags > 1) SetLastError(87);
    else SetLastError(1); /* ERROR_INVALID_FUNCTION: FAT has no reparse points. */
    return 0;
}

__declspec(dllexport) BOOL GetFileAttributesExW(const WCHAR *path, DWORD level, void *out)
{
    if (level || !path || !*path || !out) { SetLastError(87); return 0; }
    for (const WCHAR *p = path; *p; ++p)
        if (*p == '*' || *p == '?') { SetLastError(123); return 0; }
    WIN32_FIND_DATAW data = {0};
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == (DWORD)-1) return 0;
    if (path[1] == ':' && (path[2] == '\\' || path[2] == '/') && !path[3]) {
        data.dwFileAttributes = attributes;
    } else {
        HANDLE search = FindFirstFileW(path, &data);
        if (search == NT_INVALID_HANDLE) return 0;
        FindClose(search);
    }
    /* WIN32_FILE_ATTRIBUTE_DATA ends immediately before dwReserved0. */
    memcpy(out, &data, __builtin_offsetof(WIN32_FIND_DATAW, dwReserved0));
    return 1;
}
