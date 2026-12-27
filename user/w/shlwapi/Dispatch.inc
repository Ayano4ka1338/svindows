/* SHLWAPI automation helpers. DISPPARAMS borrows the caller's variants.
 * Like Wine shlwapi/ordinal.c, pack arguments in reverse COM order. */
#include <stdarg.h>
typedef struct {
    BAG_VALUE *values;
    long *named;
    unsigned count, names;
} SHELL_PARAMS;

long SHPackDispParamsV(SHELL_PARAMS *params, BAG_VALUE *buffer, unsigned count, va_list args)
{
    if (!params || (!buffer && count)) return BAG_INVALID;
    *params = (SHELL_PARAMS){buffer, 0, count, 0};
    while (count) {
        BAG_VALUE v = {0};
        v.type = (unsigned short)va_arg(args, int);
        if (v.type & 0x4000) v.storage[0] = (unsigned long long)va_arg(args, void *);
        else switch (v.type) {
        case 8: v.text = va_arg(args, WCHAR *); break;
        case 9: case 13: v.object = va_arg(args, SHELL_UNKNOWN *); break;
        case 11: v.boolean = (short)va_arg(args, int); break;
        case 20: case 21: v.storage[0] = va_arg(args, unsigned long long); break;
        case 3: case 19: v.number = va_arg(args, long); break;
        default: v.type = 3; v.number = va_arg(args, long); break;
        }
        buffer[--count] = v;
    }
    return 0;
}

long SHPackDispParams(SHELL_PARAMS *params, BAG_VALUE *buffer, unsigned count, ...)
{
    va_list args;
    va_start(args, count);
    long hr = SHPackDispParamsV(params, buffer, count, args);
    va_end(args);
    return hr;
}

typedef struct {
    SHELL_CONNECTION_POINT base;
    long (*enumerate)(void *, SHELL_UNKNOWN **);
} EVENT_POINT;
typedef struct { SHELL_UNKNOWN *object; unsigned cookie; } EVENT_CONNECTION;
typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    long (*next)(void *, unsigned, EVENT_CONNECTION *, unsigned *);
} EVENT_ENUM;
typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    void *get_count, *get_info, *get_ids;
    long (*invoke)(void *, long, const SHELL_IID *, unsigned, unsigned short,
                   SHELL_PARAMS *, BAG_VALUE *, void *, unsigned *);
} EVENT_DISPATCH;
typedef struct {
    SHELL_UNKNOWN_VTABLE unknown;
    long (*changed)(void *, long);
} EVENT_NOTIFY;

static const SHELL_IID event_notify_iid = {{
    2,0xbc,0xfb,0x9b,0xf1,0xef,0x1a,0x10,0x84,0xed,0,0xaa,0,0x34,0x1d,7
}};
static const SHELL_IID event_null_iid;

typedef struct {
    long id;
    const SHELL_IID *iid;
    unsigned locale;
    unsigned short flags;
    SHELL_PARAMS *params;
    BAG_VALUE *result;
    void *exception;
    unsigned *bad_arg;
} EVENT_CALL;

static long event_send(SHELL_UNKNOWN *point, const SHELL_IID *iid, const EVENT_CALL *call,
                       int notify, int check_cancel)
{
    static const SHELL_IID dispatch_iid = {{0,4,2,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46}};
    const EVENT_POINT *methods = (const EVENT_POINT *)point->Methods;
    SHELL_UNKNOWN *enumerator = 0;
    long hr = methods->enumerate(point, &enumerator);
    if (hr < 0 || !enumerator) return hr;
    const EVENT_ENUM *e = (const EVENT_ENUM *)enumerator->Methods;
    SHELL_PARAMS empty = {0};
    SHELL_PARAMS *params = call->params ? call->params : &empty;
    for (;;) {
        EVENT_CONNECTION c = {0};
        unsigned fetched = 0;
        hr = e->next(enumerator, 1, &c, &fetched);
        if (hr || !c.object) break;
        SHELL_UNKNOWN *sink = 0;
        if (iid) c.object->Methods->Query(c.object, iid, (void **)&sink);
        if (!sink && !notify) c.object->Methods->Query(c.object, &dispatch_iid, (void **)&sink);
        if (sink) {
            if (notify) ((const EVENT_NOTIFY *)sink->Methods)->changed(sink, call->id);
            else ((const EVENT_DISPATCH *)sink->Methods)->invoke(sink, call->id,
                call->iid ? call->iid : &event_null_iid, call->locale, call->flags, params,
                call->result, call->exception, call->bad_arg);
            sink->Methods->Release(sink);
        }
        c.object->Methods->Release(c.object);
        if (check_cancel && params->count && params->values[0].type == 0x400b) {
            const short *cancel = (const short *)params->values[0].storage[0];
            if (cancel && *cancel) break;
        }
    }
    enumerator->Methods->Release(enumerator);
    return hr < 0 ? hr : 0;
}

static long event_invoke(SHELL_UNKNOWN *point, long id, SHELL_PARAMS *params, int cancel)
{
    if (!point) return BAG_INVALID;
    const EVENT_POINT *methods = (const EVENT_POINT *)point->Methods;
    SHELL_IID iid;
    long hr = methods->base.GetConnectionInterface(point, &iid);
    EVENT_CALL call = {id, &event_null_iid, 0, 1, params};
    return event_send(point, hr < 0 ? 0 : &iid, &call, 0, cancel);
}

long IConnectionPoint_SimpleInvoke(SHELL_UNKNOWN *point, long id, SHELL_PARAMS *params)
{ return event_invoke(point, id, params, 0); }

long IConnectionPoint_InvokeWithCancel(SHELL_UNKNOWN *point, long id, SHELL_PARAMS *params,
                                       unsigned long long reserved1, unsigned long long reserved2)
{
    (void)reserved1;
    (void)reserved2;
    return event_invoke(point, id, params, 1);
}

static long container_send(SHELL_UNKNOWN *object, const SHELL_IID *iid, const EVENT_CALL *call,
                           int notify)
{
    static const SHELL_IID container_iid = {{
        0x84,0xb2,0x96,0xb1,0xb4,0xba,0x1a,0x10,0xb6,0x9c,0,0xaa,0,0x34,0x1d,7
    }};
    if (!object || !iid) return (long)0x80004002u;
    SHELL_UNKNOWN *container = 0, *point = 0;
    long hr = object->Methods->Query(object, &container_iid, (void **)&container);
    if (hr < 0 || !container) return hr;
    const SHELL_CONNECTION_CONTAINER *methods = (const SHELL_CONNECTION_CONTAINER *)container->Methods;
    hr = methods->FindConnectionPoint(container, iid, (void **)&point);
    container->Methods->Release(container);
    if (hr >= 0 && point) {
        hr = event_send(point, iid, call, notify, 0);
        point->Methods->Release(point);
    }
    return hr;
}

long IUnknown_CPContainerOnChanged(SHELL_UNKNOWN *object, long id)
{
    EVENT_CALL call = {id};
    return container_send(object, &event_notify_iid, &call, 1);
}

long IUnknown_CPContainerInvokeParam(SHELL_UNKNOWN *object, const SHELL_IID *iid, long id,
                                     BAG_VALUE *buffer, unsigned count, ...)
{
    SHELL_PARAMS params;
    va_list args;
    va_start(args, count);
    long hr = SHPackDispParamsV(&params, buffer, count, args);
    va_end(args);
    if (hr < 0) return hr;
    EVENT_CALL call = {id, &event_null_iid, 0, 1, &params};
    return container_send(object, iid, &call, 0);
}

/* ExplorerFrame uses a packed descriptor with a DWORD selector followed
 * by the IDispatch::Invoke arguments (params starts at byte 22). */
#pragma pack(push, 1)
typedef struct {
    unsigned kind;
    long id;
    const SHELL_IID *iid;
    unsigned locale;
    unsigned short flags;
    SHELL_PARAMS *params;
    BAG_VALUE *result;
    void *exception;
    unsigned *bad_arg;
} EVENT_INDIRECT;
#pragma pack(pop)

long IUnknown_CPContainerInvokeIndirect(SHELL_UNKNOWN *object, const SHELL_IID *iid,
                                        const EVENT_INDIRECT *event)
{
    if (!event) return BAG_INVALID;
    if (event->kind != 2) return (long)0x80004001u;
    EVENT_CALL call = {event->id, event->iid, event->locale, event->flags, event->params,
                       event->result, event->exception, event->bad_arg};
    return container_send(object, iid, &call, 0);
}
