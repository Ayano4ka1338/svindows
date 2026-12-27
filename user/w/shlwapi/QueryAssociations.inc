typedef struct SHELL_ASSOCIATIONS SHELL_ASSOCIATIONS;
typedef struct {
    long (*QueryInterface)(SHELL_ASSOCIATIONS *, const SHELL_IID *, void **);
    unsigned long (*AddRef)(SHELL_ASSOCIATIONS *);
    unsigned long (*Release)(SHELL_ASSOCIATIONS *);
    long (*Init)(SHELL_ASSOCIATIONS *, unsigned long, const WCHAR *, void *, void *);
    long (*GetString)(SHELL_ASSOCIATIONS *, unsigned long, unsigned, const WCHAR *,
                      WCHAR *, unsigned long *);
    long (*GetKey)(SHELL_ASSOCIATIONS *, unsigned long, unsigned, const WCHAR *, void **);
    long (*GetData)(SHELL_ASSOCIATIONS *, unsigned long, unsigned, const WCHAR *,
                    void *, unsigned long *);
    long (*GetEnum)(SHELL_ASSOCIATIONS *, unsigned long, unsigned, const WCHAR *,
                    const SHELL_IID *, void **);
} SHELL_ASSOCIATION_METHODS;

struct SHELL_ASSOCIATIONS {
    const SHELL_ASSOCIATION_METHODS *Methods;
    unsigned long References;
    WCHAR Association[SHELL_PATH_CAPACITY];
};

static const SHELL_IID shell_assoc_class = {{
    0xfd,0x34,0x70,0xa0,0xaa,0x6c,0x54,0x49,0xac,0x3f,0x97,0xa2,0x72,0x16,0xf9,0x8a
}};
static const SHELL_IID shell_assoc_iid = {{
    0x90,0xa5,0x6c,0xc4,0x3f,0x3c,0xd2,0x11,0xbe,0xe6,0,0,0xf8,0x05,0xca,0x57
}};
static const SHELL_IID shell_assoc_unknown = {{0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}};

static unsigned long assoc_add_ref(SHELL_ASSOCIATIONS *self)
{
    return __atomic_add_fetch(&self->References, 1, __ATOMIC_RELAXED);
}

static unsigned long assoc_release(SHELL_ASSOCIATIONS *self)
{
    unsigned long count = __atomic_sub_fetch(&self->References, 1, __ATOMIC_ACQ_REL);
    if (!count) CoTaskMemFree(self);
    return count;
}

static long assoc_query_interface(SHELL_ASSOCIATIONS *self, const SHELL_IID *iid, void **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!iid || (!shell_same_iid(iid, &shell_assoc_iid) &&
                 !shell_same_iid(iid, &shell_assoc_unknown)))
        return (long)0x80004002u;
    assoc_add_ref(self);
    *out = self;
    return 0;
}

static long assoc_init(SHELL_ASSOCIATIONS *self, unsigned long flags,
    const WCHAR *association, void *key, void *owner)
{
    (void)owner;
    if (key || flags) return (long)0x80004001u;
    if (!association || !*association) return (long)0x80070057u;
    unsigned length = shell_text_length(association);
    if (length == SHELL_PATH_CAPACITY) return shell_registry_hresult(206);
    void *found;
    long status = AssocQueryKeyW(0, 3 /* ASSOCKEY_CLASS */, association, 0, &found);
    if (status < 0) return status;
    RegCloseKey(found);
    for (unsigned i = 0; i <= length; ++i) self->Association[i] = association[i];
    return 0;
}

static long assoc_get_string(SHELL_ASSOCIATIONS *self, unsigned long flags,
    unsigned kind, const WCHAR *extra, WCHAR *out, unsigned long *capacity)
{
    if (!self->Association[0]) return shell_registry_hresult(1155);
    return AssocQueryStringW(flags, kind, self->Association, extra, out, capacity);
}

static long assoc_get_key(SHELL_ASSOCIATIONS *self, unsigned long flags,
    unsigned kind, const WCHAR *extra, void **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!self->Association[0]) return shell_registry_hresult(1155);
    return AssocQueryKeyW(flags, kind, self->Association, extra, out);
}

static long assoc_get_data(SHELL_ASSOCIATIONS *self, unsigned long flags,
    unsigned kind, const WCHAR *extra, void *out, unsigned long *size)
{
    (void)self; (void)flags; (void)kind; (void)extra; (void)out;
    if (!size) return (long)0x80004003u;
    *size = 0;
    return (long)0x80004001u;
}

static long assoc_get_enum(SHELL_ASSOCIATIONS *self, unsigned long flags,
    unsigned kind, const WCHAR *extra, const SHELL_IID *iid, void **out)
{
    (void)self; (void)flags; (void)kind; (void)extra; (void)iid;
    if (!out) return (long)0x80004003u;
    *out = 0;
    return (long)0x80004001u;
}

static const SHELL_ASSOCIATION_METHODS shell_assoc_methods = {
    assoc_query_interface, assoc_add_ref, assoc_release, assoc_init,
    assoc_get_string, assoc_get_key, assoc_get_data, assoc_get_enum
};

__declspec(dllexport) long AssocCreate(SHELL_IID clsid, const SHELL_IID *iid, void **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!shell_same_iid(&clsid, &shell_assoc_class)) return (long)0x80040111u;
    SHELL_ASSOCIATIONS *object = CoTaskMemAlloc(sizeof(*object));
    if (!object) return (long)0x8007000eu;
    object->Methods = &shell_assoc_methods;
    object->References = 1;
    object->Association[0] = 0;
    long status = assoc_query_interface(object, iid, out);
    assoc_release(object);
    return status;
}
