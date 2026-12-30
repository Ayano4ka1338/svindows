/* VS_VERSION_INFO nodes have byte lengths, UTF-16 keys and DWORD-aligned
 * values. wValueLength counts WCHARs for text, bytes for binary values. */
static DWORD version_data(const WCHAR *name, void *buffer, DWORD capacity)
{
    if (!name || !*name) { SetLastError(87); return 0; }
    HANDLE image = LoadLibraryExW(name,0,2);
    if (!image) return 0;
    HANDLE info = FindResourceW(image,(const WCHAR *)1,(const WCHAR *)16);
    const WORD *data = LoadResource(image,info);
    DWORD size = SizeofResource(image,info);
    if (!data || size < 8 || data[0] < 8 || data[0] > size) {
        size = 0;
        SetLastError(1813);
    } else if (buffer) {
        if (capacity < size) { SetLastError(122); size = 0; }
        else memcpy(buffer,data,size);
    }
    FreeLibrary(image);
    return size;
}

__declspec(dllexport) DWORD GetFileVersionInfoSizeExW(DWORD flags, const WCHAR *name, DWORD *handle)
{
    (void)flags;
    if (handle) *handle = 0;
    return version_data(name,0,0);
}

__declspec(dllexport) DWORD GetFileVersionInfoSizeW(const WCHAR *name, DWORD *handle)
{
    return GetFileVersionInfoSizeExW(1,name,handle);
}

__declspec(dllexport) BOOL GetFileVersionInfoExW(DWORD flags, const WCHAR *name,
                                                 DWORD handle, DWORD length, void *data)
{
    (void)flags; (void)handle;
    if (!data) { SetLastError(87); return 0; }
    return version_data(name,data,length) != 0;
}

__declspec(dllexport) BOOL GetFileVersionInfoW(const WCHAR *name, DWORD handle,
                                               DWORD length, void *data)
{
    return GetFileVersionInfoExW(1,name,handle,length,data);
}

static WCHAR version_fold(WCHAR ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
}

__declspec(dllexport) BOOL VerQueryValueW(const void *block, const WCHAR *path,
                                          void **value, unsigned *length)
{
    if (!block || !path || !value || !length) return 0;
    *value = 0;
    *length = 0;
    const WORD *node = block;
    unsigned limit = node[0];
    for (;;) {
        if (limit < 8 || node[0] > limit || node[0] < 8) return 0;
        unsigned i = 3;
        while (i < node[0]/2 && node[i]) ++i;
        if (i == node[0]/2) return 0;
        unsigned offset = (2*i + 5) & ~3u;
        unsigned bytes = node[1] * (node[2] == 1 ? 2u : 1u);
        if (offset + bytes > node[0]) return 0;
        while (*path == '\\') ++path;
        if (!*path) {
            *value = (BYTE *)node + offset;
            *length = node[1];
            return 1;
        }
        const WCHAR *key = path;
        while (*path && *path != '\\') ++path;
        unsigned count = path - key;
        offset = (offset + bytes + 3) & ~3u;
        for (;;) {
            if (offset + 8 > node[0]) return 0;
            const WORD *child = node + offset/2;
            if (child[0] < 8 || child[0] > node[0] - offset) return 0;
            if (count <= child[0]/2 - 4u) {
                unsigned k = 0;
                while (k < count && version_fold(child[3+k]) == version_fold(key[k])) ++k;
                if (k == count && !child[3+k]) {
                    limit = node[0] - offset;
                    node = child;
                    break;
                }
            }
            offset += (child[0] + 3u) & ~3u;
        }
    }
}
