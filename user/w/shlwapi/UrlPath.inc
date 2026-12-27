/* URL and file-path conversions follow the Win32 buffer conventions used by
 * Wine's kernelbase/path.c. Length excludes the terminator on success and
 * includes it when the caller's buffer is too small. */
enum {
    URL_ESCAPE_PERCENT = 0x1000,
    URL_UNESCAPE_INPLACE = 0x100000,
    URL_DONT_ESCAPE_EXTRA_INFO = 0x02000000,
    URL_ESCAPE_SPACES_ONLY = 0x04000000,
    URL_DONT_SIMPLIFY = 0x08000000,
    URL_UNESCAPE = 0x10000000,
    URL_ESCAPE_UNSAFE = 0x20000000
};

static int url_alpha(WCHAR ch)
{
    ch |= 32;
    return ch >= 'a' && ch <= 'z';
}

static int url_slash(WCHAR ch) { return ch == '/' || ch == '\\'; }

static const WCHAR *url_scheme_end(const WCHAR *url)
{
    if (!url || !url_alpha(*url)) return 0;
    const WCHAR *p = url + 1;
    while (url_alpha(*p) || (*p >= '0' && *p <= '9') ||
           *p == '+' || *p == '-' || *p == '.') ++p;
    return p > url + 1 && *p == ':' ? p : 0;
}

static int url_prefix(const WCHAR *url, const WCHAR *prefix)
{
    for (; *prefix; ++prefix, ++url)
        if (!*url || ((*url | 32) != (*prefix | 32))) return 0;
    return 1;
}

static int url_drive_path(const WCHAR *path)
{
    return url_alpha(path[0]) && (path[1] == ':' || path[1] == '|');
}

static unsigned long url_length(const WCHAR *text)
{
    const WCHAR *end = text;
    while (*end) ++end;
    return end - text;
}

static long url_copy(const WCHAR *source, unsigned long length,
                     WCHAR *out, unsigned long *capacity)
{
    if (length >= *capacity) {
        *capacity = length + 1;
        return (long)0x80004003u;
    }
    for (unsigned long i = 0; i < length; ++i) out[i] = source[i];
    out[length] = 0;
    *capacity = length;
    return 0;
}

__declspec(dllexport) int PathIsURLW(const WCHAR *url)
{
    return url_scheme_end(url) != 0;
}

__declspec(dllexport) int UrlIsW(const WCHAR *url, unsigned kind)
{
    if (!url) return 0;
    switch (kind) {
    case 0: return PathIsURLW(url);
    case 1:
        return url_prefix(url, L"mailto:") || url_prefix(url, L"javascript:") ||
               url_prefix(url, L"vbscript:") || url_prefix(url, L"shell:") ||
               url_prefix(url, L"about:");
    case 3: return url_prefix(url, L"file:");
    case 5: {
        unsigned long length = url_length(url);
        return length && url_slash(url[length - 1]);
    }
    default: return 0;
    }
}

__declspec(dllexport) const WCHAR *UrlGetLocationW(const WCHAR *url)
{
    const WCHAR *suffix = url_scheme_end(url);
    if (!suffix || url_prefix(url, L"file:")) return 0;
    for (++suffix; *suffix; ++suffix)
        if (*suffix == '#') return suffix;
    return 0;
}

static int url_hex(WCHAR ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    ch |= 32;
    return ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
}

static long url_unescape(WCHAR *url, WCHAR *out, unsigned long *capacity,
                         unsigned long flags, int keep_separators)
{
    int inplace = (flags & URL_UNESCAPE_INPLACE) != 0;
    unsigned long length = 0;
    int decode = 1;
    if (inplace) out = url;
    for (const WCHAR *p = url; *p; ++p) {
        WCHAR ch = *p;
        if ((flags & URL_DONT_ESCAPE_EXTRA_INFO) && (ch == '?' || ch == '#'))
            decode = 0;
        if (decode && ch == '%' && p[1] && p[2]) {
            int hi = url_hex(p[1]), lo = url_hex(p[2]);
            if (hi >= 0 && lo >= 0) {
                WCHAR value = (WCHAR)((hi << 4) + lo);
                if (!keep_separators || (value != '?' && value != '#')) {
                    ch = value;
                    p += 2;
                }
            }
        }
        if (inplace || length < *capacity) out[length] = ch;
        ++length;
    }
    if (inplace) {
        out[length] = 0;
        return 0;
    }
    if (length >= *capacity) {
        *capacity = length + 1;
        return (long)0x80004003u;
    }
    out[length] = 0;
    *capacity = length;
    return 0;
}

__declspec(dllexport) long UrlUnescapeW(WCHAR *url, WCHAR *out, unsigned long *capacity,
                                        unsigned long flags)
{
    if (!url || (!(flags & URL_UNESCAPE_INPLACE) && (!out || !capacity)))
        return (long)0x80070057u;
    if (flags & ~(URL_UNESCAPE_INPLACE | URL_DONT_ESCAPE_EXTRA_INFO))
        return (long)0x80004001u;
    return url_unescape(url, out, capacity, flags, 0);
}

__declspec(dllimport) void *GetProcessHeap(void);
__declspec(dllimport) void *HeapAlloc(void *, unsigned long, unsigned long long);
__declspec(dllimport) int HeapFree(void *, unsigned long, void *);

__declspec(dllexport) long PathCreateFromUrlW(const WCHAR *url, WCHAR *path,
                                             unsigned long *capacity, unsigned long reserved)
{
    (void)reserved;
    if (!url || !path || !capacity || !*capacity || !url_prefix(url, L"file:"))
        return (long)0x80070057u;
    const WCHAR *start = url + 5;
    const WCHAR *source = start;
    while (url_slash(*source)) ++source;
    unsigned long slash_count = source - start;
    int decode = slash_count != 4;
    int unc = 0;
    if (slash_count == 2 && url_prefix(source, L"localhost") && url_slash(source[9])) {
        source += 10;
    } else if (slash_count == 2 && url_drive_path(source)) {
        decode = 0;
    } else if (slash_count == 2 || slash_count >= 4) {
        unc = !url_drive_path(source);
    } else if (slash_count && !url_drive_path(source)) {
        --source;
    }

    void *heap = GetProcessHeap();
    WCHAR *scratch = HeapAlloc(heap, 0, (url_length(source) + 3ULL) * sizeof(WCHAR));
    if (!scratch) return (long)0x8007000eu;
    WCHAR *end = scratch;
    if (unc) { *end++ = '\\'; *end++ = '\\'; }
    while (*source) {
        WCHAR ch = *source++;
        *end++ = ch == '/' ? '\\' : ch;
    }
    *end = 0;
    if (url_drive_path(scratch)) scratch[1] = ':';
    if (decode) url_unescape(scratch, 0, 0, URL_UNESCAPE_INPLACE, 0);
    long result = url_copy(scratch, url_length(scratch), path, capacity);
    HeapFree(heap, 0, scratch);
    return result;
}

static int url_unsafe(WCHAR ch)
{
    return ch <= ' ' || ch == 127 || ch == '"' || ch == '<' || ch == '>' ||
           ch == '{' || ch == '}' || ch == '|' || ch == '^' || ch == '`' ||
           ch == '[' || ch == ']' || ch == '\'';
}

static long url_escape_copy(const WCHAR *source, WCHAR *out, unsigned long *capacity,
                            unsigned long flags, int file_path)
{
    static const WCHAR hex[] = L"0123456789ABCDEF";
    unsigned long len = 0;
    int escape = 1;
    for (; *source; ++source) {
        WCHAR ch = *source;
        if (file_path && ch == '\\') ch = '/';
        if (!file_path && (ch == '?' || ch == '#') && (flags & URL_DONT_ESCAPE_EXTRA_INFO))
            escape = 0;
        int encoded = escape && ((flags & URL_ESCAPE_SPACES_ONLY) ? ch == ' ' :
            ((flags & URL_ESCAPE_UNSAFE) && url_unsafe(ch)) ||
            ((flags & URL_ESCAPE_PERCENT) && ch == '%') ||
            (file_path && (ch == '?' || ch == '#')));
        if (encoded) {
            if (len + 3 < *capacity) {
                out[len] = '%'; out[len + 1] = hex[(ch >> 4) & 15]; out[len + 2] = hex[ch & 15];
            }
            len += 3;
        } else {
            if (len < *capacity) out[len] = ch;
            ++len;
        }
    }
    if (len >= *capacity) {
        *capacity = len + 1;
        return (long)0x80004003u;
    }
    out[len] = 0;
    *capacity = len;
    return 0;
}

__declspec(dllexport) long UrlCreateFromPathW(const WCHAR *path, WCHAR *url,
                                             unsigned long *capacity, unsigned long reserved)
{
    if (!path || !url || !capacity || reserved) return (long)0x80070057u;
    if (PathIsURLW(path)) {
        long result = url_copy(path, url_length(path), url, capacity);
        return result ? result : 1;
    }
    void *heap = GetProcessHeap();
    WCHAR *work = HeapAlloc(heap, 0, (url_length(path) + 9ULL) * sizeof(WCHAR));
    if (!work) return (long)0x8007000eu;
    const WCHAR *prefix = url_drive_path(path) ? L"file:///" : L"file:";
    WCHAR *dst = work;
    while (*prefix) *dst++ = *prefix++;
    while ((*dst++ = *path++)) {}
    long result = url_escape_copy(work, url, capacity, URL_ESCAPE_UNSAFE | URL_ESCAPE_PERCENT, 1);
    HeapFree(heap, 0, work);
    return result;
}

static void url_simplify_path(WCHAR *path)
{
    WCHAR *out = path;
    const WCHAR *part = path;
    int rooted = *part == '/';
    if (rooted) *out++ = *part++;
    if (part[0] == '.' && (part[1] == '/' ||
                          (part[1] == '.' && part[2] == '/')))
        return;
    while (*part && *part != '#' && *part != '?') {
        const WCHAR *end = part;
        while (*end && *end != '/' && *end != '#' && *end != '?') ++end;
        unsigned long length = end - part;
        int parent_segment = length == 2 && part[0] == '.' && part[1] == '.';
        int current_segment = length == 1 && part[0] == '.';
        if (parent_segment && out > path + rooted) {
            WCHAR *previous = out - 1;
            while (previous > path + rooted && previous[-1] != '/') --previous;
            if (out - previous != 3 || previous[0] != '.' || previous[1] != '.') {
                out = previous;
                part = end + (*end == '/');
                continue;
            }
        }
        if (!current_segment && (!parent_segment || !rooted)) {
            for (const WCHAR *p = part; p < end; ++p) *out++ = *p;
            if (*end == '/') *out++ = '/';
        }
        part = end + (*end == '/');
    }
    while ((*out++ = *part++)) {}
}

__declspec(dllexport) long UrlCanonicalizeW(const WCHAR *url, WCHAR *out,
                                            unsigned long *capacity, unsigned long flags)
{
    if (!url || !out || !capacity || !*capacity) return (long)0x80070057u;
    if (flags & ~(URL_UNESCAPE | URL_DONT_SIMPLIFY | URL_ESCAPE_PERCENT |
                  URL_ESCAPE_UNSAFE | URL_ESCAPE_SPACES_ONLY | URL_DONT_ESCAPE_EXTRA_INFO))
        return (long)0x80004001u;
    while (*url && *url <= ' ') ++url;
    unsigned long length = url_length(url);
    while (length && url[length - 1] <= ' ') --length;
    void *heap = GetProcessHeap();
    WCHAR *work = HeapAlloc(heap, 0, (length + 1ULL) * sizeof(WCHAR));
    if (!work) return (long)0x8007000eu;
    WCHAR *dst = work;
    for (unsigned long i = 0; i < length; ++i)
        if (url[i] != '\t' && url[i] != '\n' && url[i] != '\r') *dst++ = url[i];
    *dst = 0;
    WCHAR *scheme = (WCHAR *)url_scheme_end(work);
    WCHAR *path = scheme ? scheme + 1 : work;
    if (scheme) {
        for (WCHAR *p = work; p < scheme; ++p)
            if (url_alpha(*p)) *p |= 32;
        if (path[0] == '/' && path[1] == '/') {
            path += 2;
            while (*path && *path != '/' && *path != '#' && *path != '?') ++path;
        }
    }
    if (!(flags & URL_DONT_SIMPLIFY) && (!scheme || *path == '/'))
        url_simplify_path(path);
    if (flags & URL_UNESCAPE) url_unescape(work, 0, 0, URL_UNESCAPE_INPLACE, 1);
    long result = url_escape_copy(work, out, capacity, flags, 0);
    HeapFree(heap, 0, work);
    return result;
}

/* ParseURL returns spans into the caller's buffer, including for unknown
 * schemes. Scheme numbers follow URL_SCHEME in Wine's shlwapi.h. */
typedef struct {
    unsigned size;
    const void *protocol;
    unsigned protocol_len;
    const void *suffix;
    unsigned suffix_len, scheme;
} SHELL_PARSED_URL;

static WCHAR url_unit(const void *s, unsigned index, int wide)
{
    return wide ? ((const WCHAR *)s)[index] : ((const unsigned char *)s)[index];
}

static long parse_url(const void *s, SHELL_PARSED_URL *result, int wide)
{
    static const char *const names[] = {
        "", "ftp", "http", "gopher", "mailto", "news", "nntp", "telnet",
        "wais", "file", "mk", "https", "shell", "snews", "local",
        "javascript", "vbscript", "about", "res"
    };
    if (!result || result->size != sizeof(*result) || !s) return (long)0x80070057u;
    unsigned n = 0;
    for (;;) {
        WCHAR c = url_unit(s, n, wide);
        if (c == ':' && n > 1) break;
        if (!url_alpha(c) && !(c >= '0' && c <= '9') && c != '+' && c != '-' && c != '.') {
            result->protocol = 0;
            return (long)0x80041001u;
        }
        ++n;
    }
    result->protocol = s;
    result->protocol_len = n;
    result->suffix = (const unsigned char *)s + (n + 1) * (wide ? sizeof(WCHAR) : 1);
    unsigned length = 0;
    while (url_unit(result->suffix, length, wide)) ++length;
    result->suffix_len = length;
    result->scheme = 0;
    for (unsigned i = 1; i < sizeof(names) / sizeof(*names); ++i) {
        unsigned j = 0;
        while (j < n && names[i][j] && (url_unit(s, j, wide) | 32) == names[i][j]) ++j;
        if (j == n && !names[i][j]) {
            result->scheme = i;
            break;
        }
    }
    return 0;
}

long ParseURLA(const char *s, SHELL_PARSED_URL *result) { return parse_url(s, result, 0); }
long ParseURLW(const WCHAR *s, SHELL_PARSED_URL *result) { return parse_url(s, result, 1); }
