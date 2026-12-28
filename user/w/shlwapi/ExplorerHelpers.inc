/* SHLWAPI registry helpers, following Wine shlwapi/reg.c and shcore. */
long SHRegGetCLSIDKeyW(const void *id, const WCHAR *child, int user, int create,
                       unsigned long access, void **key)
{
    /* Win7 ordinal 344 takes REGSAM before the output handle. */
    const WCHAR *prefix = user ? L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\CLSID\\"
                               : L"CLSID\\";
    WCHAR path[256];
    if (!key || !id) return (long)0x80070057u;
    *key = 0;
    unsigned n = 0;
    while (prefix[n]) { path[n] = prefix[n]; ++n; }
    if (!StringFromGUID2(id, path + n, 39)) return (long)0x80070057u;
    n += 38;
    if (child && *child) {
        path[n++] = '\\';
        while (*child) {
            if (n == 255) return (long)0x800700ceu;
            path[n++] = *child++;
        }
        path[n] = 0;
    }
    void *root = user ? SHELL_CURRENT_USER : (void *)0x80000000ull;
    long err = create ? RegCreateKeyExW(root, path, 0, 0, 0, access, 0, key, 0)
                      : RegOpenKeyExW(root, path, 0, access, key);
    return err ? (long)(0x80070000u | (err & 0xffff)) : 0;
}

__declspec(dllimport) long RegEnumValueW(void *, unsigned long, WCHAR *, unsigned long *,
    unsigned long *, unsigned long *, unsigned char *, unsigned long *);

long SHEnumValueW(void *key, unsigned long index, WCHAR *name, unsigned long *chars,
                  unsigned long *type, void *data, unsigned long *size)
{
    return RegEnumValueW(key, index, name, chars, 0, type, data, size);
}

long SHQueryValueExW(void *key, const WCHAR *name, unsigned long *reserved,
                     unsigned long *type, void *data, unsigned long *size)
{
    if (data && !size) return 87;
    unsigned long kind, bytes = 0;
    long err = RegQueryValueExW(key, name, reserved, &kind, 0, &bytes);
    if (err) return err;
    if (kind != 2) return RegQueryValueExW(key, name, reserved, type, data, size);
    if (type) *type = 1; /* REG_EXPAND_SZ is returned as REG_SZ. */
    if (!size) return 0;
    WCHAR *raw = CoTaskMemAlloc((unsigned long long)bytes + sizeof(WCHAR));
    if (!raw) return 8;
    err = RegQueryValueExW(key, name, reserved, &kind, (unsigned char *)raw, &bytes);
    if (!err && kind != 2) err = 13;
    if (!err) {
        raw[bytes / sizeof(WCHAR)] = 0;
        unsigned long chars = ExpandEnvironmentStringsW(raw, data, data ? *size / sizeof(WCHAR) : 0);
        if (!chars) err = GetLastError();
        else {
            unsigned long required = chars * sizeof(WCHAR);
            if (data && *size < required) err = 234;
            *size = required;
        }
    }
    CoTaskMemFree(raw);
    return err;
}

__declspec(dllimport) int UnregisterClassW(const WCHAR *, void *);
void SHUnregisterClassesW(void *instance, const WCHAR *const *classes, int count)
{
    for (int i = 0; classes && i < count; ++i)
        if (classes[i]) UnregisterClassW(classes[i], instance);
}

long IUnknown_HasFocusIO(SHELL_UNKNOWN *object)
{
    if (!object) return (long)0x80070057u;
    SHELL_UNKNOWN *input = 0;
    long hr = object->Methods->Query(object, &shell_input_iid, (void **)&input);
    if (hr >= 0 && input) {
        hr = ((const SHELL_INPUT_METHODS *)input->Methods)->HasFocusIO(input);
        input->Methods->Release(input);
    }
    return hr;
}

typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    long (*SetOwner)(SHELL_UNKNOWN *, SHELL_UNKNOWN *);
} SHELL_OWNER_METHODS;

long IUnknown_SetOwner(SHELL_UNKNOWN *object, SHELL_UNKNOWN *owner)
{
    static const SHELL_IID service_iid = {{
        0,0xfb,0x36,0x58,0x87,0x81,0xcf,0x11,0xa1,0x2b,0,0xaa,0,0x4a,0xe8,0x37
    }};
    if (!object) return (long)0x80004005u;
    SHELL_UNKNOWN *service = 0;
    long hr = object->Methods->Query(object, &service_iid, (void **)&service);
    if (hr) return hr;
    if (!service) return (long)0x80004002u;
    hr = ((const SHELL_OWNER_METHODS *)service->Methods)->SetOwner(service, owner);
    service->Methods->Release(service);
    return hr;
}

typedef struct {
    unsigned size, mask, type, state, id;
    void *submenu, *checked, *unchecked, *data;
    WCHAR *text;
    unsigned chars;
    void *bitmap;
} SHELL_MENU_INFO;

__declspec(dllimport) int GetMenuItemCount(void *);
__declspec(dllimport) int GetMenuItemInfoW(void *, unsigned, int, void *);
__declspec(dllimport) unsigned EnableMenuItem(void *, unsigned, unsigned);
__declspec(dllimport) unsigned CheckMenuItem(void *, unsigned, unsigned);

int GetMenuPosFromID(void *menu, unsigned id)
{
    int count = GetMenuItemCount(menu);
    SHELL_MENU_INFO item = {sizeof(item), 2};
    for (int i = 0; i < count; ++i)
        if (GetMenuItemInfoW(menu, i, 1, &item) && item.id == id) return i;
    return -1;
}

void *SHGetMenuFromID(void *menu, unsigned id)
{
    SHELL_MENU_INFO item = {sizeof(item), 4};
    return GetMenuItemInfoW(menu, id, 0, &item) ? item.submenu : 0;
}

unsigned SHEnableMenuItem(void *menu, unsigned id, int enable)
{
    return EnableMenuItem(menu, id, enable ? 0 : 1);
}

unsigned SHCheckMenuItem(void *menu, unsigned id, int check)
{
    return CheckMenuItem(menu, id, check ? 8 : 0);
}

int SHSearchMapInt(const int *keys, const int *values, int count, int key)
{
    for (int i = 0; keys && values && i < count; ++i)
        if (keys[i] == key) return values[i];
    return -1;
}

__declspec(dllimport) void *GetParent(void *);
__declspec(dllimport) void *SetParent(void *, void *);

void *SHSetParentHwnd(void *window, void *parent)
{
    if (GetParent(window) == parent) return 0;
    SHSetWindowBits(window, -16, 0xc0000000u, parent ? 0x40000000u : 0x80000000u);
    return SetParent(window, parent);
}

typedef struct {
    WCHAR *name;
    unsigned type;
    unsigned long long size, modified, created, accessed;
    unsigned mode, locks;
    SHELL_IID clsid;
    unsigned state, reserved;
} SHELL_STATSTG;

typedef struct {
    SHELL_STREAM_METHODS base;
    void *set_size, *copy_to, *commit, *revert, *lock, *unlock;
    long (*Stat)(SHELL_STREAM *, SHELL_STATSTG *, unsigned);
} SHELL_STAT_METHODS;

long IStream_Size(SHELL_STREAM *stream, unsigned long long *size)
{
    if (!stream) return (long)0x80070057u;
    SHELL_STATSTG stat = {0};
    long hr = ((const SHELL_STAT_METHODS *)stream->Methods)->Stat(stream, &stat, 1);
    if (hr >= 0 && size) *size = stat.size;
    return hr;
}

int SHIsEmptyStream(SHELL_STREAM *stream)
{
    unsigned long long size;
    if (!stream) return 1;
    if (IStream_Size(stream, &size) >= 0) return !size;
    unsigned long word, read = 0;
    if (stream->Methods->Read(stream, &word, sizeof(word), &read) < 0 || read != sizeof(word))
        return 1;
    IStream_Reset(stream);
    return 0;
}

__declspec(dllimport) void *LocalAlloc(unsigned, unsigned long long);

WCHAR *StrDupW(const WCHAR *s)
{
    unsigned n = 0;
    while (s && s[n]) ++n;
    WCHAR *copy = LocalAlloc(0, (n + 1ull) * sizeof(WCHAR));
    if (copy) {
        for (unsigned i = 0; i < n; ++i) copy[i] = s[i];
        copy[n] = 0;
    }
    return copy;
}

const WCHAR *StrPBrkW(const WCHAR *s, const WCHAR *set)
{
    for (; s && *s; ++s)
        for (const WCHAR *p = set; p && *p; ++p)
            if (*p == *s) return s;
    return 0;
}

int StrToIntExW(const WCHAR *s, unsigned flags, int *out)
{
    if (!s || !out) return 0;
    while (*s == ' ' || *s == '\t' || *s == '\n') ++s;
    int negative = *s == '-';
    if (negative || *s == '+') ++s;
    int base = 10;
    if ((flags & 1) && s[0] == '0' && (s[1] | 32) == 'x') {
        base = 16;
        negative = 0;
        s += 2;
    }
    const WCHAR *start = s;
    unsigned value = 0;
    int digit;
    while ((digit = url_hex(*s)) >= 0 && digit < base) {
        value = value * base + digit;
        ++s;
    }
    if (s == start) return 0;
    *out = (int)(negative ? 0u - value : value);
    return 1;
}

/* Wine's ordinal.c gives the signatures but leaves 200-202 unimplemented.
 * ExplorerFrame supplies routing mask 1 for a single command target and
 * checks the low word of IsQSForward before dispatching to that target. */
typedef struct { unsigned id, flags; } SHELL_OLECMD;
long IsQSForward(const SHELL_IID *group, unsigned count, const SHELL_OLECMD *cmds)
{
    (void)group;
    if (!cmds || !count) return (long)0x80070057u;
    for (unsigned i = 0; i < count; ++i)
        if (!(cmds[i].flags & 1)) return 1; /* OLECMDF_SUPPORTED */
    return 0;
}

long MayQSForward(SHELL_UNKNOWN *object, unsigned mask, const SHELL_IID *group,
                  unsigned count, SHELL_OLECMD *cmds, void *text)
{
    long route = IsQSForward(group, count, cmds);
    if (route <= 0) return route;
    if (!(mask & route) || !object) return (long)0x80040100u;
    return IUnknown_QueryStatus(object, group, count, cmds, text);
}

long MayExecForward(SHELL_UNKNOWN *object, unsigned mask, const SHELL_IID *group,
                    unsigned id, unsigned options, void *input, void *output)
{
    if (!(mask & 1) || !object) return (long)0x80040100u;
    return IUnknown_Exec(object, group, id, options, input, output);
}

typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    long (*restrict_command)(SHELL_UNKNOWN *, void *, void *, void *, void *);
} SHELL_RESTRICT_METHODS;

long IUnknown_HandleIRestrict(SHELL_UNKNOWN *object, void *a, void *b, void *c, void *out)
{
    static const SHELL_IID sid = {{
        0xb2,0x26,0x2f,0xd1,0x0a,0xd9,0xd0,0x11,0x83,0x0d,0,0xaa,0,0x5b,0x43,0x83
    }};
    if (!object || !out) return (long)0x80070057u;
    SHELL_IID iid = sid;
    iid.Bytes[0] = 0xb1;
    SHELL_UNKNOWN *service = 0;
    long hr = IUnknown_QueryService(object, &sid, &iid, (void **)&service);
    if (hr >= 0 && service) {
        const SHELL_RESTRICT_METHODS *methods = (const SHELL_RESTRICT_METHODS *)service->Methods;
        hr = methods->restrict_command(service, a, b, c, out);
        service->Methods->Release(service);
    }
    return hr;
}

long SHWeakQueryInterface(SHELL_UNKNOWN *outer, SHELL_UNKNOWN *inner,
                          const SHELL_IID *iid, void **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!inner || !outer) return (long)0x80004002u;
    long hr = inner->Methods->Query(inner, iid, out);
    if (hr >= 0) outer->Methods->Release(outer);
    return hr;
}

void SHWeakReleaseInterface(SHELL_UNKNOWN *outer, SHELL_UNKNOWN **inner)
{
    if (!outer || !inner || !*inner) return;
    outer->Methods->AddRef(outer);
    SHELL_UNKNOWN *old = *inner;
    *inner = 0;
    old->Methods->Release(old);
}

typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    void *get_class_id, *init_new;
    long (*Load)(SHELL_UNKNOWN *, void *, void *);
} SHELL_PERSIST_BAG_METHODS;

long SHLoadFromPropertyBag(SHELL_UNKNOWN *object, void *bag)
{
    static const SHELL_IID persist = {{
        0x20,0x23,0xd5,0x37,0x7e,0xc0,0xce,0x11,0x8d,0x99,0,0xaa,0,0x60,0xf4,0x21
    }};
    if (!object) return (long)0x80004005u;
    SHELL_UNKNOWN *target = 0;
    long hr = object->Methods->Query(object, &persist, (void **)&target);
    if (hr >= 0 && target) {
        hr = ((const SHELL_PERSIST_BAG_METHODS *)target->Methods)->Load(target, bag, 0);
        target->Methods->Release(target);
    }
    return hr;
}

typedef struct { long x, y; } SHELL_POINTL;
typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    long (*enter)(void *, void *, unsigned, SHELL_POINTL, unsigned *);
    void *over;
    long (*leave)(void *);
    long (*drop)(void *, void *, unsigned, SHELL_POINTL, unsigned *);
} SHELL_DROP_METHODS;

long SHSimulateDrop(SHELL_UNKNOWN *target, void *data, unsigned keys,
                    const SHELL_POINTL *point, unsigned *effect)
{
    if (!target) return (long)0x80070057u;
    SHELL_POINTL origin = {0, 0};
    unsigned allowed = 7;
    if (!point) point = &origin;
    if (!effect) effect = &allowed;
    const SHELL_DROP_METHODS *methods = (const SHELL_DROP_METHODS *)target->Methods;
    long hr = methods->enter(target, data, keys, *point, effect);
    if (hr < 0) return hr;
    if (*effect) return methods->drop(target, data, keys, *point, effect);
    methods->leave(target);
    return 1;
}

long long SHMessageBoxCheckW(void *owner, const WCHAR *text, const WCHAR *caption,
                       unsigned flags, long long fallback, const WCHAR *id)
{
    static const WCHAR path[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\DontShowMeThisDialogAgain";
    if (id && *id && SHRegGetBoolUSValueW(path, id, 0, 0)) return fallback;
    return MessageBoxW(owner, text, caption, flags);
}

__declspec(dllimport) int GetSystemMetrics(int);
long SHGetValueGoodBootW(void *key, const WCHAR *path, const WCHAR *name,
                         unsigned long *type, void *data, unsigned long *size)
{
    if (GetSystemMetrics(67)) return 1;
    return SHGetValueW(key, path, name, type, data, size);
}

long SKGetValueW(unsigned flags, const WCHAR *path, const WCHAR *name,
                 unsigned long *type, void *data, unsigned long *size)
{
    void *key = SHGetShellKeyEx(flags, path, 0, 0x20019);
    if (!key) return (long)0x80070002u;
    long err = SHQueryValueExW(key, name, 0, type, data, size);
    RegCloseKey(key);
    return err ? (long)(0x80070000u | (err & 0xffff)) : 0;
}

long SKSetValueW(unsigned flags, const WCHAR *path, const WCHAR *name,
                 unsigned long type, const void *data, unsigned long size)
{
    void *key = SHGetShellKeyEx(flags, path, 1, 0x20006);
    if (!key) return (long)0x80070002u;
    long err = RegSetKeyValueW(key, 0, name, type, data, size);
    RegCloseKey(key);
    return err ? (long)(0x80070000u | (err & 0xffff)) : 0;
}

int IntlStrEqWorkerW(int sensitive, const WCHAR *left, const WCHAR *right, int count)
{
    if (!left || !right) { SetLastError(87); return 0; }
    if (!count) return 1;
    int a = 0, b = 0;
    while (a != count && left[a]) ++a;
    while (b != count && right[b]) ++b;
    if (!a || !b) return a == b;
    return CompareStringW(0x0400, sensitive ? 0 : 1, left, a, right, b) == 2;
}

WCHAR *PathBuildRootW(WCHAR *path, int drive)
{
    if (path && drive >= 0 && drive < 26) {
        path[0] = 'A' + drive;
        path[1] = ':';
        path[2] = '\\';
        path[3] = 0;
    }
    return path;
}

/* FDSA uses the caller's initial storage until the first growth. Its
 * field widths and Destroy return convention follow Wine ordinal.c. */
typedef struct {
    unsigned used;
    unsigned char *data;
    unsigned capacity;
    unsigned char increment, stride, owned;
} SHELL_FDSA;

int FDSA_Initialize(unsigned stride, unsigned increment, SHELL_FDSA *a,
                    void *initial, unsigned capacity)
{
    if (!a || !stride || stride > 255 || increment > 255) return 0;
    a->used = 0;
    a->data = initial;
    a->capacity = initial ? capacity : 0;
    a->increment = increment ? increment : 1;
    a->stride = stride;
    a->owned = 0;
    for (unsigned long long i = 0; i < (unsigned long long)a->capacity * stride; ++i)
        a->data[i] = 0;
    return 1;
}

int FDSA_Destroy(SHELL_FDSA *a)
{
    if (!a) return 0;
    int external = !a->owned;
    if (a->owned) CoTaskMemFree(a->data);
    a->owned = a->capacity = a->used = 0;
    a->data = 0;
    return external;
}

unsigned FDSA_InsertItem(SHELL_FDSA *a, unsigned index, const unsigned char *item)
{
    if (!a || !item || !a->stride || !a->increment) return ~0u;
    if (index > a->used) index = a->used;
    unsigned char saved[255];
    for (unsigned i = 0; i < a->stride; ++i) saved[i] = item[i];
    unsigned long long bytes = (unsigned long long)a->used * a->stride;
    if (a->used == a->capacity) {
        unsigned capacity = a->capacity + a->increment;
        if (capacity < a->capacity) return ~0u;
        unsigned long long total = (unsigned long long)capacity * a->stride;
        unsigned char *grown = CoTaskMemAlloc(total);
        if (!grown) return ~0u;
        for (unsigned long long i = 0; i < bytes; ++i) grown[i] = a->data[i];
        for (unsigned long long i = bytes; i < total; ++i) grown[i] = 0;
        if (a->owned) CoTaskMemFree(a->data);
        a->data = grown;
        a->capacity = capacity;
        a->owned = 1;
    }
    unsigned long long offset = (unsigned long long)index * a->stride;
    while (bytes > offset) {
        --bytes;
        a->data[bytes + a->stride] = a->data[bytes];
    }
    for (unsigned i = 0; i < a->stride; ++i) a->data[offset + i] = saved[i];
    ++a->used;
    return index;
}

long IShellFolder_ParseDisplayName(SHELL_UNKNOWN *folder, void *owner, void *context,
                                   WCHAR *name, unsigned long *eaten, void **pidl,
                                   unsigned long *attributes)
{
    unsigned long consumed = 0, requested = 0;
    if (pidl) *pidl = 0;
    if (!folder || !name) return (long)0x80070057u;
    const SHELL_FOLDER_METHODS *methods = (const SHELL_FOLDER_METHODS *)folder->Methods;
    return methods->ParseDisplayName(folder, owner, context, name, eaten ? eaten : &consumed,
                                     pidl, attributes ? attributes : &requested);
}

typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    long (*remove)(void *);
} SHELL_BACKREF_METHODS;

long IUnknown_RemoveBackReferences(SHELL_UNKNOWN *object)
{
    static const SHELL_IID iid = {{
        0x6a,0x6a,0x1a,0x32,0x1f,0xd6,0xf3,0x4b,0x97,0xae,0x14,0xbe,0x29,0x86,0xbb,0x36
    }};
    if (!object) return (long)0x80070057u;
    SHELL_UNKNOWN *target = 0;
    long hr = object->Methods->Query(object, &iid, (void **)&target);
    if (hr >= 0 && target) {
        hr = ((const SHELL_BACKREF_METHODS *)target->Methods)->remove(target);
        target->Methods->Release(target);
    }
    return hr;
}

/* ExplorerFrame passes the available client size, a centering flag and
 * the image bounds, then translates the result to the client origin. */
typedef struct { long left, top, right, bottom; } SHELL_BOUNDS;
int CalculateAspectRatio(const SHELL_POINTL *area, int center, SHELL_BOUNDS *image)
{
    if (!area || !image || area->x <= 0 || area->y <= 0) return 0;
    long long width = (long long)image->right - image->left;
    long long height = (long long)image->bottom - image->top;
    if (width <= 0 || height <= 0) return 0;
    long w = area->x, h = area->y;
    if (width * h > height * w) h = (long)((height * w + width / 2) / width);
    else w = (long)((width * h + height / 2) / height);
    if (!w) w = 1;
    if (!h) h = 1;
    image->left = center ? (area->x - w) / 2 : 0;
    image->top = center ? (area->y - h) / 2 : 0;
    image->right = image->left + w;
    image->bottom = image->top + h;
    return 1;
}

int SHGetPerScreenResName(WCHAR *out, int capacity, unsigned reserved)
{
    if (reserved || !out || capacity <= 0) return 0;
    unsigned values[] = {GetSystemMetrics(0), GetSystemMetrics(1), GetSystemMetrics(80)};
    int n = 0;
    for (unsigned i = 0; i < 3; ++i) {
        WCHAR digits[10];
        unsigned count = 0, value = values[i];
        do { digits[count++] = '0' + value % 10; value /= 10; } while (value);
        while (count && n < capacity - 1) out[n++] = digits[--count];
        if (n < capacity - 1) out[n++] = L"x()"[i];
    }
    out[n] = 0;
    return n;
}

long IUnknown_QueryServiceForWebBrowserApp(SHELL_UNKNOWN *object, const SHELL_IID *iid, void **out)
{
    static const SHELL_IID browser = {{
        0x05,0xdf,2,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46
    }};
    return IUnknown_QueryService(object, &browser, iid, out);
}

WCHAR *ShlwapiWideCopy(WCHAR *out, const WCHAR *text, int capacity)
{
    if (!out || !text || capacity <= 0) return 0;
    int n = 0;
    while (n < capacity - 1 && text[n]) { out[n] = text[n]; ++n; }
    out[n] = 0;
    return out;
}

long UrlUnescapeA(char *url, char *out, unsigned long *count, unsigned flags)
{
    int inplace = !!(flags & URL_UNESCAPE_INPLACE);
    if (!url || (!inplace && (!count || !out))) return (long)0x80070057u;
    if (inplace) out = url;
    unsigned n = 0;
    int decode = 1;
    while (*url) {
        char c = *url++;
        if ((flags & URL_DONT_ESCAPE_EXTRA_INFO) && (c == '?' || c == '#')) decode = 0;
        if (decode && c == '%' && url[0] && url[1]) {
            int high = url_hex((unsigned char)url[0]), low = url_hex((unsigned char)url[1]);
            if (high >= 0 && low >= 0) { c = (char)(high * 16 + low); url += 2; }
        }
        if (inplace || n < *count) out[n] = c;
        ++n;
    }
    if (!inplace && n >= *count) { *count = n + 1; return (long)0x80004003u; }
    out[n] = 0;
    if (!inplace) *count = n;
    return 0;
}

long PathCreateFromUrlA(const char *url, char *path, unsigned long *count, unsigned reserved)
{
    if (!url || !path || !count || !*count) return (long)0x80070057u;
    WCHAR *wide;
    long hr = SHStrDupA(url, &wide);
    if (hr < 0) return hr;
    unsigned long size = url_length(wide) + 1;
    WCHAR *converted = CoTaskMemAlloc(size * sizeof(WCHAR));
    hr = converted ? PathCreateFromUrlW(wide, converted, &size, reserved) : (long)0x8007000eu;
    if (!hr) {
        int needed = WideCharToMultiByte(0, 0, converted, -1, 0, 0, 0, 0);
        if (!needed) hr = (long)0x80070459u;
        else if ((unsigned)needed > *count) { *count = needed; hr = (long)0x80004003u; }
        else if (!WideCharToMultiByte(0, 0, converted, -1, path, needed, 0, 0))
            hr = (long)0x80070459u;
        else *count = needed - 1;
    }
    CoTaskMemFree(converted);
    CoTaskMemFree(wide);
    return hr;
}

long UrlApplySchemeW(const WCHAR *url, WCHAR *out, unsigned long *count, unsigned flags)
{
    if (!url || !out || !count) return (long)0x80070057u;
    if ((flags & 4) && (url_drive_path(url) || PathIsUNCW(url)))
        return UrlCreateFromPathW(url, out, count, 0);
    SHELL_PARSED_URL parsed = {sizeof(parsed)};
    int has_scheme = !ParseURLW(url, &parsed);
    WCHAR value[260];
    const WCHAR *prefix = 0;
    if (!has_scheme && (flags & 2)) {
        void *key;
        if (!RegOpenKeyExW(SHELL_LOCAL_MACHINE,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\URL\\Prefixes", 0, 1, &key)) {
            for (unsigned i = 0;; ++i) {
                WCHAR name[260];
                unsigned long chars = 260, bytes = sizeof(value), type;
                if (SHEnumValueW(key, i, name, &chars, &type, value, &bytes)) break;
                value[259] = name[259] = 0;
                if (type == 1 && chars && url_prefix(url, name)) { prefix = value; break; }
            }
            RegCloseKey(key);
        }
        if (!prefix && url_prefix(url, L"www.")) prefix = L"http://";
        if (!prefix && url_prefix(url, L"ftp.")) prefix = L"ftp://";
    }
    if (!prefix && (flags & 1) && (!has_scheme || (flags & 8))) {
        unsigned long bytes = sizeof(value), type;
        if (!SHGetValueW(SHELL_LOCAL_MACHINE,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\URL\\DefaultPrefix", L"",
                &type, value, &bytes) && type == 1 && bytes >= 2) {
            value[259] = 0;
            prefix = value;
        } else prefix = L"http://";
    }
    if (!prefix) return 1;
    unsigned n = url_length(url), p = url_length(prefix);
    if (*count <= n + p) { *count = n + p + 1; return (long)0x80004003u; }
    for (unsigned i = n + 1; i; --i) out[p + i - 1] = url[i - 1];
    for (unsigned i = 0; i < p; ++i) out[i] = prefix[i];
    *count = n + p;
    return 0;
}

long UrlFixupW(const WCHAR *url, WCHAR *out, unsigned long capacity)
{
    if (!url) return (long)0x80004005u;
    if (!out || !capacity) return (long)0x80070057u;
    long hr = UrlApplySchemeW(url, out, &capacity, 6);
    return hr == 1 ? url_copy(url, url_length(url), out, &capacity) : hr;
}

typedef struct {
    SHELL_CONTEXT_MENU_METHODS base;
    void *get_command_string;
    long (*handle)(void *, unsigned, unsigned long long, long long);
    long (*handle2)(void *, unsigned, unsigned long long, long long, long long *);
} SHELL_MENU_MESSAGES;

long SHForwardContextMenuMsg(SHELL_UNKNOWN *object, unsigned message, unsigned long long wp,
                              long long lp, long long *result, unsigned flags)
{
    static const SHELL_IID ids[] = {
        {{0xa0,0xe0,0xfc,0xbc,0x17,0xec,0xd0,0x11,0x8d,0x10,0,0xa0,0xc9,0x0f,0x27,0x19}},
        {{0xf4,0x14,2,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}}
    };
    (void)flags;
    if (!object) return (long)0x80070057u;
    long long scratch = 0;
    if (!result) result = &scratch;
    *result = 0;
    for (unsigned i = 0; i < 2; ++i) {
        SHELL_UNKNOWN *menu = 0;
        if (object->Methods->Query(object, &ids[i], (void **)&menu) < 0 || !menu) continue;
        const SHELL_MENU_MESSAGES *m = (const SHELL_MENU_MESSAGES *)menu->Methods;
        long hr = i ? m->handle(menu, message, wp, lp) : m->handle2(menu, message, wp, lp, result);
        menu->Methods->Release(menu);
        return hr;
    }
    return (long)0x80004002u;
}

typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    long (*proffer)(void *, const SHELL_IID *, void *, unsigned long *);
    long (*revoke)(void *, unsigned long);
} SHELL_PROFFER;

long IUnknown_ProfferService(SHELL_UNKNOWN *object, const SHELL_IID *service,
                            void *provider, unsigned long *cookie)
{
    static const SHELL_IID iid = {{
        0x20,0x8b,0x72,0xcb,0x86,0xf7,0xce,0x11,0x92,0xad,0,0xaa,0,0xa7,0x4c,0xd0
    }};
    if (!cookie || (provider && !service)) return (long)0x80070057u;
    SHELL_UNKNOWN *server = 0;
    long hr = IUnknown_QueryService(object, &iid, &iid, (void **)&server);
    if (!hr && server) {
        const SHELL_PROFFER *m = (const SHELL_PROFFER *)server->Methods;
        hr = provider ? m->proffer(server, service, provider, cookie) : m->revoke(server, *cookie);
        server->Methods->Release(server);
    }
    return hr;
}

__declspec(dllimport) int QueueUserWorkItem(unsigned long (*)(void *), void *, unsigned long);
__declspec(dllimport) int GetThreadPriority(void *);
__declspec(dllimport) int SetThreadPriority(void *, int);

typedef struct {
    unsigned long (*callback)(void *);
    void *context, *module;
    int priority;
} SHELL_WORK;

static unsigned long shell_run_work(void *context)
{
    SHELL_WORK work = *(SHELL_WORK *)context;
    CoTaskMemFree(context);
    void *thread = (void *)-2ll;
    int before = GetThreadPriority(thread);
    int change = work.priority && before != 0x7fffffff && SetThreadPriority(thread, work.priority);
    unsigned long result = work.callback(work.context);
    if (change) SetThreadPriority(thread, before);
    if (work.module) FreeLibrary(work.module);
    return result;
}

int SHQueueUserWorkItem(unsigned long (*callback)(void *), void *context, int priority,
                        unsigned long long tag, unsigned long long *id,
                        const char *module, unsigned flags)
{
    static unsigned long long sequence;
    if (!callback || tag || (flags & ~0x10u)) { SetLastError(87); return 0; }
    SHELL_WORK *work = CoTaskMemAlloc(sizeof(*work));
    if (!work) { SetLastError(8); return 0; }
    *work = (SHELL_WORK){callback, context, 0, priority};
    if (module) {
        WCHAR *name;
        if (SHStrDupA(module, &name) < 0) { CoTaskMemFree(work); return 0; }
        work->module = LoadLibraryW(name);
        CoTaskMemFree(name);
        if (!work->module) { CoTaskMemFree(work); return 0; }
    }
    if (!QueueUserWorkItem(shell_run_work, work, flags)) {
        if (work->module) FreeLibrary(work->module);
        CoTaskMemFree(work);
        return 0;
    }
    if (id) *id = __atomic_add_fetch(&sequence, 1, __ATOMIC_RELAXED);
    return 1;
}

int SHRestrictedMessageBox(void *owner)
{
    return MessageBoxW(owner, L"Your system administrator has restricted this operation.",
                       L"Restrictions", 0x10);
}

void ZoneConfigureW(void *owner, const WCHAR *url)
{
    /* The optional Internet control panel owns zone policy and its UI. */
    typedef long (*CPL_ENTRY)(void *, unsigned, long long, long long);
    void *module = LoadLibraryW(L"inetcpl.cpl");
    CPL_ENTRY entry = module ? (CPL_ENTRY)GetProcAddress(module, "CPlApplet") : 0;
    if (entry && entry(owner, 1, 0, 0)) {
        if (entry(owner, 2, 0, 0) > 0) {
            if (!entry(owner, 10, 0, (long long)L"1")) entry(owner, 5, 0, 0);
            entry(owner, 6, 0, 0);
        }
        entry(owner, 7, 0, 0);
    } else {
        MessageBoxW(owner, L"Internet security settings are unavailable on this system.",
                    url && *url ? url : L"Internet Options", 0x30);
    }
    if (module) FreeLibrary(module);
}

/* Fixed Windows HashData permutation, verified against Wine kernelbase/path.c. */
long HashData(const unsigned char *src, unsigned length, unsigned char *out, unsigned count)
{
    static const unsigned char permutation[256] = {
        1, 14, 110, 25, 97, 174, 132, 119, 138, 170, 125, 118, 27, 233, 140, 51,
        87, 197, 177, 107, 234, 169, 56, 68, 30, 7, 173, 73, 188, 40, 36, 65,
        49, 213, 104, 190, 57, 211, 148, 223, 48, 115, 15, 2, 67, 186, 210, 28,
        12, 181, 103, 70, 22, 58, 75, 78, 183, 167, 238, 157, 124, 147, 172, 144,
        176, 161, 141, 86, 60, 66, 128, 83, 156, 241, 79, 46, 168, 198, 41, 254,
        178, 85, 253, 237, 250, 154, 133, 88, 35, 206, 95, 116, 252, 192, 54, 221,
        102, 218, 255, 240, 82, 106, 158, 201, 61, 3, 89, 9, 42, 155, 159, 93,
        166, 80, 50, 34, 175, 195, 100, 99, 26, 150, 16, 145, 4, 33, 8, 189,
        121, 64, 77, 72, 208, 245, 130, 122, 143, 55, 105, 134, 29, 164, 185, 194,
        193, 239, 101, 242, 5, 171, 126, 11, 74, 59, 137, 228, 108, 191, 232, 139,
        6, 24, 81, 20, 127, 17, 91, 92, 251, 151, 225, 207, 21, 98, 113, 112,
        84, 226, 18, 214, 199, 187, 13, 32, 94, 220, 224, 212, 247, 204, 196, 43,
        249, 236, 45, 244, 111, 182, 153, 136, 129, 90, 217, 202, 19, 165, 231, 71,
        230, 142, 96, 227, 62, 179, 246, 114, 162, 53, 160, 215, 205, 180, 47, 109,
        44, 38, 31, 149, 135, 0, 216, 52, 63, 23, 37, 69, 39, 117, 146, 184,
        163, 200, 222, 235, 248, 243, 219, 10, 152, 131, 123, 229, 203, 76, 120, 209,
    };
    if (!src || !out) return (long)0x80070057u;
    for (unsigned i = 0; i < count; ++i) out[i] = (unsigned char)i;
    while (length) {
        unsigned char byte = src[--length];
        for (unsigned i = 0; i < count; ++i) out[i] = permutation[out[i] ^ byte];
    }
    return 0;
}
