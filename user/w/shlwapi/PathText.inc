static unsigned shell_text_length(const WCHAR *text)
{ unsigned n = 0; if (text) while (n < 260 && text[n]) ++n; return n; }

static int shell_trim_character(WCHAR ch, const WCHAR *set)
{
    for (; *set; ++set)
        if (*set == ch) return 1;
    return 0;
}

__declspec(dllexport) int StrTrimW(WCHAR *text, const WCHAR *set)
{
    if (!text || !set) return 0;
    const WCHAR *first = text;
    while (*first && shell_trim_character(*first, set)) ++first;
    const WCHAR *end = first;
    while (*end) ++end;
    while (end > first && shell_trim_character(end[-1], set)) --end;
    if (first == text && !*end) return 0;
    WCHAR *out = text;
    while (first < end) *out++ = *first++;
    *out = 0;
    return 1;
}

__declspec(dllexport) void PathQuoteSpacesW(WCHAR *path)
{
    unsigned length = shell_text_length(path);
    if (length >= 258 || !length || path[0] == '"') return;
    unsigned scan = 0;
    while (scan < length && path[scan] != ' ') ++scan;
    if (scan == length) return;
    for (unsigned i = length; i; --i) path[i] = path[i - 1];
    path[0] = '"';
    path[length + 1] = '"';
    path[length + 2] = 0;
}

__declspec(dllexport) int PathIsRelativeW(const WCHAR *path)
{
    /* A drive-relative path (C:foo) still carries a drive specification. */
    return !path || !*path || (path[0] != '\\' && path[1] != ':');
}

__declspec(dllexport) int PathGetDriveNumberW(const WCHAR *path)
{
    if (!path || !path[0] || path[1] != ':') return -1;
    WCHAR letter = path[0] | 0x20;
    return letter >= 'a' && letter <= 'z' ? letter - 'a' : -1;
}

static int shell_volume_root(const WCHAR *path)
{
    const WCHAR *prefix = L"\\\\?\\volume{";
    for (unsigned i = 0; prefix[i]; ++i) {
        WCHAR ch = path[i];
        if (ch >= 'A' && ch <= 'Z') ch |= 0x20;
        if (ch != prefix[i]) return 0;
    }
    for (unsigned i = 0; i < 36; ++i) {
        WCHAR ch = path[11 + i] | 0x20;
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (ch != '-') return 0;
        } else if ((ch < '0' || ch > '9') && (ch < 'a' || ch > 'f')) {
            return 0;
        }
    }
    return path[47] == '}';
}

static const WCHAR *shell_unc_server(const WCHAR *path)
{
    if (!path || path[0] != '\\' || path[1] != '\\') return 0;
    if (path[2] != '?') return path + 2;
    if (path[3] != '\\' || (path[4] | 32) != 'u' ||
        (path[5] | 32) != 'n' || (path[6] | 32) != 'c' || path[7] != '\\')
        return 0;
    return path + 8;
}

__declspec(dllexport) int PathIsUNCW(const WCHAR *path)
{
    return shell_unc_server(path) != 0;
}

__declspec(dllexport) int PathStripToRootW(WCHAR *path)
{
    if (!path || !*path) return 0;
    const WCHAR *root = shell_unc_server(path);
    if (root) {
        while (*root && *root != '\\') ++root;
        if (*root == '\\' && root[1] && root[1] != '\\') {
            ++root;
            while (*root && *root != '\\') ++root;
        }
    } else if (shell_volume_root(path)) {
        root = path + 48;
        if (*root == '\\') ++root;
    } else {
        root = path;
        if (path[0] == '\\' && path[1] == '\\' && path[2] == '?' && path[3] == '\\')
            root += 4;
        if (PathGetDriveNumberW(root) >= 0) {
            root += 2;
            if (*root == '\\') ++root;
        } else if (root == path && path[0] == '\\') {
            ++root;
        } else {
            *path = 0;
            return 0;
        }
    }
    path[root - path] = 0;
    return 1;
}

__declspec(dllexport) int PathIsRootW(const WCHAR *path)
{
    if (!path || !*path) return 0;
    if (shell_volume_root(path)) return path[48] == '\\' && !path[49];
    if (PathGetDriveNumberW(path) >= 0) return path[2] == '\\' && !path[3];
    if (path[0] != '\\') return 0;
    if (path[1] != '\\') return !path[1];

    const WCHAR *part = path + 2;
    if (*part == '?' && part[1] == '\\') {
        part += 2;
        if (PathGetDriveNumberW(part) >= 0) return part[2] == '\\' && !part[3];
        if ((part[0] | 32) != 'u' || (part[1] | 32) != 'n' ||
            (part[2] | 32) != 'c' || part[3] != '\\') return 0;
        part += 4;
    }
    if (!*part) return 1;
    while (*part && *part != '\\') ++part;
    if (!*part) return 1;
    if (!*++part) return 0;
    while (*part && *part != '\\') ++part;
    return !*part;
}

__declspec(dllexport) int PathRemoveFileSpecW(WCHAR *path)
{
    if (!path || !*path) return 0;
    WCHAR *first = path;
    if (shell_volume_root(path)) first += 48;
    else if (path[0] == '\\' && path[1] == '\\' && path[2] == '?' &&
             path[3] == '\\' && PathGetDriveNumberW(path + 4) >= 0)
        first += 6;
    else if (PathGetDriveNumberW(path) >= 0) first += 2;

    if (*first == '\\') ++first;
    if (first == path + 1 && *first == '\\') {
        ++first;
        if (PathGetDriveNumberW(first) >= 0) first += 2;
        if (*first == '\\' && first[1] && first[1] != '\\') ++first;
    }
    if (!*first) return 0;

    WCHAR *cut = first;
    for (WCHAR *p = first; *p; ++p)
        if (*p == '\\' && p != first) cut = p;
    if (cut > first && cut[-1] == '\\') --cut;
    *cut = 0;
    return 1;
}

__declspec(dllexport) const WCHAR *PathGetArgsW(const WCHAR *path)
{
    if (!path) return 0;
    int quoted = 0;
    for (; *path; ++path) {
        if (*path == ' ' && !quoted) return path + 1;
        if (*path == '"') quoted = !quoted;
    }
    return path;
}

__declspec(dllexport) void PathRemoveArgsW(WCHAR *path)
{
    WCHAR *args = (WCHAR *)PathGetArgsW(path);
    if (args && args > path && args[-1] == ' ') args[-1] = 0;
}

__declspec(dllexport) void PathRemoveBlanksW(WCHAR *path)
{
    if (!path) return;
    WCHAR *out = path;
    while (*path == ' ') ++path;
    const WCHAR *end = path;
    while (*end) ++end;
    while (end > path && end[-1] == ' ') --end;
    while (path < end) *out++ = *path++;
    *out = 0;
}

__declspec(dllexport) void PathUnquoteSpacesW(WCHAR *path)
{
    if (!path || *path != '"') return;
    unsigned length = shell_text_length(path);
    if (length < 2 || length == 260 || path[length - 1] != '"') return;
    for (unsigned i = 1; i + 1 < length; ++i) path[i - 1] = path[i];
    path[length - 2] = 0;
}

__declspec(dllexport) const WCHAR *StrStrW(const WCHAR *text, const WCHAR *find)
{
    if (!text || !find) return 0;
    for (;; ++text) {
        unsigned i = 0;
        while (find[i] && text[i] == find[i]) ++i;
        if (!find[i]) return text;
        if (!*text) return 0;
    }
}

static WCHAR *shell_path_extension(WCHAR *path)
{
    WCHAR *extension = 0, *end = path;
    if (!path) return 0;
    for (; *end; ++end) {
        if (*end == '\\' || *end == '/' || *end == ':') extension = 0;
        else if (*end == '.') extension = end;
    }
    return extension ? extension : end;
}

__declspec(dllexport) WCHAR *PathFindExtensionW(WCHAR *path)
{
    WCHAR *extension = 0;
    if (!path) return 0;
    for (; *path; ++path) {
        if (*path == '\\' || *path == ' ') extension = 0;
        else if (*path == '.') extension = path;
    }
    return extension ? extension : path;
}

__declspec(dllexport) const WCHAR *PathFindFileNameW(const WCHAR *path)
{
    const WCHAR *name = path;
    if (!path) return 0;
    for (; *path; ++path) {
        if ((*path == '\\' || *path == '/' || *path == ':') &&
            path[1] && path[1] != '\\' && path[1] != '/')
            name = path + 1;
    }
    return name;
}
__declspec(dllexport) void PathRemoveExtensionW(WCHAR *path)
{ WCHAR *extension = shell_path_extension(path); if (extension) *extension = 0; }

__declspec(dllexport) void PathStripPathW(WCHAR *path)
{
    if(!path)return;
    WCHAR *base=path;
    for(WCHAR *p=path;*p;p++)if(*p=='\\'||*p=='/'||*p==':')base=p+1;
    if(base!=path){WCHAR *out=path;while((*out++=*base++));}
}

__declspec(dllexport) int PathAddExtensionW(WCHAR *path, const WCHAR *extension)
{
    if (!path) return 0;
    if (!extension) extension = L".exe";
    WCHAR *current = shell_path_extension(path);
    if (*current) return 0;
    unsigned length = shell_text_length(path), added = shell_text_length(extension);
    if (length + added >= 260) return 0;
    for (unsigned i = 0; i <= added; ++i) path[length + i] = extension[i];
    return 1;
}

__declspec(dllexport) int PathAppendW(WCHAR *path, const WCHAR *more)
{
    if (!path || !more) return 0;
    while (*more == '\\' || *more == '/') ++more;
    unsigned length = shell_text_length(path), added = shell_text_length(more);
    unsigned slash = length && added && path[length - 1] != '\\' && path[length - 1] != '/';
    if (length + added + slash >= 260) return 0;
    if (slash) path[length++] = '\\';
    for (unsigned i = 0; i <= added; ++i) path[length + i] = more[i];
    return 1;
}

__declspec(dllexport) WCHAR *PathCombineW(WCHAR *out, const WCHAR *directory,
                                         const WCHAR *file)
{
    if (!out) return 0;
    WCHAR joined[260];
    joined[0] = 0;
    if (!directory && !file) goto invalid;
    if (file && *file && (PathGetDriveNumberW(file) >= 0 || PathIsUNCW(file)))
        directory = 0;
    const WCHAR *first = directory ? directory : file;
    unsigned length = shell_text_length(first);
    if (length == 260) goto invalid;
    for (unsigned i = 0; i <= length; ++i) joined[i] = first[i];
    if (directory && file && *file) {
        if (*file == '\\') PathStripToRootW(joined);
        if (!PathAppendW(joined, file)) goto invalid;
    }

    WCHAR root[260];
    length = shell_text_length(joined);
    for (unsigned i = 0; i <= length; ++i) root[i] = joined[i];
    unsigned used = PathStripToRootW(root) ? shell_text_length(root) : 0;
    unsigned minimum = used;
    for (unsigned i = 0; i < used; ++i) out[i] = joined[i];
    const WCHAR *part = joined + used;
    while (*part) {
        while (*part == '\\') ++part;
        const WCHAR *end = part;
        while (*end && *end != '\\') ++end;
        unsigned count = end - part;
        if (!count) break;
        if (count == 2 && part[0] == '.' && part[1] == '.') {
            while (used > minimum && out[used - 1] != '\\') --used;
            if (used > minimum) --used;
        } else if (count != 1 || part[0] != '.') {
            if (used && out[used - 1] != '\\' && out[used - 1] != ':') out[used++] = '\\';
            for (unsigned i = 0; i < count; ++i) out[used++] = part[i];
        }
        part = end;
    }
    if (!used) out[used++] = '\\';
    out[used] = 0;
    return out;

invalid:
    *out = 0;
    return 0;
}

__declspec(dllexport) WCHAR *StrFormatByteSizeW(long long bytes, WCHAR *out, unsigned capacity)
{
    if (!out || !capacity) return 0;
    const WCHAR *units[] = {L"bytes", L"KB", L"MB", L"GB", L"TB", L"PB", L"EB"};
    unsigned unit = 0;
    unsigned long long value = bytes < 0 ? (unsigned long long)(-(bytes + 1)) + 1 : bytes;
    unsigned long long divisor = 1;
    while (unit < 6 && value / divisor >= 1024) { divisor *= 1024; ++unit; }
    unsigned long long whole = value / divisor;
    unsigned decimals = unit ? (whole < 10 ? 2 : whole < 100 ? 1 : 0) : 0;
    WCHAR text[48], digits[24]; unsigned n = 0, count = 0;
    if (bytes < 0) text[n++] = '-';
    do { digits[count++] = '0' + whole % 10; whole /= 10; } while (whole);
    while (count) text[n++] = digits[--count];
    if (decimals) {
        unsigned long long remainder = value % divisor;
        text[n++] = '.';
        for (unsigned i = 0; i < decimals; ++i) {
            remainder *= 10; /* divisor <= 2^60, so this cannot overflow. */
            text[n++] = '0' + remainder / divisor;
            remainder %= divisor;
        }
    }
    text[n++] = ' ';
    for (unsigned i = 0; units[unit][i]; ++i) text[n++] = units[unit][i];
    if (n >= capacity) { out[0] = 0; return 0; }
    for (unsigned i = 0; i < n; ++i) out[i] = text[i];
    out[n] = 0;
    return out;
}
