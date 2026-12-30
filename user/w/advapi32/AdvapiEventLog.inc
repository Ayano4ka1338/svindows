/* Local event sources write to the system diagnostic stream. Source IDs
 * include a generation so closing and reopening a slot invalidates old IDs. */
extern LONG NtDisplayString(const char *);
typedef struct { DWORD id; char name[256]; } SV_EVENT_SOURCE;
static SV_EVENT_SOURCE sources[32];
static DWORD source_serial, source_lock;

static void lock_sources(void)
{
    while (__atomic_exchange_n(&source_lock,1,__ATOMIC_ACQUIRE)) __builtin_ia32_pause();
}
static void unlock_sources(void) { __atomic_store_n(&source_lock,0,__ATOMIC_RELEASE); }

__declspec(dllexport) HANDLE RegisterEventSourceW(const WCHAR *server, const WCHAR *name)
{
    if (server && *server) { SetLastError(53); return 0; }
    if (!name || !*name) { SetLastError(87); return 0; }
    unsigned n = 0;
    while (name[n] && n < 255) ++n;
    if (name[n]) { SetLastError(87); return 0; }
    lock_sources();
    for (unsigned i = 0; i < 32; ++i) {
        SV_EVENT_SOURCE *src = &sources[i];
        if (src->id) continue;
        for (unsigned k = 0; k < n; ++k)
            src->name[k] = name[k] < 128 ? name[k] : '?';
        src->name[n] = 0;
        DWORD id = src->id = 0x40000000u | ((++source_serial & 0x1ffffffu) << 5) | i;
        unlock_sources();
        return (HANDLE)(ULONGLONG)id;
    }
    unlock_sources();
    SetLastError(8);
    return 0;
}

static int event_source(HANDLE handle, char *out)
{
    ULONGLONG id = (ULONGLONG)handle;
    SV_EVENT_SOURCE *src = &sources[id & 31];
    lock_sources();
    int valid = id && src->id == id;
    if (valid && out) {
        unsigned i = 0;
        do { out[i] = src->name[i]; } while (src->name[i++]);
    } else if (valid) src->id = 0;
    unlock_sources();
    if (!valid) SetLastError(6);
    return valid;
}

__declspec(dllexport) int DeregisterEventSource(HANDLE handle)
{
    return event_source(handle,0);
}

static char event_hex(unsigned value) { return "0123456789abcdef"[value & 15]; }

__declspec(dllexport) int ReportEventW(HANDLE handle, unsigned short type,
    unsigned short category, DWORD event, const void *sid, unsigned short count,
    DWORD bytes, const WCHAR *const *strings, const BYTE *data)
{
    (void)sid;
    if ((count && !strings) || (bytes && !data)) { SetLastError(87); return 0; }
    char line[768] = "[event] ";
    if (!event_source(handle,line+8)) return 0;
    unsigned n = 8;
    while (line[n]) ++n;
    DWORD fields[] = {type,category,event};
    for (unsigned i = 0; i < 3; ++i) {
        line[n++] = ' ';
        for (int j = 28; j >= 0; j -= 4) line[n++] = event_hex(fields[i] >> j);
    }
    for (unsigned i = 0; i < count && n < sizeof(line)-1; ++i) {
        line[n++] = ' ';
        const WCHAR *s = strings[i];
        while (s && *s && n < sizeof(line)-1) {
            line[n++] = *s < 128 ? *s : '?';
            ++s;
        }
    }
    for (DWORD i = 0; i < bytes && n+3 < sizeof(line); ++i) {
        line[n++] = ' ';
        line[n++] = event_hex(data[i] >> 4);
        line[n++] = event_hex(data[i]);
    }
    line[n] = 0;
    return NtDisplayString(line) >= 0;
}
