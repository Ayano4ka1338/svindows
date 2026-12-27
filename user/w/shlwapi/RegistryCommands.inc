#define SHELL_CURRENT_USER ((void *)0x80000001ull)
#define SHELL_PATH_CAPACITY 260
#define SHELL_LOCAL_MACHINE ((void *)0x80000002ull)

__declspec(dllimport) long RegGetValueW(void *, const WCHAR *, const WCHAR *,
    unsigned long, unsigned long *, void *, unsigned long *);
__declspec(dllimport) long RegOpenKeyExW(void *, const WCHAR *, unsigned long,
    unsigned long, void **);
__declspec(dllimport) long RegCreateKeyExW(void *, const WCHAR *, unsigned long,
    WCHAR *, unsigned long, unsigned long, void *, void **, unsigned long *);
__declspec(dllimport) long RegCloseKey(void *);
__declspec(dllimport) long RegDeleteKeyW(void *, const WCHAR *);
__declspec(dllimport) long RegDeleteValueW(void *, const WCHAR *);
__declspec(dllimport) long RegSetKeyValueW(void *, const WCHAR *, const WCHAR *,
    unsigned long, const void *, unsigned long);
__declspec(dllimport) long RegEnumKeyExW(void *, unsigned long, WCHAR *,
    unsigned long *, unsigned long *, WCHAR *, unsigned long *, void *);
__declspec(dllimport) unsigned long ExpandEnvironmentStringsW(const WCHAR *,
    WCHAR *, unsigned long);
__declspec(dllimport) unsigned long GetLastError(void);
__declspec(dllimport) void SetLastError(unsigned long);
__declspec(dllimport) int CloseHandle(void *);

typedef struct {
    void *Process, *Thread;
    unsigned long ProcessId, ThreadId;
} SHELL_PROCESS_INFORMATION;

__declspec(dllimport) int CreateProcessW(const WCHAR *, WCHAR *, void *, void *,
    int, unsigned long, void *, const WCHAR *, void *, SHELL_PROCESS_INFORMATION *);

static long shell_delete_key(void *root, const WCHAR *key, unsigned depth)
{
    if (depth == 64) return 206;
    void *opened;
    long status = RegOpenKeyExW(root, key, 0, 0x20019, &opened); /* KEY_READ */
    if (status) return status;
    for (;;) {
        WCHAR child[SHELL_PATH_CAPACITY];
        unsigned long capacity = SHELL_PATH_CAPACITY;
        status = RegEnumKeyExW(opened, 0, child, &capacity, 0, 0, 0, 0);
        if (status) break;
        status = shell_delete_key(opened, child, depth + 1);
        if (status) break;
    }
    RegCloseKey(opened);
    return status == 259 ? RegDeleteKeyW(root, key) : status;
}

__declspec(dllexport) long SHDeleteKeyW(void *root, const WCHAR *key)
{
    return key && *key ? shell_delete_key(root, key, 0) : 87;
}

__declspec(dllexport) long SHDeleteValueW(void *root, const WCHAR *key, const WCHAR *name)
{
    if (!key || !*key) return RegDeleteValueW(root, name);
    void *opened;
    long status = RegOpenKeyExW(root, key, 0, 2 /* KEY_SET_VALUE */, &opened);
    if (status) return status;
    status = RegDeleteValueW(opened, name);
    RegCloseKey(opened);
    return status;
}

__declspec(dllexport) long SHGetValueW(void *root, const WCHAR *key,
    const WCHAR *name, unsigned long *type, void *data, unsigned long *size)
{
    return RegGetValueW(root, key, name, 0xffff, type, data, size);
}

void *SHGetShellKeyEx(unsigned shell_key, const WCHAR *subkey, int create,
    unsigned long access)
{
    if (shell_key != 1) {
        SetLastError(87);
        return 0;
    }

    WCHAR path[SHELL_PATH_CAPACITY];
    path[0] = 0;
    if (!PathAppendW(path, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer") ||
        (subkey && !PathAppendW(path, subkey))) {
        SetLastError(206);
        return 0;
    }
    if (shell_text_length(path) > 237) {
        SetLastError(206);
        return 0;
    }
    void *opened = 0;
    long status = create ? RegCreateKeyExW(SHELL_CURRENT_USER, path, 0, 0, 0,
                                          access, 0, &opened, 0) :
                           RegOpenKeyExW(SHELL_CURRENT_USER, path, 0, access, &opened);
    if (status) SetLastError((unsigned long)status);
    return status ? 0 : opened;
}

static long shell_registry_string(void *root, const WCHAR *key, WCHAR *out)
{
    /* Reserve space for the predefined-root prefix in Advapi32. */
    if (shell_text_length(key) > 237) return 206;
    WCHAR raw[SHELL_PATH_CAPACITY];
    unsigned long type, bytes = sizeof(raw);
    long status = RegGetValueW(root, key, 0, 0x6, &type, raw, &bytes);
    if (status) return status;
    if (type != 1 && type != 2) return 1630; /* ERROR_UNSUPPORTED_TYPE */
    if (!bytes || bytes > sizeof(raw) || (bytes % sizeof(WCHAR))) return 13;
    unsigned count = (unsigned)(bytes / sizeof(WCHAR));
    if (raw[count - 1]) {
        if (count == SHELL_PATH_CAPACITY) return 234;
        raw[count++] = 0;
    }
    if (!raw[0]) return 2;
    if (type == 1) {
        for (unsigned i = 0; i < count; ++i) out[i] = raw[i];
        return 0;
    }
    unsigned long length = ExpandEnvironmentStringsW(raw, out, SHELL_PATH_CAPACITY);
    if (!length) return (long)GetLastError();
    return length > SHELL_PATH_CAPACITY ? 234 : 0;
}

static long shell_class_string(const WCHAR *key, WCHAR *out)
{
    WCHAR path[SHELL_PATH_CAPACITY];
    path[0] = 0;
    if (!PathAppendW(path, L"Software\\Classes") || !PathAppendW(path, key)) return 206;
    long status = shell_registry_string(SHELL_CURRENT_USER, path, out);
    if (status == 2) status = shell_registry_string(SHELL_LOCAL_MACHINE, path, out);
    return status;
}

static long shell_association_class(const WCHAR *association, WCHAR *key)
{
    if (!association || !*association) return 87;
    if (!PathIsFileSpecW(association)) return 123;
    if (*association == '.') return shell_class_string(association, key);
    unsigned length = shell_text_length(association);
    if (length == SHELL_PATH_CAPACITY) return 206;
    for (unsigned i = 0; i <= length; ++i) key[i] = association[i];
    return 0;
}

static long shell_registry_hresult(long error)
{
    return error > 0 ? (long)(0x80070000u | ((unsigned long)error & 0xffff)) : error;
}

static long shell_registry_user_value(const WCHAR *key, const WCHAR *name,
    unsigned long flags, unsigned long *type, void *data, unsigned long *size,
    int ignore_user)
{
    unsigned long capacity = *size;
    if (!ignore_user) {
        long status = RegGetValueW(SHELL_CURRENT_USER, key, name, flags, type, data, size);
        if (status != 2) return status;
        *size = capacity;
    }
    return RegGetValueW(SHELL_LOCAL_MACHINE, key, name, flags, type, data, size);
}

__declspec(dllexport) long SHRegGetUSValueW(const WCHAR *key, const WCHAR *name,
    unsigned long *type, void *data, unsigned long *size, int ignore_user,
    const void *fallback, unsigned long fallback_size)
{
    if (!size) return 87;
    unsigned long capacity = *size;
    long status = shell_registry_user_value(key, name, 0xffff, type, data, size, ignore_user);
    if (status != 2 || !fallback) return status;
    *size = fallback_size;
    if (!data) return 0;
    if (capacity < fallback_size) return 234;
    for (unsigned long i = 0; i < fallback_size; ++i)
        ((unsigned char *)data)[i] = ((const unsigned char *)fallback)[i];
    return 0;
}

long SHRegGetValueFromHKCUHKLM(const WCHAR *key, const WCHAR *name,
    unsigned long flags, unsigned long *type, void *data, unsigned long *size)
{
    if (!size) return 87;
    return shell_registry_user_value(key, name, flags, type, data, size, 0);
}

long SHRegSetValue(void *root, const WCHAR *key, const WCHAR *name,
    unsigned long flags, unsigned long type, const void *data, unsigned long size)
{
    unsigned long type_mask = type <= 4 ? 1ul << type :
        type == 7 ? 0x20 : type == 11 ? 0x40 : 0;
    unsigned long allowed = flags & 0xffff;
    if (allowed && allowed != 0xffff && !(allowed & type_mask))
        return 1630; /* ERROR_UNSUPPORTED_TYPE */
    return RegSetKeyValueW(root, key, name, type, data, size);
}

int SHRegGetBoolValueFromHKCUHKLM(const WCHAR *key, const WCHAR *name, int fallback)
{
    unsigned long value, type, size = sizeof(value);
    long status = SHRegGetValueFromHKCUHKLM(key, name, 0x10, &type, &value, &size);
    if (status || type != 4 || size != sizeof(value)) return fallback;
    return value != 0;
}

__declspec(dllexport) int SHRegGetBoolUSValueW(const WCHAR *key, const WCHAR *name,
    int ignore_user, int fallback)
{
    unsigned long value, type, size = sizeof(value);
    long status = shell_registry_user_value(key, name, 0x10, &type, &value,
                                            &size, ignore_user);
    if (status || type != 4 || size != sizeof(value)) return fallback;
    return value != 0;
}

static long shell_command_executable(const WCHAR *command, WCHAR *executable)
{
    while (*command == ' ' || *command == '\t') ++command;
    int quoted = *command == '"';
    if (quoted) ++command;
    unsigned length = 0;
    while (*command && (quoted ? *command != '"' : (*command != ' ' && *command != '\t'))) {
        if (length + 1 == SHELL_PATH_CAPACITY) return 206;
        executable[length++] = *command++;
    }
    executable[length] = 0;
    return !length || (quoted && *command != '"') ? 123 : 0;
}

long SHRunIndirectRegClientCommand(void *owner, const WCHAR *client_type)
{
    (void)owner;
    if (!client_type || !*client_type || !PathIsFileSpecW(client_type))
        return shell_registry_hresult(87);
    WCHAR key[SHELL_PATH_CAPACITY];
    WCHAR client[SHELL_PATH_CAPACITY], command[SHELL_PATH_CAPACITY];
    key[0] = 0;
    if (!PathAppendW(key, L"Software\\Clients") || !PathAppendW(key, client_type))
        return shell_registry_hresult(206);

    long status = shell_registry_string(SHELL_LOCAL_MACHINE, key, client);
    if (status) return shell_registry_hresult(status);
    if (!PathIsFileSpecW(client)) return shell_registry_hresult(123);
    if (!PathAppendW(key, client) || !PathAppendW(key, L"shell\\open\\command"))
        return shell_registry_hresult(206);
    status = shell_registry_string(SHELL_LOCAL_MACHINE, key, command);
    if (status) return shell_registry_hresult(status);

    WCHAR executable[SHELL_PATH_CAPACITY], resolved[SHELL_PATH_CAPACITY];
    status = shell_command_executable(command, executable);
    if (status) return shell_registry_hresult(status);
    if (!PathSearchAndQualifyW(executable, resolved, SHELL_PATH_CAPACITY))
        return shell_registry_hresult(2);

    SHELL_PROCESS_INFORMATION child;
    if (!CreateProcessW(resolved, command, 0, 0, 0, 0, 0, 0, 0, &child))
        return shell_registry_hresult((long)GetLastError());
    if (child.Thread) CloseHandle(child.Thread);
    CloseHandle(child.Process);
    return 0;
}

__declspec(dllexport) long AssocQueryStringW(unsigned long flags,
    unsigned kind, const WCHAR *association, const WCHAR *verb,
    WCHAR *out, unsigned long *capacity)
{
    enum { Command = 1, Executable = 2, NoTruncate = 0x20, Verify = 0x40 };
    if (!capacity) return shell_registry_hresult(87);
    if ((kind != Command && kind != Executable) || (flags & ~(NoTruncate | Verify)))
        return (long)0x80004001u;
    if (verb && !PathIsFileSpecW(verb))
        return shell_registry_hresult(123);

    WCHAR key[SHELL_PATH_CAPACITY], command[SHELL_PATH_CAPACITY];
    long status = shell_association_class(association, key);
    if (status) return shell_registry_hresult(status);
    if (!PathIsFileSpecW(key) || !PathAppendW(key, L"shell") ||
        !PathAppendW(key, verb && *verb ? verb : L"open") ||
        !PathAppendW(key, L"command"))
        return shell_registry_hresult(123);
    status = shell_class_string(key, command);
    if (status) return shell_registry_hresult(status);

    WCHAR executable[SHELL_PATH_CAPACITY], resolved[SHELL_PATH_CAPACITY];
    const WCHAR *value = command;
    if (kind == Executable || (flags & Verify)) {
        status = shell_command_executable(command, executable);
        if (status) return shell_registry_hresult(status);
        int found = PathSearchAndQualifyW(executable, resolved, SHELL_PATH_CAPACITY) &&
                    PathFileExistsW(resolved);
        if ((flags & Verify) && !found) return shell_registry_hresult(2);
        if (kind == Executable) value = found ? resolved : executable;
    }

    unsigned long available = *capacity;
    unsigned long needed = shell_text_length(value) + 1;
    *capacity = needed;
    if (!out) return 1; /* S_FALSE */
    if (available < needed && (flags & NoTruncate)) return (long)0x80004003u;
    if (available) {
        unsigned long copied = available < needed ? available - 1 : needed - 1;
        for (unsigned long i = 0; i < copied; ++i) out[i] = value[i];
        out[copied] = 0;
    }
    return available < needed ? shell_registry_hresult(122) : 0;
}

__declspec(dllexport) long AssocQueryKeyW(unsigned long flags, unsigned kind,
    const WCHAR *association, const WCHAR *verb, void **out)
{
    enum { ShellExecClass = 1, App = 2, Class = 3, Verify = 0x40 };
    if (!out) return shell_registry_hresult(87);
    *out = 0;
    if (flags & ~Verify || kind < ShellExecClass || kind > Class)
        return (long)0x80004001u;

    WCHAR key[SHELL_PATH_CAPACITY], path[SHELL_PATH_CAPACITY];
    long status = shell_association_class(association, key);
    if (status) return shell_registry_hresult(status);
    if (!PathIsFileSpecW(key) || (verb && !PathIsFileSpecW(verb)))
        return shell_registry_hresult(123);
    if (kind == ShellExecClass && (!PathAppendW(key, L"shell") ||
        !PathAppendW(key, verb && *verb ? verb : L"open")))
        return shell_registry_hresult(206);
    if (kind == App && !PathAppendW(key, L"Application"))
        return shell_registry_hresult(206);
    path[0] = 0;
    if (!PathAppendW(path, L"Software\\Classes") ||
        !PathAppendW(path, key) || shell_text_length(path) > 237)
        return shell_registry_hresult(206);

    status = RegOpenKeyExW(SHELL_CURRENT_USER, path, 0, 0x20019, out);
    if (status == 2) status = RegOpenKeyExW(SHELL_LOCAL_MACHINE, path, 0, 0x20019, out);
    return shell_registry_hresult(status);
}
