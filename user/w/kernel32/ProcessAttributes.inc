/* Windows 7 extended startup attributes are caller-owned, including the
 * storage referenced by each entry. */
typedef struct { SIZE_T key; void *data; SIZE_T bytes; } START_ATTRIBUTE;
typedef struct {
    DWORD capacity, used;
    DWORD extended_flags, reserved;
    START_ATTRIBUTE items[];
} START_ATTRIBUTES;

__declspec(dllexport) BOOL InitializeProcThreadAttributeList(START_ATTRIBUTES *list,
    DWORD capacity, DWORD flags, SIZE_T *bytes)
{
    if (!bytes || flags || capacity > 0xffff) { SetLastError(87); return 0; }
    SIZE_T needed = sizeof(*list) + capacity * sizeof(START_ATTRIBUTE);
    SIZE_T supplied = list ? *bytes : 0;
    *bytes = needed;
    if (!list || supplied < needed) { SetLastError(122); return 0; }
    list->capacity = capacity;
    list->used = 0;
    list->extended_flags = 0;
    return 1;
}

__declspec(dllexport) BOOL UpdateProcThreadAttribute(START_ATTRIBUTES *list,
    DWORD flags, SIZE_T key, void *data, SIZE_T size, void *previous, SIZE_T *returned)
{
    /* PROC_THREAD_ATTRIBUTE_EXTENDED_FLAGS is additive. Its value, unlike
     * an input pointer for a handle list, is owned by the attribute list. */
    if (key == 0x60001) {
        if (!list || !data || returned || flags > 1) { SetLastError(87); return 0; }
        if (size != sizeof(DWORD)) { SetLastError(24); return 0; }
        DWORD bits = *(DWORD *)data;
        if (bits & ~3u) { SetLastError(87); return 0; }
        DWORD i = 0;
        while (i < list->used && list->items[i].key != key) ++i;
        if (i == list->used) {
            if (i >= list->capacity) { SetLastError(87); return 0; }
            list->items[list->used++] = (START_ATTRIBUTE){key, &list->extended_flags, size};
        }
        if (previous) *(DWORD *)previous = list->extended_flags;
        list->extended_flags = flags ? bits : list->extended_flags | bits;
        return 1;
    }
    if (!list || !data || previous || returned || flags || list->used >= list->capacity) {
        SetLastError(87); return 0;
    }
    SIZE_T expected;
    switch (key) {
    case 0x20000: expected = sizeof(HANDLE); break; /* parent */
    case 0x20002: expected = size && !(size % sizeof(HANDLE)) ? size : 0; break;
    case 0x30003: expected = 16; break; /* group affinity */
    case 0x20004: expected = 2; break;  /* preferred NUMA node */
    case 0x30005: expected = 4; break;  /* ideal processor */
    case 0x20007: expected = size == 4 ? 4 : 8; break;
    default: SetLastError(50); return 0;
    }
    if (!expected || expected != size) { SetLastError(24); return 0; }
    for (DWORD i=0; i<list->used; ++i)
        if (list->items[i].key == key) { SetLastError(87); return 0; }
    list->items[list->used++] = (START_ATTRIBUTE){key, data, size};
    return 1;
}

__declspec(dllexport) void DeleteProcThreadAttributeList(START_ATTRIBUTES *list)
{
    if (list) list->used = list->capacity = 0;
}

typedef struct { DWORD_PTR mask; WORD group, reserved[3]; } K32_GROUP_AFFINITY;
__declspec(dllexport) BOOL GetNumaNodeProcessorMaskEx(WORD node, K32_GROUP_AFFINITY *out)
{
    if (!out || node) { SetLastError(87); return 0; }
    SYSTEM_INFO_K info;
    GetSystemInfo(&info);
    *out = (K32_GROUP_AFFINITY){.mask = info.dwActiveProcessorMask};
    return 1;
}

extern DWORD GetThreadId(HANDLE);
__declspec(dllexport) BOOL GetThreadGroupAffinity(HANDLE thread, K32_GROUP_AFFINITY *out)
{
    if (!GetThreadId(thread)) return 0;
    return GetNumaNodeProcessorMaskEx(0, out);
}

__declspec(dllexport) BOOL SetLocalTime(const SYSTEMTIME *time)
{
    FILETIME local, utc;
    SYSTEMTIME result;
    if (!time || !SystemTimeToFileTime(time, &local) ||
        !LocalFileTimeToFileTime(&local, &utc) || !FileTimeToSystemTime(&utc, &result)) {
        SetLastError(87); return 0;
    }
    return SetSystemTime(&result);
}
