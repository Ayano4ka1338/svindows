/* IEnumFORMATETC owns its snapshot. Next and Clone must give their callers
 * independent DVTARGETDEVICE allocations. */
typedef struct FORMAT_ENUM FORMAT_ENUM;
typedef struct {
    HRESULT (*QueryInterface)(FORMAT_ENUM *, const SHELL_GUID *, void **);
    DWORD (*AddRef)(FORMAT_ENUM *);
    DWORD (*Release)(FORMAT_ENUM *);
    HRESULT (*Next)(FORMAT_ENUM *, DWORD, SHELL_FORMAT *, DWORD *);
    HRESULT (*Skip)(FORMAT_ENUM *, DWORD);
    HRESULT (*Reset)(FORMAT_ENUM *);
    HRESULT (*Clone)(FORMAT_ENUM *, FORMAT_ENUM **);
} FORMAT_METHODS;

struct FORMAT_ENUM {
    const FORMAT_METHODS *methods;
    DWORD refs, count, position;
    SHELL_FORMAT entries[];
};

static DWORD format_addref(FORMAT_ENUM *self)
{ return __atomic_add_fetch(&self->refs, 1, __ATOMIC_RELAXED); }

static DWORD format_release(FORMAT_ENUM *self)
{
    DWORD refs = __atomic_sub_fetch(&self->refs, 1, __ATOMIC_ACQ_REL);
    if (!refs) {
        for (DWORD i = 0; i < self->count; ++i) CoTaskMemFree(self->entries[i].TargetDevice);
        CoTaskMemFree(self);
    }
    return refs;
}

static HRESULT format_query(FORMAT_ENUM *self, const SHELL_GUID *iid, void **out)
{
    static const SHELL_GUID iid_enum = {0x103,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!equal_guid(iid, &iid_unknown) && !equal_guid(iid, &iid_enum)) return SHELL_E_NOINTERFACE;
    format_addref(self);
    *out = self;
    return S_OK;
}

static HRESULT format_copy(SHELL_FORMAT *dst, const SHELL_FORMAT *src)
{
    *dst = *src;
    if (!src->TargetDevice) return S_OK;
    dst->TargetDevice = NULL;
    DWORD bytes = *(const DWORD *)src->TargetDevice;
    if (bytes < 12) return (HRESULT)0x80070057u;
    BYTE *data = CoTaskMemAlloc(bytes);
    if (!data) return (HRESULT)0x8007000eu;
    for (DWORD i = 0; i < bytes; ++i) data[i] = ((const BYTE *)src->TargetDevice)[i];
    dst->TargetDevice = data;
    return S_OK;
}

static HRESULT format_next(FORMAT_ENUM *self, DWORD requested, SHELL_FORMAT *out, DWORD *fetched)
{
    if (fetched) *fetched = 0;
    if (!out || (!fetched && requested != 1)) return SHELL_E_POINTER;
    DWORD count = self->count - self->position;
    if (count > requested) count = requested;
    for (DWORD i = 0; i < count; ++i) {
        HRESULT hr = format_copy(&out[i], &self->entries[self->position + i]);
        if (hr < 0) {
            while (i) CoTaskMemFree(out[--i].TargetDevice);
            return hr;
        }
    }
    self->position += count;
    if (fetched) *fetched = count;
    return count == requested ? S_OK : 1;
}

static HRESULT format_skip(FORMAT_ENUM *self, DWORD count)
{
    if (count > self->count - self->position) { self->position = self->count; return 1; }
    self->position += count;
    return S_OK;
}

static HRESULT format_reset(FORMAT_ENUM *self)
{ self->position = 0; return S_OK; }

static HRESULT format_clone(FORMAT_ENUM *, FORMAT_ENUM **);
static const FORMAT_METHODS format_methods = {
    format_query, format_addref, format_release, format_next, format_skip, format_reset, format_clone
};

HRESULT SHCreateStdEnumFmtEtc(UINT count, const SHELL_FORMAT *entries, FORMAT_ENUM **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (count && !entries) return (HRESULT)0x80070057u;
    if (count > (0xffffffffu - sizeof(FORMAT_ENUM)) / sizeof(*entries)) return (HRESULT)0x8007000eu;
    FORMAT_ENUM *self = CoTaskMemAlloc(sizeof(*self) + count * sizeof(*entries));
    if (!self) return (HRESULT)0x8007000eu;
    self->methods = &format_methods;
    self->refs = 1;
    self->position = self->count = 0;
    for (; self->count < count; ++self->count) {
        HRESULT hr = format_copy(&self->entries[self->count], &entries[self->count]);
        if (hr < 0) { format_release(self); return hr; }
    }
    *out = self;
    return S_OK;
}

static HRESULT format_clone(FORMAT_ENUM *self, FORMAT_ENUM **out)
{
    HRESULT hr = SHCreateStdEnumFmtEtc(self->count, self->entries, out);
    if (hr >= 0) (*out)->position = self->position;
    return hr;
}
