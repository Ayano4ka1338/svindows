/* Windows 7 ExplorerFrame requests IPropertyBag for folder view state.
 * Svindows stores per-folder values under the complete serialized PIDL.
 * Splitting hex into key components avoids truncation and hash collisions. */
typedef struct {
    unsigned short type, reserved[3];
    union {
        long number;
        short boolean;
        WCHAR *text;
        SHELL_UNKNOWN *object;
        unsigned long long storage[2];
    };
} BAG_VALUE;

__declspec(dllimport) WCHAR *SysAllocString(const WCHAR *);
__declspec(dllimport) long VariantClear(void *);
typedef struct SHELL_BAG SHELL_BAG;
typedef struct {
    long (*query)(SHELL_BAG *, const SHELL_IID *, void **);
    unsigned (*add)(SHELL_BAG *);
    unsigned (*release)(SHELL_BAG *);
    long (*read)(SHELL_BAG *, const WCHAR *, BAG_VALUE *, void *);
    long (*write)(SHELL_BAG *, const WCHAR *, const BAG_VALUE *);
} BAG_METHODS;
typedef struct BAG_ENTRY {
    struct BAG_ENTRY *next;
    BAG_VALUE value;
    WCHAR name[];
} BAG_ENTRY;
struct SHELL_BAG {
    const BAG_METHODS *vt;
    unsigned refs, mode;
    void *key;
    BAG_ENTRY *list;
};
#define BAG_INVALID ((long)0x80070057u)
#define BAG_TYPE ((long)0x80020008u)
#define BAG_NOMEM ((long)0x8007000eu)
static long bag_error(long err) { return err ? (long)(0x80070000u | (err & 0xffff)) : 0; }

static unsigned bag_add(SHELL_BAG *bag) { return __atomic_add_fetch(&bag->refs, 1, __ATOMIC_RELAXED); }
static unsigned bag_release(SHELL_BAG *bag)
{
    unsigned refs = __atomic_sub_fetch(&bag->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs) {
        if (bag->key) RegCloseKey(bag->key);
        while (bag->list) {
            BAG_ENTRY *entry = bag->list;
            bag->list = entry->next;
            VariantClear(&entry->value);
            CoTaskMemFree(entry);
        }
        CoTaskMemFree(bag);
    }
    return refs;
}

static long bag_query(SHELL_BAG *bag, const SHELL_IID *iid, void **out)
{
    static const unsigned char ids[][16] = {
        {0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46},
        {0,0x2a,0x27,0x55,0xcb,0x42,0xce,0x11,0x81,0x35,0,0xaa,0,0x4b,0xb8,0x51}
    };
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!iid) return BAG_INVALID;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned j = 0;
        while (j < 16 && ids[i][j] == iid->Bytes[j]) ++j;
        if (j == 16) { bag_add(bag); *out = bag; return 0; }
    }
    return (long)0x80004002u;
}

static long bag_copy(BAG_VALUE *dst, const BAG_VALUE *src)
{
    BAG_VALUE value = *src;
    switch (src->type) {
    case 3: case 11: case 19: break;
    case 8:
        value.text = SysAllocString(src->text ? src->text : L"");
        if (!value.text) return BAG_NOMEM;
        break;
    case 13:
        if (!value.object) return BAG_INVALID;
        value.object->Methods->AddRef(value.object);
        break;
    default: return BAG_TYPE;
    }
    *dst = value;
    return 0;
}

static long bag_read(SHELL_BAG *bag, const WCHAR *name, BAG_VALUE *out, void *log)
{
    (void)log;
    if (!name || !out) return BAG_INVALID;
    if (bag->mode == 1) return (long)0x80070005u;
    if (!bag->key) {
        for (BAG_ENTRY *e = bag->list; e; e = e->next)
            if (!StrCmpIW(name, e->name)) return bag_copy(out, &e->value);
        return BAG_INVALID;
    }
    unsigned long type, size = 0;
    long err = RegQueryValueExW(bag->key, name, 0, &type, 0, &size);
    if (err) return bag_error(err);
    unsigned char *data = CoTaskMemAlloc((unsigned long long)size + 2);
    if (!data) return BAG_NOMEM;
    err = RegQueryValueExW(bag->key, name, 0, &type, data, &size);
    long hr = bag_error(err);
    BAG_VALUE value = {0};
    if (!err) {
        if (type == 4 && size == 4) {
            value.type = out->type == 19 ? 19 : 3;
            value.number = *(long *)data;
            if (out->type == 11) {
                value.type = 11;
                value.boolean = value.number ? -1 : 0;
            }
        } else if (type == 1 && !(size & 1)) {
            data[size] = data[size + 1] = 0;
            value.type = 8;
            value.text = SysAllocString((WCHAR *)data);
            if (!value.text) hr = BAG_NOMEM;
        } else if (type == 3 && (!out->type || out->type == 13)) {
            value.type = 13;
            value.object = (SHELL_UNKNOWN *)SHCreateMemStream(data, size);
            if (!value.object) hr = BAG_NOMEM;
        } else hr = BAG_TYPE;
    }
    CoTaskMemFree(data);
    if (!hr) *out = value;
    return hr;
}

static long bag_write_stream(void *key, const WCHAR *name, SHELL_UNKNOWN *source)
{
    static const SHELL_IID stream_iid = {{12,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}};
    if (!source) return BAG_INVALID;
    SHELL_STREAM *stream = 0;
    long hr = source->Methods->Query(source, &stream_iid, (void **)&stream);
    if (hr < 0) return hr;
    unsigned long long size, position;
    hr = IStream_Size(stream, &size);
    if (hr >= 0 && size > 0xffffffffu) hr = BAG_NOMEM;
    if (hr >= 0) hr = stream->Methods->Seek(stream, 0, 1, &position);
    if (hr >= 0) {
        unsigned char *bytes = size ? CoTaskMemAlloc(size) : 0;
        if (size && !bytes) hr = BAG_NOMEM;
        else {
            hr = IStream_Reset(stream);
            if (!hr && size) hr = IStream_Read(stream, bytes, (unsigned long)size);
            long restore = stream->Methods->Seek(stream, position, 0, 0);
            if (!hr) hr = restore;
            if (!hr) hr = bag_error(RegSetKeyValueW(key, 0, name, 3, bytes, (unsigned long)size));
            CoTaskMemFree(bytes);
        }
    }
    stream->Methods->Unknown.Release((SHELL_UNKNOWN *)stream);
    return hr;
}

static long bag_write(SHELL_BAG *bag, const WCHAR *name, const BAG_VALUE *value)
{
    if (!name || !value) return BAG_INVALID;
    if (!bag->mode) return (long)0x80070005u;
    if (bag->key) {
        switch (value->type) {
        case 0: return bag_error(RegDeleteValueW(bag->key, name));
        case 3: case 19: case 11: {
            long n = value->type == 11 ? !!value->boolean : value->number;
            return bag_error(RegSetKeyValueW(bag->key, 0, name, 4, &n, sizeof(n)));
        }
        case 8: {
            const WCHAR *s = value->text ? value->text : L"";
            return bag_error(RegSetKeyValueW(bag->key, 0, name, 1, s, (shell_text_length(s)+1)*2));
        }
        case 13: return bag_write_stream(bag->key, name, value->object);
        default: return BAG_TYPE;
        }
    }
    BAG_ENTRY **slot = &bag->list;
    while (*slot && StrCmpIW((*slot)->name, name)) slot = &(*slot)->next;
    BAG_ENTRY *old = *slot;
    if (!value->type) {
        if (!old) return BAG_INVALID;
        *slot = old->next;
    } else {
        unsigned n = shell_text_length(name);
        BAG_ENTRY *entry = CoTaskMemAlloc(sizeof(*entry) + (n + 1ull) * sizeof(WCHAR));
        if (!entry) return BAG_NOMEM;
        long hr = bag_copy(&entry->value, value);
        if (hr) { CoTaskMemFree(entry); return hr; }
        for (unsigned i = 0; i <= n; ++i) entry->name[i] = name[i];
        entry->next = old ? old->next : 0;
        *slot = entry;
    }
    if (old) { VariantClear(&old->value); CoTaskMemFree(old); }
    return 0;
}

static long bag_create(void *key, unsigned mode, const SHELL_IID *iid, void **out)
{
    static const BAG_METHODS methods = {bag_query, bag_add, bag_release, bag_read, bag_write};
    SHELL_BAG *bag = CoTaskMemAlloc(sizeof(*bag));
    if (!bag) { if (key) RegCloseKey(key); return BAG_NOMEM; }
    *bag = (SHELL_BAG){&methods, 1, mode, key, 0};
    long hr = bag_query(bag, iid, out);
    bag_release(bag);
    return hr;
}

long SHCreatePropertyBagOnMemory(unsigned mode, const SHELL_IID *iid, void **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if ((mode & 3) == 3) return BAG_INVALID;
    return bag_create(0, mode & 3, iid, out);
}

static long bag_descend(void **key, const WCHAR *path)
{
    void *next;
    long err = RegCreateKeyExW(*key, path, 0, 0, 0, 0x2001f, 0, &next, 0);
    RegCloseKey(*key);
    *key = err ? 0 : next;
    return bag_error(err);
}

long SHGetViewStatePropertyBag(const unsigned char *pidl, const WCHAR *name,
                               unsigned flags, const SHELL_IID *iid, void **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!name || !*name || !iid || (flags & 3) == 3 || (flags & 12) == 12) return BAG_INVALID;
    if (flags & 0x30) return (long)0x80004001u; /* inheritance and roaming */
    void *key;
    long err = RegCreateKeyExW((flags & 2) ? SHELL_LOCAL_MACHINE : SHELL_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\Shell\\Bags", 0, 0, 0, 0x2001f, 0, &key, 0);
    if (err) return bag_error(err);
    long hr = bag_descend(&key, flags & 8 ? L"AllFolders" : L"Folders");
    if (hr) return hr;
    if (!(flags & 8) && pidl) {
        static const WCHAR hex[] = L"0123456789ABCDEF";
        unsigned size = 0;
        for (;;) {
            unsigned cb = pidl[size] | (pidl[size+1] << 8);
            if (!cb) break;
            if (cb < 2 || cb > 65533 - size) { RegCloseKey(key); return BAG_INVALID; }
            size += cb;
        }
        for (unsigned i = 0; i < size;) {
            WCHAR part[61];
            unsigned n = 0;
            while (i < size && n < 60) {
                unsigned v = pidl[i++];
                part[n++] = hex[v >> 4];
                part[n++] = hex[v & 15];
            }
            part[n] = 0;
            hr = bag_descend(&key, part);
            if (hr) return hr;
        }
    }
    hr = bag_descend(&key, L"ViewState");
    if (!hr) hr = bag_descend(&key, name);
    if (hr) return hr;
    return bag_create(key, 2, iid, out);
}

static long bag_get_number(SHELL_BAG *bag, const WCHAR *name, unsigned short type, long *out)
{
    if (!bag || !name || !out) return BAG_INVALID;
    BAG_VALUE v = {type};
    long hr = bag->vt->read(bag, name, &v, 0);
    if (hr >= 0) {
        if (v.type == 11 && type == 11) *out = !!v.boolean;
        else if (v.type == type || (type == 19 && v.type == 3)) *out = v.number;
        else hr = BAG_TYPE;
    }
    VariantClear(&v);
    return hr;
}

long SHPropertyBag_ReadLONG(SHELL_BAG *bag, const WCHAR *name, long *out)
{ return bag_get_number(bag, name, 3, out); }

long SHPropertyBag_ReadDWORD(SHELL_BAG *bag, const WCHAR *name, long *out)
{ return bag_get_number(bag, name, 19, out); }

long SHPropertyBag_ReadBOOL(SHELL_BAG *bag, const WCHAR *name, long *out)
{ return bag_get_number(bag, name, 11, out); }

long SHPropertyBag_WriteDWORD(SHELL_BAG *bag, const WCHAR *name, long value)
{
    BAG_VALUE v = {19};
    v.number = value;
    return bag && name ? bag->vt->write(bag, name, &v) : BAG_INVALID;
}

long SHPropertyBag_WriteBOOL(SHELL_BAG *bag, const WCHAR *name, int value)
{
    BAG_VALUE v = {11};
    v.boolean = value ? -1 : 0;
    return bag && name ? bag->vt->write(bag, name, &v) : BAG_INVALID;
}

long SHPropertyBag_Delete(SHELL_BAG *bag, const WCHAR *name)
{
    BAG_VALUE v = {0};
    return bag && name ? bag->vt->write(bag, name, &v) : BAG_INVALID;
}

long SHPropertyBag_ReadStr(SHELL_BAG *bag, const WCHAR *name, WCHAR *out, unsigned count)
{
    if (!bag || !name || !out || !count) return BAG_INVALID;
    *out = 0;
    BAG_VALUE v = {8};
    long hr = bag->vt->read(bag, name, &v, 0);
    if (hr >= 0) {
        if (v.type != 8) hr = BAG_TYPE;
        else if (v.text) {
            unsigned i = 0;
            while (i + 1 < count && v.text[i]) { out[i] = v.text[i]; ++i; }
            out[i] = 0;
            if (v.text[i]) hr = (long)0x8007007au;
        }
    }
    VariantClear(&v);
    return hr;
}

long SHPropertyBag_WriteStr(SHELL_BAG *bag, const WCHAR *name, const WCHAR *text)
{
    if (!bag || !name || !text) return BAG_INVALID;
    BAG_VALUE v = {8};
    v.text = SysAllocString(text);
    if (!v.text) return BAG_NOMEM;
    long hr = bag->vt->write(bag, name, &v);
    VariantClear(&v);
    return hr;
}

long SHPropertyBag_ReadGUID(SHELL_BAG *bag, const WCHAR *name, SHELL_IID *out)
{
    if (!out) return BAG_INVALID;
    WCHAR text[39];
    long hr = SHPropertyBag_ReadStr(bag, name, text, 39);
    return hr < 0 ? hr : CLSIDFromString(text, out);
}

long SHPropertyBag_WriteGUID(SHELL_BAG *bag, const WCHAR *name, const SHELL_IID *id)
{
    WCHAR text[39];
    if (!id || !StringFromGUID2(id, text, 39)) return BAG_INVALID;
    return SHPropertyBag_WriteStr(bag, name, text);
}

long SHPropertyBag_ReadStream(SHELL_BAG *bag, const WCHAR *name, SHELL_STREAM **out)
{
    if (!bag || !name || !out) return BAG_INVALID;
    *out = 0;
    BAG_VALUE v = {13};
    long hr = bag->vt->read(bag, name, &v, 0);
    if (hr >= 0) {
        static const SHELL_IID iid = {{12,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}};
        if (v.type != 13 || !v.object) hr = BAG_TYPE;
        else hr = v.object->Methods->Query(v.object, &iid, (void **)out);
    }
    VariantClear(&v);
    return hr;
}

long SHPropertyBag_WriteStream(SHELL_BAG *bag, const WCHAR *name, SHELL_UNKNOWN *stream)
{
    if (!bag || !name || !stream) return BAG_INVALID;
    BAG_VALUE v = {13};
    v.object = stream;
    return bag->vt->write(bag, name, &v);
}

long SHPropertyBag_ReadStrAlloc(SHELL_BAG *bag, const WCHAR *name, WCHAR **out)
{
    if (!bag || !name || !out) return BAG_INVALID;
    *out = 0;
    BAG_VALUE v = {8};
    long hr = bag->vt->read(bag, name, &v, 0);
    if (hr >= 0) hr = v.type == 8 ? SHStrDupW(v.text ? v.text : L"", out) : BAG_TYPE;
    VariantClear(&v);
    return hr;
}

static long bag_coordinates(SHELL_BAG *bag, const WCHAR *base, long *read,
                            const long *write, unsigned count)
{
    static const WCHAR *const suffix[] = {L".x", L".y", L".left", L".top", L".right", L".bottom"};
    if (!bag || !base || (!read && !write)) return BAG_INVALID;
    WCHAR name[260];
    unsigned n = shell_text_length(base);
    if (n > (count == 2 ? 257u : 252u)) return (long)0x80004005u;
    for (unsigned i = 0; i < n; ++i) name[i] = base[i];
    long result[4];
    for (unsigned i = 0; i < count; ++i) {
        const WCHAR *tail = suffix[i + (count == 4 ? 2 : 0)];
        unsigned j = n;
        do { name[j++] = *tail; } while (*tail++);
        long hr;
        if (write) {
            BAG_VALUE v = {3};
            v.number = write[i];
            hr = bag->vt->write(bag, name, &v);
        } else hr = SHPropertyBag_ReadLONG(bag, name, &result[i]);
        if (hr < 0) return hr;
    }
    if (read) for (unsigned i = 0; i < count; ++i) read[i] = result[i];
    return 0;
}

long SHPropertyBag_ReadPOINTL(SHELL_BAG *bag, const WCHAR *name, long *point)
{ return bag_coordinates(bag, name, point, 0, 2); }
long SHPropertyBag_WritePOINTL(SHELL_BAG *bag, const WCHAR *name, const long *point)
{ return bag_coordinates(bag, name, 0, point, 2); }
long SHPropertyBag_ReadRECTL(SHELL_BAG *bag, const WCHAR *name, long *rect)
{ return bag_coordinates(bag, name, rect, 0, 4); }
long SHPropertyBag_WriteRECTL(SHELL_BAG *bag, const WCHAR *name, const long *rect)
{ return bag_coordinates(bag, name, 0, rect, 4); }

long SHClearViewStatePropertyBag(const unsigned char *pidl, const WCHAR *name, unsigned flags)
{
    static const SHELL_IID unknown = {{0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}};
    SHELL_BAG *bag = 0;
    long hr = SHGetViewStatePropertyBag(pidl, name, flags, &unknown, (void **)&bag);
    if (hr < 0) return hr;
    for (;;) {
        WCHAR value[256];
        unsigned long chars = 256;
        long err = SHEnumValueW(bag->key, 0, value, &chars, 0, 0, 0);
        if (err == 259) break;
        if (!err) err = RegDeleteValueW(bag->key, value);
        if (err) { hr = bag_error(err); break; }
    }
    bag_release(bag);
    return hr;
}
