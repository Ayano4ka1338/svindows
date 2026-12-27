/* Canonical template names and FOLDERTYPEID values from the Windows Shell
 * SDK. These are distinct from the identifiers for actual known folders. */
typedef struct { const WCHAR *name; SHELL_GUID id; } FOLDER_TEMPLATE;
static const FOLDER_TEMPLATE folder_templates[] = {
    {L"Generic", {0x5c4f28b5,0xf869,0x4e84,{0x8e,0x60,0xf1,0x1d,0xb9,0x7c,0x5c,0xc7}}},
    {L"Documents", {0x7d49d726,0x3c21,0x4f05,{0x99,0xaa,0xfd,0xc2,0xc9,0x47,0x46,0x56}}},
    {L"Pictures", {0xb3690e58,0xe961,0x423b,{0xb6,0x87,0x38,0x6e,0xbf,0xd8,0x32,0x39}}},
    {L"Music", {0x94d6ddcc,0x4a68,0x4175,{0xa3,0x74,0xbd,0x58,0x4a,0x51,0x0b,0x78}}},
    {L"Videos", {0x5fa96407,0x7e77,0x483c,{0xac,0x93,0x69,0x1d,0x05,0x85,0x0d,0xe8}}},
    {L"Contacts", {0xde2b70ec,0x9bf7,0x4a93,{0xbd,0x3d,0x24,0x3f,0x78,0x81,0xd4,0x92}}},
    {L"ControlPanelCategory", {0xde4f0660,0xfa10,0x4b8f,{0xa4,0x94,6,0x8b,0x20,0xb2,0x23,7}}}
};

HRESULT SHGetFolderTypeFromCanonicalName(const WCHAR *name, SHELL_GUID *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = (SHELL_GUID){0};
    if (!name || !*name) return (HRESULT)0x80070057u;
    for (unsigned i = 0; i < sizeof(folder_templates) / sizeof(*folder_templates); ++i) {
        if (CompareStringOrdinal(name, -1, folder_templates[i].name, -1, TRUE) != 2) continue;
        *out = folder_templates[i].id;
        return S_OK;
    }
    return (HRESULT)0x80070490u;
}

HRESULT SHKnownFolderFromCSIDL(int csidl, SHELL_GUID *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = (SHELL_GUID){0};
    int number = csidl & 0xff;
    for (unsigned i = 0; i < sizeof(known_folders) / sizeof(*known_folders); ++i) {
        if (known_folders[i].csidl != number) continue;
        *out = known_folders[i].Id;
        return S_OK;
    }
    return (HRESULT)0x80070057u;
}

HRESULT SHCompareIDsFull(DWORD flags, const FS_ITEM_ID *a, const FS_ITEM_ID *b, int *result)
{
    if (!result) return SHELL_E_POINTER;
    *result = 0;
    if (!a || !b) return (HRESULT)0x80070057u;
    if (ILIsEqual(a, b)) return S_OK;
    if (!a->Size || !b->Size) { *result = a->Size ? 1 : -1; return S_OK; }
    if (flags & 0xffff) return SHELL_E_NOTIMPL; /* non-name sort column */
    WCHAR left[MAX_PATH], right[MAX_PATH];
    if (!SHGetPathFromIDListW(a, left) || !SHGetPathFromIDListW(b, right)) return E_FAIL;
    int order = CompareStringOrdinal(left, -1, right, -1, TRUE);
    if (!order) return E_FAIL;
    *result = order - 2;
    return S_OK;
}

HRESULT SHLoadFilterFromStream(void *stream, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!stream || !iid) return (HRESULT)0x80070057u;
    /* Use the same filter provider as SHCreateFilter. No private stream
     * format should be consumed when that provider is unavailable. */
    return SHCreateFilter(NULL, NULL, NULL, 0, NULL, iid, out);
}

typedef struct shell_view shell_view;
struct shell_view {
    const struct {
        HRESULT (*query)(void *, const SHELL_GUID *, void **);
        ULONG (*addref)(void *);
        ULONG (*release)(void *);
        void *windowAndViewMethods[10]; /* GetWindow through AddPropertySheetPages */
        HRESULT (*saveViewState)(shell_view *);
    } *vt;
};

HRESULT SaveTopViewSettings(shell_view *source, BOOL *saved)
{
    static const SHELL_GUID viewId = {0x214e3,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    if (!saved) return SHELL_E_POINTER;
    *saved = FALSE;
    if (!source) return (HRESULT)0x80070057u;
    shell_view *view = NULL;
    HRESULT hr = source->vt->query(source, &viewId, (void **)&view);
    if (hr < 0) return hr;
    hr = view->vt->saveViewState(view);
    view->vt->release(view);
    *saved = hr == S_OK;
    return hr;
}

/* Windows 7 ExplorerFrame passes the folder type followed by its TopView ID.
 * A null view GUID selects the template's default view. */
typedef struct { SHELL_GUID folder, view; } TOP_VIEW_ID;
static const SHELL_GUID folder_description_iid = {0xe2ba9629,0xb18f,0x4e3a,
    {0xab,0xa5,0x42,0xd8,0x79,0xe7,0x9c,0x80}};
static const SHELL_GUID top_view_iid = {0xfe812157,0x522c,0x46cb,
    {0x8d,0x53,0x6e,0xfe,0x3d,0xce,0x2c,0x46}};

typedef struct DESCRIPTION DESCRIPTION;
struct DESCRIPTION {
    const void *methods;
    DWORD refs;
    const SHELL_GUID *iid;
    TOP_VIEW_ID id;
    HANDLE key;
    WCHAR name[MAX_PATH];
};

__declspec(dllimport) int StringFromGUID2(const SHELL_GUID *, WCHAR *, int);

static DWORD description_add(DESCRIPTION *d)
{
    return __atomic_add_fetch(&d->refs, 1, __ATOMIC_RELAXED);
}

static DWORD description_release(DESCRIPTION *d)
{
    DWORD refs = __atomic_sub_fetch(&d->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs) {
        if (d->key) RegCloseKey(d->key);
        CoTaskMemFree(d);
    }
    return refs;
}

static HRESULT description_query(DESCRIPTION *d, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!iid) return (HRESULT)0x80070057u;
    if (!equal_guid(iid, d->iid) && !equal_guid(iid, &iid_unknown))
        return SHELL_E_NOINTERFACE;
    description_add(d);
    *out = d;
    return S_OK;
}

static BOOL description_text(HANDLE key, const WCHAR *name, WCHAR *buffer)
{
    DWORD type, bytes = MAX_PATH * sizeof(WCHAR);
    return key && !RegQueryValueExW(key, name, NULL, &type, (BYTE *)buffer, &bytes)
        && type == 1 && bytes >= 2 * sizeof(WCHAR) && bytes <= MAX_PATH * sizeof(WCHAR)
        && !(bytes % sizeof(WCHAR)) && !buffer[bytes / sizeof(WCHAR) - 1] && *buffer;
}

static HRESULT description_number(DESCRIPTION *d, const WCHAR *name, DWORD fallback, DWORD *out)
{
    if (!out) return SHELL_E_POINTER;
    DWORD type, bytes = sizeof(DWORD), value;
    if (d->key && !RegQueryValueExW(d->key, name, NULL, &type, (BYTE *)&value, &bytes)
        && type == 4 && bytes == sizeof(DWORD)) *out = value;
    else *out = fallback;
    return S_OK;
}

static HRESULT description_name(DESCRIPTION *d, WCHAR **out)
{
    if (!out) return SHELL_E_POINTER;
    WINDOW_VALUE text = {31};
    text.value.text = d->name;
    return PropVariantToStringAlloc(&text, out);
}

static HRESULT description_default_view(DESCRIPTION *d, SHELL_GUID *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = (SHELL_GUID){0};
    WCHAR value[MAX_PATH];
    if (description_text(d->key, L"DefaultTopView", value))
        return CLSIDFromString(value, out);
    return S_OK;
}

static HRESULT description_icon_size(DESCRIPTION *d, DWORD *out)
{
    BOOL pictures = CompareStringOrdinal(d->name, -1, L"Pictures", -1, TRUE) == 2;
    BOOL videos = CompareStringOrdinal(d->name, -1, L"Videos", -1, TRUE) == 2;
    return description_number(d, L"IconSize", pictures || videos ? 96 : 16, out);
}

static HRESULT description_version(DESCRIPTION *d, DWORD *out)
{
    return description_number(d, L"Version", 0, out);
}

static HRESULT description_group(DESCRIPTION *d, WINDOW_KEY *key, BOOL *ascending)
{
    if (!key || !ascending) return SHELL_E_POINTER;
    *key = (WINDOW_KEY){0};
    *ascending = TRUE;
    WCHAR group[MAX_PATH];
    if (!description_text(d->key, L"GroupBy", group)) return (HRESULT)0x80070490u;
    const WCHAR *name = group;
    if (*name == '-') { *ascending = FALSE; ++name; }
    if (CompareStringOrdinal(name, -1, L"System.ItemNameDisplay", -1, TRUE) == 2) {
        *key = (WINDOW_KEY){{0xb725f130,0x47ef,0x101a,{0xa5,0xf1,2,0x60,0x8c,0x9e,0xeb,0xac}},10};
        return S_OK;
    }
    return SHELL_E_NOTIMPL;
}

/* Unidentified private methods must not write through an unknown output type. */
typedef HRESULT (*DESCRIPTION_OPTION)(DESCRIPTION *, ...);
static HRESULT description_unsupported(DESCRIPTION *d, ...) { return SHELL_E_NOTIMPL; }

typedef struct {
    HRESULT (*query)(DESCRIPTION *, const SHELL_GUID *, void **);
    DWORD (*add)(DESCRIPTION *);
    DWORD (*release)(DESCRIPTION *);
} DESCRIPTION_UNKNOWN;

static const struct {
    DESCRIPTION_UNKNOWN unknown;
    DESCRIPTION_OPTION before_name[3];
    HRESULT (*name)(DESCRIPTION *, WCHAR **); /* 0x30 */
    DESCRIPTION_OPTION before_default[14];
    HRESULT (*default_view)(DESCRIPTION *, SHELL_GUID *); /* 0xa8 */
} folder_methods = {
    {description_query, description_add, description_release},
    {[0 ... 2] = description_unsupported}, description_name,
    {[0 ... 13] = description_unsupported}, description_default_view
};

static const struct {
    DESCRIPTION_UNKNOWN unknown;
    DESCRIPTION_OPTION first;
    HRESULT (*group)(DESCRIPTION *, WINDOW_KEY *, BOOL *); /* 0x20 */
    DESCRIPTION_OPTION next;
    HRESULT (*size)(DESCRIPTION *, DWORD *); /* 0x30 */
    DESCRIPTION_OPTION before_version[15];
    HRESULT (*version)(DESCRIPTION *, DWORD *); /* 0xb0 */
} view_methods = {
    {description_query, description_add, description_release},
    description_unsupported, description_group, description_unsupported, description_icon_size,
    {[0 ... 14] = description_unsupported}, description_version
};

static HRESULT open_description(const SHELL_GUID *folder, const SHELL_GUID *view,
                                const SHELL_GUID *iid, void **out)
{
    static const WCHAR root[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FolderTypes\\";
    static const WCHAR views[] = L"\\TopViews\\";
    static const SHELL_GUID zero;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!folder || !iid) return (HRESULT)0x80070057u;
    const FOLDER_TEMPLATE *entry = NULL;
    for (unsigned i = 0; i < sizeof(folder_templates) / sizeof(*folder_templates); ++i)
        if (equal_guid(folder, &folder_templates[i].id)) { entry = &folder_templates[i]; break; }
    WCHAR path[MAX_PATH], name[MAX_PATH];
    copy_path(path, root);
    WCHAR *end = path + sizeof(root) / sizeof(*root) - 1;
    if (!StringFromGUID2(folder, end, 39)) return E_FAIL;
    HANDLE machine = (HANDLE)(UINT_PTR)0x80000002u, key = NULL;
    if (RegOpenKeyExW(machine, path, 0, 1, &key)) key = NULL;
    if (!description_text(key, L"CanonicalName", name)) {
        if (!entry) {
            if (key) RegCloseKey(key);
            return (HRESULT)0x80070490u;
        }
        copy_path(name, entry->name);
    }
    if (view) {
        if (key) RegCloseKey(key);
        end += 38;
        copy_path(end, views);
        end += sizeof(views) / sizeof(*views) - 1;
        if (!StringFromGUID2(view, end, 39)) return E_FAIL;
        if (RegOpenKeyExW(machine, path, 0, 1, &key)) {
            if (!equal_guid(view, &zero)) return (HRESULT)0x80070490u;
            key = NULL;
        }
    }
    DESCRIPTION *d = CoTaskMemAlloc(sizeof(*d));
    if (!d) {
        if (key) RegCloseKey(key);
        return (HRESULT)0x8007000eu;
    }
    d->methods = view ? (const void *)&view_methods : (const void *)&folder_methods;
    d->refs = 1;
    d->key = key;
    d->iid = view ? &top_view_iid : &folder_description_iid;
    d->id = (TOP_VIEW_ID){*folder, view ? *view : zero};
    copy_path(d->name, name);
    HRESULT hr = description_query(d, iid, out);
    description_release(d);
    return hr;
}

HRESULT SHGetFolderTypeDescription(const SHELL_GUID *folder, const SHELL_GUID *iid, void **out)
{
    return open_description(folder, NULL, iid, out);
}

HRESULT SHGetTopViewDescription(const TOP_VIEW_ID *id, const SHELL_GUID *iid, void **out)
{
    return open_description(id ? &id->folder : NULL, id ? &id->view : NULL, iid, out);
}
