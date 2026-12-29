__declspec(dllimport) HMODULE LoadLibraryExW(const WCHAR *, HANDLE, DWORD);
__declspec(dllimport) BOOL FreeLibrary(HMODULE);
__declspec(dllimport) BOOL EnumResourceNamesW(HMODULE, const WCHAR *,
    BOOL (*)(HMODULE, const WCHAR *, WCHAR *, LONG_PTR), LONG_PTR);
__declspec(dllimport) HANDLE LoadImageW(HINSTANCE, const WCHAR *, UINT, int, int, UINT);
__declspec(dllimport) BOOL DestroyIcon(HICON);

typedef struct {
    int index;
    UINT seen, copied, capacity, large_size, small_size;
    HICON *large, *small;
    WORD resource_id;
} ICON_REQUEST;

static BOOL extract_group(HMODULE module, const WCHAR *type, WCHAR *name, LONG_PTR context)
{
    (void)type;
    ICON_REQUEST *r = (ICON_REQUEST *)context;
    UINT current = r->seen++;
    if (!r->large && !r->small) return TRUE;
    if (r->index < 0) {
        if ((UINT_PTR)name != 0u - (UINT)r->index) return TRUE;
    } else if (current < (UINT)r->index) return TRUE;
    HICON large = NULL, small = NULL;
    if (r->large) large = LoadImageW(module, name, 1, r->large_size, r->large_size, 0);
    if (r->small) small = LoadImageW(module, name, 1, r->small_size, r->small_size, 0);
    if ((r->large && !large) || (r->small && !small)) {
        if (large) DestroyIcon(large);
        if (small) DestroyIcon(small);
        return FALSE;
    }
    if (r->large) r->large[r->copied] = large;
    if (r->small) r->small[r->copied] = small;
    r->resource_id = (UINT_PTR)name <= 0xffff ? (WORD)(UINT_PTR)name : 0;
    ++r->copied;
    return r->index >= 0 && r->copied < r->capacity;
}

static UINT extract_icons(const WCHAR *file, ICON_REQUEST *r)
{
    if (!file || !*file) return (UINT)-1;
    if ((r->large || r->small) && !r->capacity) return 0;
    HMODULE module = LoadLibraryExW(file, NULL, 2 | 0x20);
    if (!module) return (UINT)-1;
    EnumResourceNamesW(module, (const WCHAR *)14, extract_group, (LONG_PTR)r);
    FreeLibrary(module);
    return !r->large && !r->small ? r->seen : r->copied;
}

__declspec(dllexport) UINT ExtractIconExW(const WCHAR *file, int index, HICON *large,
                                         HICON *small, UINT count)
{
    ICON_REQUEST request = {index, 0, 0, count, 32, 16, large, small};
    return extract_icons(file, &request);
}

__declspec(dllimport) HRESULT AssocQueryStringW(DWORD, UINT, const WCHAR *,
    const WCHAR *, WCHAR *, DWORD *);

__declspec(dllexport) HICON ExtractAssociatedIconExW(HINSTANCE instance,
    WCHAR *path, WORD *index, WORD *resource_id)
{
    (void)instance;
    if (!path || !*path || !index) { SetLastError(87); return NULL; }
    WCHAR file[MAX_PATH];
    DWORD length = GetFullPathNameW(path, MAX_PATH, file, NULL);
    if (!length || length >= MAX_PATH) return NULL;
    HICON icon = NULL;
    ICON_REQUEST request = {*index, 0, 0, 1, 32, 16, &icon, NULL};
    if (extract_icons(file, &request) != 1) {
        const WCHAR *extension = NULL;
        for (const WCHAR *p = file; *p; ++p) {
            if (*p == '\\' || *p == '/') extension = NULL;
            else if (*p == '.') extension = p;
        }
        WCHAR associated[MAX_PATH];
        DWORD capacity = MAX_PATH;
        if (!extension || !extension[1] ||
            AssocQueryStringW(0x40 /* ASSOCF_VERIFY */, 2 /* ASSOCSTR_EXECUTABLE */,
                              extension, NULL, associated, &capacity) != S_OK ||
            CompareStringOrdinal(associated, -1, file, -1, TRUE) == 2) return NULL;
        request.seen = 0;
        request.index = 0;
        if (extract_icons(associated, &request) != 1) return NULL;
        copy_path(file, associated);
    }
    copy_path(path, file);
    *index = (WORD)request.index;
    if (resource_id) *resource_id = request.resource_id;
    return icon;
}

__declspec(dllexport) HICON ExtractAssociatedIconW(HINSTANCE instance, WCHAR *path, WORD *index)
{
    return ExtractAssociatedIconExW(instance, path, index, NULL);
}

HRESULT SHDefExtractIconW(const WCHAR *file, int index, UINT flags, HICON *large,
                          HICON *small, UINT sizes)
{
    if (!large && !small) return (HRESULT)0x80070057u;
    if (large) *large = NULL;
    if (small) *small = NULL;
    if (flags) return SHELL_E_NOTIMPL;
    UINT big = sizes & 0xffff, little = sizes >> 16;
    ICON_REQUEST request = {index, 0, 0, 1, big ? big : 32, little ? little : 16, large, small};
    UINT result = extract_icons(file, &request);
    return result == 1 ? S_OK : result == 0 ? 1 : E_FAIL;
}

__declspec(dllimport) BOOL ImageList_SetOverlayImage(HANDLE, int, int);
__declspec(dllimport) BOOL ImageList_Remove(HANDLE, int);

/* System overlay slots 1..3 represent shared items, links and slow files.
 * Draw the badges on the native grid of each list. */
static int add_badge(HANDLE list, int size, int slot)
{
    struct {
        DWORD header;
        LONG width, height;
        WORD planes, bits;
        DWORD compression, bytes;
        LONG x, y;
        DWORD used, important;
    } info = {40, size, -size, 1, 32};
    void *bits;
    HBITMAP image = CreateDIBSection(NULL, &info, 0, &bits, NULL, 0);
    if (!image) return -1;
    DWORD key = GetSysColor(5);
    key = ((key & 255) << 16) | (key & 0xff00) | ((key >> 16) & 255);
    DWORD *pixels = bits;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            int u = x * 16 / size, v = y * 16 / size - 8;
            DWORD color = key;
            if (u < 8 && v >= 0) {
                BOOL ink;
                if (slot == 1)
                    ink = (v == 3 && u >= 1 && u <= 6) ||
                          ((v == 4 || v == 5) && (u == 1 || u == 6)) ||
                          (u == 3 && v >= 1 && v <= 3);
                else if (slot == 2)
                    ink = (u + v == 7 && u >= 1 && u <= 6) ||
                          (u == 6 && v >= 1 && v <= 5) || (v == 1 && u >= 2 && u <= 6);
                else
                    ink = ((v == 1 || v == 6) && u >= 1 && u <= 6) ||
                          (u == v || u + v == 7);
                color = ink ? 0x134c95 : 0xe7f1fc;
            }
            pixels[y * size + x] = color;
        }
    }
    int index = ImageList_Add(list, image, NULL);
    DeleteObject(image);
    return index;
}

/* Keep indices in the large and small lists in sync with overlay insertion. */
static BYTE image_cache_lock;
static BOOL desktop_read_link(const WCHAR *, WCHAR *, WCHAR *, int *);
static int cache_file_icon(const WCHAR *path, int index)
{
    static struct { WCHAR path[MAX_PATH]; int resource, image; } cache[62];
    static unsigned count;
    WCHAR full[MAX_PATH], target[MAX_PATH];
    DWORD length = GetFullPathNameW(path,MAX_PATH,full,NULL);
    if (!length || length>=MAX_PATH) return -1;
    if (length>4 && CompareStringOrdinal(full+length-4,-1,L".lnk",-1,TRUE)==2) {
        WCHAR location[MAX_PATH];
        location[0] = 0;
        int resource = 0;
        if (desktop_read_link(full,target,location,&resource)) {
            copy_path(full,location[0] ? location : target);
            if (location[0]) index = resource;
            else {
                DWORD attrs = GetFileAttributesW(full);
                if (attrs != (DWORD)-1 && (attrs & 0x10)) return 1;
            }
        }
    }
    HICON icons[2] = {NULL,NULL};
    int image = index ? -1 : 0;
    for (;;) {
        while (__atomic_test_and_set(&image_cache_lock,__ATOMIC_ACQUIRE)) __builtin_ia32_pause();
        for (unsigned i=0; i<count; ++i) {
            if (index==cache[i].resource &&
                CompareStringOrdinal(full,-1,cache[i].path,-1,TRUE)==2) {
                image = cache[i].image;
                goto done;
            }
        }
        if (count==62) break;
        if (!icons[0]) {
            __atomic_clear(&image_cache_lock,__ATOMIC_RELEASE);
            if (ExtractIconExW(full,index,&icons[0],&icons[1],1)!=1 || !icons[0])
                return image;
            continue; /* Check for another insertion while extracting. */
        }
        int large = ImageList_ReplaceIcon(shell_icon_lists[0],-1,icons[0]);
        if (large<0) break;
        int small = ImageList_ReplaceIcon(shell_icon_lists[1],-1,icons[1]);
        if (small!=large) {
            ImageList_Remove(shell_icon_lists[0],large);
            if (small>=0) ImageList_Remove(shell_icon_lists[1],small);
            break;
        }
        copy_path(cache[count].path,full);
        cache[count].resource=index;
        cache[count++].image=image=large;
        break;
    }
done:
    __atomic_clear(&image_cache_lock,__ATOMIC_RELEASE);
    for (int i=0; i<2; ++i) if (icons[i]) DestroyIcon(icons[i]);
    return image;
}

__declspec(dllexport) int SHGetIconOverlayIndexW(const WCHAR *file, int icon)
{
    static struct { WCHAR path[MAX_PATH]; int icon; BOOL active; } slots[15];

    WCHAR path[MAX_PATH];
    int slot = 0;
    if (file) {
        DWORD length = GetFullPathNameW(file, MAX_PATH, path, NULL);
        if (!*file || !length || length >= MAX_PATH) return -1;
    } else {
        if (icon < 0x0ffffffd || icon > 0x0fffffff) return -1;
        slot = 0x10000000 - icon;
    }
    if (!FileIconInit(TRUE)) return -1;
    HICON icons[2] = {NULL, NULL};
    int result = -1;
    if (file && ExtractIconExW(path, icon, &icons[0], &icons[1], 1) != 1) return -1;
    while (__atomic_test_and_set(&image_cache_lock, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    if (file) {
        for (int i = 3; i < 15; ++i) {
            if (!slots[i].active || (slots[i].icon == icon &&
                CompareStringOrdinal(path, -1, slots[i].path, -1, TRUE) == 2)) {
                slot = i + 1;
                break;
            }
        }
        if (!slot) goto done;
    }
    if (!slots[slot - 1].active) {
        int added[2] = {-1, -1};
        for (int i = 0; i < 2; ++i) {
            HANDLE list = shell_icon_lists[i];
            added[i] = file ? ImageList_ReplaceIcon(list, -1, icons[i])
                            : add_badge(list, i ? 16 : 32, slot);
            if (added[i] < 0 || !ImageList_SetOverlayImage(list, added[i], slot)) {
                for (int j = 0; j <= i; ++j)
                    if (added[j] >= 0) ImageList_Remove(shell_icon_lists[j], added[j]);
                goto done;
            }
        }
        if (file) copy_path(slots[slot - 1].path, path);
        slots[slot - 1].icon = icon;
        slots[slot - 1].active = TRUE;
    }
    result = slot;
done:
    __atomic_clear(&image_cache_lock, __ATOMIC_RELEASE);
    for (int i = 0; i < 2; ++i) if (icons[i]) DestroyIcon(icons[i]);
    return result;
}
