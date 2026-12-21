/* The inner object owns the allocation. Exposed IMarshal calls use the
 * controlling unknown's identity and reference count, as in Wine's
 * combase/marshal.c. The standard cross-process marshaler is separate. */
typedef struct SV_COM_UNKNOWN SV_COM_UNKNOWN;
typedef struct {
    LONG (*QueryInterface)(SV_COM_UNKNOWN *, const GUID_K *, void **);
    DWORD (*AddRef)(SV_COM_UNKNOWN *);
    DWORD (*Release)(SV_COM_UNKNOWN *);
} SV_COM_UNKNOWN_VTBL;

struct SV_COM_UNKNOWN { const SV_COM_UNKNOWN_VTBL *Vtbl; };

typedef struct {
    SV_COM_UNKNOWN Inner;
    SV_COM_UNKNOWN Marshal;
    SV_COM_UNKNOWN *Outer;
    LONG References;
} SV_FREE_THREADED_MARSHALER;

typedef struct {
    SV_COM_UNKNOWN_VTBL Unknown;
    LONG (*GetUnmarshalClass)(SV_COM_UNKNOWN *, const GUID_K *, void *,
        DWORD, void *, DWORD, GUID_K *);
    LONG (*GetMarshalSizeMax)(SV_COM_UNKNOWN *, const GUID_K *, void *,
        DWORD, void *, DWORD, DWORD *);
    LONG (*MarshalInterface)(SV_COM_UNKNOWN *, SV_ISTREAM *, const GUID_K *,
        void *, DWORD, void *, DWORD);
    LONG (*UnmarshalInterface)(SV_COM_UNKNOWN *, SV_ISTREAM *, const GUID_K *, void **);
    LONG (*ReleaseMarshalData)(SV_COM_UNKNOWN *, SV_ISTREAM *);
    LONG (*DisconnectObject)(SV_COM_UNKNOWN *, DWORD);
} SV_IMARSHAL_VTBL;

static const GUID_K ftm_iid = {3, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID_K ftm_clsid = {
    0x0000033a, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}
};

static DWORD ftm_inner_addref(SV_COM_UNKNOWN *inner)
{
    SV_FREE_THREADED_MARSHALER *object = (void *)inner;
    return __sync_add_and_fetch(&object->References, 1);
}

static DWORD ftm_inner_release(SV_COM_UNKNOWN *inner)
{
    SV_FREE_THREADED_MARSHALER *object = (void *)inner;
    DWORD references = __sync_sub_and_fetch(&object->References, 1);
    if (!references)
        HeapFree(GetProcessHeap(), 0, object);
    return references;
}

static LONG ftm_inner_query(SV_COM_UNKNOWN *inner, const GUID_K *iid, void **out)
{
    if (!out) return (LONG)0x80004003u;
    *out = 0;
    SV_FREE_THREADED_MARSHALER *object = (void *)inner;
    if (guid_equal(iid, &g_iid_iunknown)) {
        *out = inner;
        ftm_inner_addref(inner);
    } else if (guid_equal(iid, &ftm_iid)) {
        *out = &object->Marshal;
        object->Outer->Vtbl->AddRef(object->Outer);
    } else return (LONG)0x80004002u;
    return 0;
}

static SV_COM_UNKNOWN *ftm_outer(SV_COM_UNKNOWN *marshal)
{
    SV_FREE_THREADED_MARSHALER *object = (void *)((BYTE *)marshal -
        __builtin_offsetof(SV_FREE_THREADED_MARSHALER, Marshal));
    return object->Outer;
}

static LONG ftm_query(SV_COM_UNKNOWN *marshal, const GUID_K *iid, void **out)
{
    SV_COM_UNKNOWN *outer = ftm_outer(marshal);
    return outer->Vtbl->QueryInterface(outer, iid, out);
}

static DWORD ftm_addref(SV_COM_UNKNOWN *marshal)
{
    SV_COM_UNKNOWN *outer = ftm_outer(marshal);
    return outer->Vtbl->AddRef(outer);
}

static DWORD ftm_release(SV_COM_UNKNOWN *marshal)
{
    SV_COM_UNKNOWN *outer = ftm_outer(marshal);
    return outer->Vtbl->Release(outer);
}

/* In-proc stream data has no ABI padding between its three fields. */
typedef struct __attribute__((packed)) {
    DWORD Flags;
    SV_COM_UNKNOWN *Object;
    GUID_K Reserved;
} SV_FTM_DATA;

static LONG ftm_get_class(SV_COM_UNKNOWN *marshal, const GUID_K *iid, void *object,
                          DWORD context, void *dest, DWORD flags, GUID_K *class_id)
{
    (void)marshal; (void)iid; (void)object; (void)dest; (void)flags;
    if (!class_id) return (LONG)0x80004003u;
    if (context != 3 && context != 4) return (LONG)0x80004001u;
    *class_id = ftm_clsid;
    return 0;
}

static LONG ftm_get_size(SV_COM_UNKNOWN *marshal, const GUID_K *iid, void *object,
                         DWORD context, void *dest, DWORD flags, DWORD *size)
{
    (void)marshal; (void)iid; (void)object; (void)dest; (void)flags;
    if (!size) return (LONG)0x80004003u;
    if (context != 3 && context != 4) return (LONG)0x80004001u;
    *size = sizeof(SV_FTM_DATA);
    return 0;
}

static LONG ftm_marshal(SV_COM_UNKNOWN *marshal, SV_ISTREAM *stream, const GUID_K *iid,
                        void *source, DWORD context, void *dest, DWORD flags)
{
    (void)marshal; (void)dest;
    if (!source || !stream || !iid) return (LONG)0x80004003u;
    if (context != 3 && context != 4) return (LONG)0x80004001u;
    SV_COM_UNKNOWN *object = source;
    SV_COM_UNKNOWN *iface = 0;
    LONG status = object->Vtbl->QueryInterface(object, iid, (void **)&iface);
    if (status < 0) return status;
    SV_FTM_DATA data = {.Flags = flags, .Object = iface};
    DWORD written = 0;
    status = stream->Vtbl->Write(stream, &data, sizeof(data), &written);
    if (status < 0 || written != sizeof(data) || (flags & 2u))
        iface->Vtbl->Release(iface);
    if (status < 0) return status;
    return written == sizeof(data) ? 0 : (LONG)0x80030070u;
}

static LONG ftm_read(SV_ISTREAM *stream, SV_FTM_DATA *data)
{
    DWORD read = 0;
    LONG status = stream->Vtbl->Read(stream, data, sizeof(*data), &read);
    if (status < 0) return status;
    return read == sizeof(*data) && data->Object ? 0 : (LONG)0x8003001eu;
}

static LONG ftm_unmarshal(SV_COM_UNKNOWN *marshal, SV_ISTREAM *stream,
                          const GUID_K *iid, void **out)
{
    (void)marshal;
    if (!out) return (LONG)0x80004003u;
    *out = 0;
    if (!stream || !iid) return (LONG)0x80004003u;
    SV_FTM_DATA data;
    LONG status = ftm_read(stream, &data);
    if (status < 0) return status;
    SV_COM_UNKNOWN *object = data.Object;
    status = object->Vtbl->QueryInterface(object, iid, out);
    if (!(data.Flags & 3u)) object->Vtbl->Release(object);
    return status;
}

static LONG ftm_release_data(SV_COM_UNKNOWN *marshal, SV_ISTREAM *stream)
{
    (void)marshal;
    if (!stream) return (LONG)0x80004003u;
    SV_FTM_DATA data;
    LONG status = ftm_read(stream, &data);
    if (status == 0 && !(data.Flags & 2u))
        data.Object->Vtbl->Release(data.Object);
    return status;
}

static LONG ftm_disconnect(SV_COM_UNKNOWN *marshal, DWORD reserved)
{
    (void)marshal; (void)reserved;
    return 0;
}

static const SV_COM_UNKNOWN_VTBL ftm_inner_vtbl = {
    ftm_inner_query, ftm_inner_addref, ftm_inner_release
};
static const SV_IMARSHAL_VTBL ftm_vtbl = {
    {ftm_query, ftm_addref, ftm_release}, ftm_get_class, ftm_get_size,
    ftm_marshal, ftm_unmarshal, ftm_release_data, ftm_disconnect
};

__declspec(dllexport) LONG CoCreateFreeThreadedMarshaler(SV_COM_UNKNOWN *outer,
                                                        SV_COM_UNKNOWN **out)
{
    if (!out) return (LONG)0x80004003u;
    *out = 0;
    SV_FREE_THREADED_MARSHALER *object = HeapAlloc(GetProcessHeap(), 0, sizeof(*object));
    if (!object) return (LONG)0x8007000eu;
    *object = (SV_FREE_THREADED_MARSHALER){
        {&ftm_inner_vtbl}, {&ftm_vtbl.Unknown}, outer ? outer : &object->Inner, 1
    };
    *out = &object->Inner;
    return 0;
}
