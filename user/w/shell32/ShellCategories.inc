/* Reference: Wine dlls/ole32/comcat.c, COMCAT_IsClassOfCategories and
 * CLSIDEnumGUID_Next. The two category sets have opposite subset tests.
 * Keep independent enumeration cursors and count only matches in Skip. */
__declspec(dllimport) LONG RegEnumKeyExW(HANDLE, DWORD, WCHAR *, DWORD *,
    DWORD *, WCHAR *, DWORD *, void *);

typedef struct CATEGORY_ENUM CATEGORY_ENUM;
typedef struct {
    HRESULT (*query)(CATEGORY_ENUM *, const SHELL_GUID *, void **);
    DWORD (*add)(CATEGORY_ENUM *);
    DWORD (*release)(CATEGORY_ENUM *);
    HRESULT (*next)(CATEGORY_ENUM *, DWORD, SHELL_GUID *, DWORD *);
    HRESULT (*skip)(CATEGORY_ENUM *, DWORD);
    HRESULT (*reset)(CATEGORY_ENUM *);
    HRESULT (*clone)(CATEGORY_ENUM *, CATEGORY_ENUM **);
} CATEGORY_METHODS;

struct CATEGORY_ENUM {
    const CATEGORY_METHODS *methods;
    HANDLE classes;
    DWORD refs, index, implemented, required;
    SHELL_GUID categories[];
};

static DWORD category_add(CATEGORY_ENUM *e)
{ return __atomic_add_fetch(&e->refs, 1, __ATOMIC_RELAXED); }

static DWORD category_release(CATEGORY_ENUM *e)
{
    DWORD refs = __atomic_sub_fetch(&e->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs) {
        if (e->classes) RegCloseKey(e->classes);
        CoTaskMemFree(e);
    }
    return refs;
}

static HRESULT category_query(CATEGORY_ENUM *e, const SHELL_GUID *iid, void **out)
{
    static const SHELL_GUID enum_guid = {0x2e000,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!equal_guid(iid, &enum_guid) && !equal_guid(iid, &iid_unknown))
        return SHELL_E_NOINTERFACE;
    category_add(e);
    *out = e;
    return S_OK;
}

static HRESULT next_registry_guid(HANDLE key, DWORD *index, WCHAR *name, SHELL_GUID *id)
{
    for (;;) {
        DWORD chars = 39;
        LONG status = RegEnumKeyExW(key, *index, name, &chars, NULL, NULL, NULL, NULL);
        if (status == 259) return 1;
        if (status && status != 234) return (HRESULT)(0x80070000u | (status & 0xffff));
        ++*index;
        if (status || chars != 38 || name[0] != '{' || name[37] != '}' ||
            name[9] != '-' || name[14] != '-' || name[19] != '-' || name[24] != '-') continue;
        if (CLSIDFromString(name, id) == S_OK) return S_OK;
    }
}

static HRESULT category_match(CATEGORY_ENUM *e, HANDLE cls)
{
    HANDLE group;
    if (e->implemented) {
        if (RegOpenKeyExW(cls, L"Implemented Categories", 0, 0x20019, &group)) return 1;
        for (DWORD i = 0; i < e->implemented; ++i) {
            WCHAR name[39];
            HANDLE category;
            if (!StringFromGUID2(&e->categories[i], name, 39) ||
                RegOpenKeyExW(group, name, 0, 0x20019, &category)) {
                RegCloseKey(group);
                return 1;
            }
            RegCloseKey(category);
        }
        RegCloseKey(group);
    }
    LONG status = RegOpenKeyExW(cls, L"Required Categories", 0, 0x20019, &group);
    if (status) return status == 2 || status == 3 ? S_OK : 1;
    DWORD index = 0;
    HRESULT result = S_OK;
    for (;;) {
        WCHAR name[39];
        SHELL_GUID id;
        HRESULT hr = next_registry_guid(group, &index, name, &id);
        if (hr != S_OK) { if (hr < 0) result = hr; break; }
        DWORD i = 0;
        while (i < e->required && !equal_guid(&id, &e->categories[e->implemented + i])) ++i;
        if (i == e->required) { result = 1; break; }
    }
    RegCloseKey(group);
    return result;
}

static HRESULT category_read(CATEGORY_ENUM *e, DWORD count, SHELL_GUID *out, DWORD *fetched)
{
    DWORD done = 0;
    HRESULT hr = S_OK;
    while (done < count && e->classes) {
        WCHAR name[39];
        SHELL_GUID id;
        hr = next_registry_guid(e->classes, &e->index, name, &id);
        if (hr != S_OK) break;
        HANDLE cls;
        if (RegOpenKeyExW(e->classes, name, 0, 0x20019, &cls)) continue;
        hr = category_match(e, cls);
        RegCloseKey(cls);
        if (hr < 0) break;
        if (hr != S_OK) continue;
        if (out) out[done] = id;
        ++done;
    }
    if (fetched) *fetched = done;
    return hr < 0 ? hr : done == count ? S_OK : 1;
}

static HRESULT category_next(CATEGORY_ENUM *e, DWORD count, SHELL_GUID *out, DWORD *fetched)
{
    if (!out || (!fetched && count != 1)) return SHELL_E_POINTER;
    return category_read(e, count, out, fetched);
}

static HRESULT category_skip(CATEGORY_ENUM *e, DWORD count)
{ return category_read(e, count, NULL, NULL); }

static HRESULT category_reset(CATEGORY_ENUM *e)
{ e->index = 0; return S_OK; }

static HRESULT category_clone(CATEGORY_ENUM *, CATEGORY_ENUM **);

HRESULT SHEnumClassesOfCategories(DWORD implemented, const SHELL_GUID *impl,
    DWORD required, const SHELL_GUID *req, CATEGORY_ENUM **out)
{
    static const CATEGORY_METHODS methods = {category_query, category_add, category_release,
        category_next, category_skip, category_reset, category_clone};
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (implemented == (DWORD)-1) implemented = 0;
    if (required == (DWORD)-1) required = 0;
    if ((implemented && !impl) || (required && !req)) return SHELL_E_POINTER;
    UINT_PTR count = (UINT_PTR)implemented + required;
    if (count > (0xffffffffu - sizeof(CATEGORY_ENUM)) / sizeof(SHELL_GUID))
        return (HRESULT)0x8007000eu;
    CATEGORY_ENUM *e = CoTaskMemAlloc(sizeof(*e) + count * sizeof(SHELL_GUID));
    if (!e) return (HRESULT)0x8007000eu;
    e->methods = &methods;
    e->refs = 1;
    e->index = 0;
    e->implemented = implemented;
    e->required = required;
    for (DWORD i = 0; i < implemented; ++i) e->categories[i] = impl[i];
    for (DWORD i = 0; i < required; ++i) e->categories[implemented + i] = req[i];
    LONG status = RegOpenKeyExW((HANDLE)(UINT_PTR)0x80000000u, L"CLSID", 0, 0x20019, &e->classes);
    if (status && status != 2 && status != 3) {
        CoTaskMemFree(e);
        return (HRESULT)(0x80070000u | (status & 0xffff));
    }
    if (status) e->classes = NULL;
    *out = e;
    return S_OK;
}

static HRESULT category_clone(CATEGORY_ENUM *e, CATEGORY_ENUM **out)
{
    HRESULT hr = SHEnumClassesOfCategories(e->implemented, e->categories,
        e->required, e->categories + e->implemented, out);
    if (hr == S_OK) (*out)->index = e->index;
    return hr;
}

HRESULT SHExtCoCreateInstance(const SHELL_GUID *clsid, void *outer, DWORD context,
    DWORD flags, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!clsid || !iid) return (HRESULT)0x80070057u;
    if (flags & ~3u) return SHELL_E_NOTIMPL;
    WCHAR name[39];
    if (!StringFromGUID2(clsid, name, 39)) return E_FAIL;
    for (UINT root = 1; root <= 2; ++root) {
        HANDLE key;
        if (RegOpenKeyExW((HANDLE)(UINT_PTR)(0x80000000u + root),
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked",
            0, 1, &key)) continue;
        DWORD bytes = 0;
        LONG status = RegQueryValueExW(key, name, NULL, NULL, NULL, &bytes);
        RegCloseKey(key);
        if (!status || status == 234) return (HRESULT)0x80070005u;
    }
    return CoCreateInstance(clsid, outer, context, iid, out);
}

/* Explorer's per-user Component Categories cache. The v1 Implementing
 * value layout is also documented in ReactOS CSHEnumClassesOfCategories.cpp.
 * Build each complete list from the registry before replacing its value. */
typedef struct {
    DWORD size, version;
    WORD utc[8];
    DWORD count;
    SHELL_GUID classes[];
} CATEGORY_CACHE;
_Static_assert(sizeof(CATEGORY_CACHE) == 28, "Component category cache header");

__declspec(dllimport) void GetSystemTime(WORD *);
__declspec(dllimport) void *CoTaskMemRealloc(void *, UINT_PTR);

static HRESULT write_category(const SHELL_GUID *category)
{
    static const WCHAR prefix[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Discardable\\PostSetup\\Component Categories\\";
    WCHAR path[MAX_PATH];
    copy_path(path, prefix);
    WCHAR *name = path + sizeof(prefix) / sizeof(*prefix) - 1;
    if (!StringFromGUID2(category, name, 39)) return E_FAIL;
    copy_path(name + 38, L"\\Enum");
    CATEGORY_ENUM *e;
    HRESULT hr = SHEnumClassesOfCategories(1, category, 0, NULL, &e);
    if (hr < 0) return hr;
    DWORD capacity = 8, count = 0;
    CATEGORY_CACHE *cache = CoTaskMemAlloc(sizeof(*cache) + capacity * sizeof(SHELL_GUID));
    if (!cache) { category_release(e); return (HRESULT)0x8007000eu; }
    for (;;) {
        SHELL_GUID id;
        hr = category_next(e, 1, &id, NULL);
        if (hr != S_OK) break;
        if (count == capacity) {
            if (capacity > (0xffffffffu - sizeof(*cache)) / (2 * sizeof(id))) {
                hr = (HRESULT)0x8007000eu;
                break;
            }
            capacity *= 2;
            void *larger = CoTaskMemRealloc(cache, sizeof(*cache) + capacity * sizeof(id));
            if (!larger) { hr = (HRESULT)0x8007000eu; break; }
            cache = larger;
        }
        cache->classes[count++] = id;
    }
    category_release(e);
    if (hr == 1) {
        cache->size = sizeof(*cache);
        cache->version = 1;
        GetSystemTime(cache->utc);
        cache->count = count;
        HANDLE key;
        LONG status = RegCreateKeyExW((HANDLE)(UINT_PTR)0x80000001u, path, 0, NULL,
                                      0, 2, NULL, &key, NULL);
        if (!status) {
            status = RegSetValueExW(key, L"Implementing", 0, 3, (const BYTE *)cache,
                                     sizeof(*cache) + count * sizeof(SHELL_GUID));
            RegCloseKey(key);
        }
        hr = status ? (HRESULT)(0x80070000u | (status & 0xffff)) : S_OK;
    }
    CoTaskMemFree(cache);
    return hr;
}

HRESULT SHWriteClassesOfCategories(DWORD implemented, const SHELL_GUID *impl,
    DWORD required, const SHELL_GUID *req, DWORD flags, DWORD count, const SHELL_GUID *ids)
{
    if (!impl || !implemented || (required && !req) || (count && !ids))
        return (HRESULT)0x80070057u;
    /* ExplorerFrame requests a refresh from the registered classes. */
    if (required || flags != 1 || count) return SHELL_E_NOTIMPL;
    for (DWORD i = 0; i < implemented; ++i) {
        HRESULT hr = write_category(impl + i);
        if (hr < 0) return hr;
    }
    return S_OK;
}
