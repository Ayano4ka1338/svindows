/* Local client bindings. String grammar and exception filtering follow
 * Wine dlls/rpcrt4/{rpc_binding,rpcrt4_main}.c. */
#include <stdarg.h>

typedef struct rpc_binding {
    struct rpc_binding *next;
    WCHAR *object, *protocol, *address, *endpoint, *options;
    DWORD quality[4];
    WCHAR text[];
} RPC_BINDING;
static RPC_BINDING *bindings;
static unsigned binding_lock;
static void lock_bindings(void)
{ while (__atomic_exchange_n(&binding_lock, 1, __ATOMIC_ACQUIRE)) {} }
static void unlock_bindings(void)
{ __atomic_store_n(&binding_lock, 0, __ATOMIC_RELEASE); }

static int reserved_char(WCHAR c)
{ return c == '@' || c == ':' || c == '[' || c == ']' || c == '\\'; }

static WCHAR *escape_part(WCHAR *out, const WCHAR *part)
{
    while (part && *part) {
        if (reserved_char(*part)) *out++ = '\\';
        *out++ = *part++;
    }
    return out;
}

RPC_STATUS RpcStringBindingComposeW(const WCHAR *object, const WCHAR *protocol,
    const WCHAR *address, const WCHAR *endpoint, const WCHAR *options, WCHAR **out)
{
    if (!out) return 87;
    *out = 0;
    const WCHAR *parts[] = {object, protocol, address, endpoint, options};
    unsigned long long chars = 6;
    for (unsigned i = 0; i < 5; ++i)
        for (const WCHAR *p = parts[i]; p && *p; ++p) chars += 1 + reserved_char(*p);
    WCHAR *s = HeapAlloc(GetProcessHeap(), 0, chars * sizeof(WCHAR));
    if (!s) return 14;
    *out = s;
    if (object && *object) { s = escape_part(s, object); *s++ = '@'; }
    if (protocol && *protocol) { s = escape_part(s, protocol); *s++ = ':'; }
    s = escape_part(s, address);
    if ((endpoint && *endpoint) || (options && *options)) {
        *s++ = '[';
        s = escape_part(s, endpoint);
        if (options && *options) {
            if (endpoint && *endpoint) *s++ = ',';
            s = escape_part(s, options);
        }
        *s++ = ']';
    }
    *s = 0;
    return 0;
}

static int rpc_equal(const WCHAR *s, const WCHAR *name)
{
    while (*s && *name && (*s | 32) == (*name | 32)) { ++s; ++name; }
    return !*s && !*name;
}

static int rpc_uuid(const WCHAR *s)
{
    for (unsigned i = 0; i < 36; ++i) {
        WCHAR c = *s++;
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return 0;
        } else if (!(c >= '0' && c <= '9') && !((c | 32) >= 'a' && (c | 32) <= 'f'))
            return 0;
    }
    return !*s;
}

static RPC_STATUS parse_local_binding(RPC_BINDING *b, const WCHAR *src)
{
    WCHAR *part = b->text, *dst = part;
    int bracket = 0;
    while (*src) {
        WCHAR c = *src++;
        if (c == '\\') {
            if (!*src) return 1700;
            *dst++ = *src++;
        } else if (!bracket && c == '@' && !b->object && !b->protocol) {
            *dst++ = 0;
            if (!rpc_uuid(part)) return 1705;
            b->object = part;
            part = dst;
        } else if (!bracket && c == ':' && !b->protocol) {
            *dst++ = 0;
            b->protocol = part;
            part = dst;
        } else if (!bracket && c == '[' && b->protocol) {
            *dst++ = 0;
            b->address = part;
            part = dst;
            bracket = 1;
        } else if (bracket && c == ',' && !b->endpoint) {
            *dst++ = 0;
            b->endpoint = part;
            part = dst;
        } else if (bracket && c == ']') {
            if (*src) return 1700;
            if (b->endpoint) b->options = part;
            else b->endpoint = part;
            bracket = 0;
        } else if (reserved_char(c)) return 1700;
        else *dst++ = c;
    }
    *dst = 0;
    if (bracket || !b->protocol) return 1700;
    if (!b->address) b->address = part;
    if (!rpc_equal(b->protocol, L"ncalrpc")) return 1703;
    if (*b->address && !rpc_equal(b->address, L"localhost") && !rpc_equal(b->address, L"."))
        return 1707;
    return 0;
}

RPC_STATUS RpcBindingFromStringBindingW(const WCHAR *text, RPC_BINDING **out)
{
    if (!out) return 87;
    *out = 0;
    if (!text) return 1700;
    unsigned long long n = 0;
    while (text[n]) ++n;
    RPC_BINDING *b = HeapAlloc(GetProcessHeap(), 8, sizeof(*b) + (n + 1) * sizeof(WCHAR));
    if (!b) return 14;
    RPC_STATUS status = parse_local_binding(b, text);
    if (status) { HeapFree(GetProcessHeap(), 0, b); return status; }
    lock_bindings();
    b->next = bindings;
    bindings = b;
    unlock_bindings();
    *out = b;
    return 0;
}

static RPC_BINDING **binding_slot(RPC_BINDING *b)
{
    RPC_BINDING **p = &bindings;
    while (*p && *p != b) p = &(*p)->next;
    return p;
}

RPC_STATUS RpcBindingFree(RPC_BINDING **handle)
{
    if (!handle || !*handle) return 1702;
    RPC_BINDING *b = *handle;
    lock_bindings();
    RPC_BINDING **p = binding_slot(b);
    if (!*p) { unlock_bindings(); return 1702; }
    *p = b->next;
    *handle = 0;
    unlock_bindings();
    HeapFree(GetProcessHeap(), 0, b);
    return 0;
}

RPC_STATUS RpcBindingSetAuthInfoExW(RPC_BINDING *b, const WCHAR *principal,
    DWORD level, DWORD service, void *identity, DWORD authz, const DWORD *quality)
{
    (void)principal; (void)identity;
    lock_bindings();
    RPC_STATUS status = 0;
    if (!*binding_slot(b)) status = 1702;
    else if (quality && (!quality[0] || quality[0] > 3)) status = 87;
    else if (level > 6) status = 1748;
    else if (level > 1 && service) {
        /* No SSPI authentication package is registered in Svindows. */
        status = authz && service != 10 && service != 0xffffffffu ? 1750 : 1747;
    } else {
        for (unsigned i = 0; i < 4; ++i) b->quality[i] = quality ? quality[i] : 0;
    }
    unlock_bindings();
    return status;
}

int I_RpcExceptionFilter(DWORD code)
{
    switch (code) {
    case 0x80000002: case 0x80000003: case 0xc0000005: case 0xc000001d:
    case 0xc0000096: case 0xc00000aa: case 0xc00000fd: case 0xc0000194:
        return 0;
    default: return 1;
    }
}

typedef struct {
    const void *descriptor;
    const unsigned char *format;
    const unsigned short *offsets;
    const void *transfer;
    unsigned long long count;
    const void *syntaxes;
} RPC_PROXY_INFO;

/* Explicit primitive handles are the first argument of local IDL calls.
 * Resolve the endpoint before marshalling. Svindows has no RPC endpoint
 * mapper or ALPC server yet. Return the failure to status-returning stubs. */
unsigned long long NdrClientCall3(const RPC_PROXY_INFO *info, DWORD proc, void *result, ...)
{
    if (!info || !info->descriptor || !info->format || !info->offsets) return 1783;
    if (result) return 1764;
    unsigned offset = info->offsets[proc];
    if (offset == 0xffff) return 1745;
    const unsigned char *format = info->format + offset;
    if (format[0]) return 1701;
    unsigned header = (format[1] & 8) ? 10 : 6;
    if (format[header] != 0x32) return 1701;
    va_list args;
    va_start(args, result);
    RPC_BINDING *b = va_arg(args, RPC_BINDING *);
    va_end(args);
    lock_bindings();
    RPC_STATUS status = !*binding_slot(b) ? 1702 :
        (!b->endpoint || !*b->endpoint) ? 1753 : 1722;
    unlock_bindings();
    return status;
}
