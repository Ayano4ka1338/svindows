typedef unsigned short WCHAR;
typedef unsigned long DWORD;
typedef struct { unsigned short length, capacity; const WCHAR *data; } UNICODE_NAME;
__declspec(dllimport) long NtQueryLicenseValue(const UNICODE_NAME *, DWORD *, void *, DWORD, DWORD *);
__declspec(dllexport) long SLGetWindowsInformationDWORD(const WCHAR *name, DWORD *out)
{
    if (!out || !name || !*name) return (long)0x80070057u;
    unsigned n = 0;
    while (name[n]) if (++n > 32766) return (long)0x80070057u;
    UNICODE_NAME key = {n * 2, n * 2 + 2, name};
    DWORD type, value, bytes;
    long status = NtQueryLicenseValue(&key, &type, &value, sizeof(value), &bytes);
    if (status == (long)0xc0000034u) return (long)0xc004f012u;
    if (status < 0) return status | 0x10000000;
    if (type != 4 || bytes != sizeof(value)) return (long)0x8007000du;
    *out = value;
    return 0;
}
