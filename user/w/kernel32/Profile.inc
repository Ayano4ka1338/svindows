/* Read and write legacy Win32 INI profile files. */
__declspec(dllexport) DWORD GetTempPathW(DWORD capacity, WCHAR *buffer);
typedef struct _PROFILE_TEXT {
    const BYTE *Bytes;
    DWORD Units;
    BOOL Utf16;
    DWORD Skip;
} PROFILE_TEXT;

static WCHAR profile_unit(const PROFILE_TEXT *text, DWORD index)
{
    if (index >= text->Units) return 0;
    if (text->Utf16)
        return (WCHAR)(text->Bytes[index * 2] |
                       ((WORD)text->Bytes[index * 2 + 1] << 8));
    return text->Bytes[index];
}

static WCHAR profile_fold(WCHAR value)
{
    return value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value;
}

static BOOL profile_equal(const PROFILE_TEXT *text, DWORD begin, DWORD end,
                          const WCHAR *wanted)
{
    if (!wanted) return 0;
    DWORD i = 0;
    while (begin + i < end && wanted[i]) {
        if (profile_fold(profile_unit(text, begin + i)) !=
            profile_fold(wanted[i])) return 0;
        i++;
    }
    return begin + i == end && !wanted[i];
}

static BOOL profile_space(WCHAR value)
{
    return value == ' ' || value == '\t';
}

static void profile_trim(const PROFILE_TEXT *text, DWORD *begin, DWORD *end)
{
    while (*begin < *end && profile_space(profile_unit(text, *begin)))
        ++*begin;
    while (*end > *begin && profile_space(profile_unit(text, *end - 1)))
        --*end;
}

static DWORD profile_single(WCHAR *output, DWORD capacity,
                            const PROFILE_TEXT *text, DWORD begin, DWORD end,
                            const WCHAR *fallback)
{
    if (!output || !capacity) return 0;
    DWORD length = 0;
    if (text) {
        if (end > begin + 1 && profile_unit(text, begin) == '"' &&
            profile_unit(text, end - 1) == '"') { begin++; end--; }
        for (DWORD i = begin; i < end && length + 1 < capacity; i++)
            output[length++] = profile_unit(text, i);
    } else if (fallback) {
        while (fallback[length] && length + 1 < capacity) {
            output[length] = fallback[length];
            length++;
        }
    }
    output[length] = 0;
    return length;
}

static void profile_append(WCHAR *output, DWORD capacity, DWORD *used,
                           const PROFILE_TEXT *text, DWORD begin, DWORD end)
{
    /* Reserve two terminators for the MULTI_SZ result. */
    if (capacity < 2) return;
    for (DWORD i = begin; i < end && *used + 2 < capacity; i++)
        output[(*used)++] = profile_unit(text, i);
    if (*used + 2 <= capacity) output[(*used)++] = 0;
}

__declspec(dllexport) DWORD GetPrivateProfileStringW(
    const WCHAR *section, const WCHAR *key, const WCHAR *fallback,
    WCHAR *output, DWORD capacity, const WCHAR *filename)
{
    if (!output || !capacity || !filename) {
        SetLastError(87);
        return 0;
    }
    output[0] = 0;
    if (capacity > 1) output[1] = 0;

    WCHAR path[260];
    DWORD length = 0;
    BOOL absolute = (filename[0] && filename[1] == ':') ||
                    filename[0] == '\\' || filename[0] == '/';
    if (!absolute) {
        static const WCHAR prefix[] = {'C',':','\\','W','I','N','D','O','W','S','\\',0};
        while (prefix[length]) { path[length] = prefix[length]; length++; }
    }
    for (DWORD i = 0; filename[i]; i++) {
        if (length + 1 >= 260) { SetLastError(206); return 0; }
        path[length++] = filename[i];
    }
    path[length] = 0;
    HANDLE file = CreateFileW(path, 0x80000000u, 7, 0, 3, 0, 0);
    if (file == NT_INVALID_HANDLE)
        return section && key ? profile_single(output, capacity, 0, 0, 0,
                                                fallback) : 0;
    DWORD high = 0, size = GetFileSize(file, &high);
    if (high || size > 1024 * 1024) {
        CloseHandle(file);
        SetLastError(ERROR_INVALID_DATA);
        return 0;
    }
    BYTE *bytes = (BYTE *)HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
    DWORD read = 0;
    BOOL ok = bytes && ReadFile(file, bytes, size, &read, 0) && read == size;
    CloseHandle(file);
    if (!ok) {
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
        SetLastError(bytes ? ERROR_INVALID_DATA : 8);
        return 0;
    }
    PROFILE_TEXT text = {bytes, size, 0, 0};
    if (size >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) {
        text.Utf16 = 1;
        text.Units = size / 2;
        text.Skip = 1;
    } else if (size >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb &&
               bytes[2] == 0xbf) text.Skip = 3;

    BOOL in_section = 0;
    DWORD used = 0;
    BOOL enumerate = !section || !key;
    DWORD result = 0;
    for (DWORD pos = text.Skip; pos < text.Units; ) {
        DWORD begin = pos;
        while (pos < text.Units && profile_unit(&text, pos) != '\r' &&
               profile_unit(&text, pos) != '\n') pos++;
        DWORD end = pos;
        while (pos < text.Units && (profile_unit(&text, pos) == '\r' ||
               profile_unit(&text, pos) == '\n')) pos++;
        profile_trim(&text, &begin, &end);
        if (begin == end || profile_unit(&text, begin) == ';' ||
            profile_unit(&text, begin) == '#') continue;
        if (profile_unit(&text, begin) == '[') {
            DWORD close = begin + 1;
            while (close < end && profile_unit(&text, close) != ']') close++;
            if (close == end) { in_section = 0; continue; }
            DWORD name_begin = begin + 1, name_end = close;
            profile_trim(&text, &name_begin, &name_end);
            in_section = profile_equal(&text, name_begin, name_end, section);
            if (!section) profile_append(output, capacity, &used, &text,
                                         name_begin, name_end);
            continue;
        }
        if (!section || !in_section) continue;
        DWORD equals = begin;
        while (equals < end && profile_unit(&text, equals) != '=') equals++;
        if (equals == end) continue;
        DWORD name_begin = begin, name_end = equals;
        DWORD value_begin = equals + 1, value_end = end;
        profile_trim(&text, &name_begin, &name_end);
        profile_trim(&text, &value_begin, &value_end);
        if (!key) {
            profile_append(output, capacity, &used, &text,
                           name_begin, name_end);
        } else if (profile_equal(&text, name_begin, name_end, key)) {
            result = profile_single(output, capacity, &text, value_begin,
                                    value_end, 0);
            HeapFree(GetProcessHeap(), 0, bytes);
            return result;
        }
    }
    if (enumerate) {
        if (capacity > 1) output[used < capacity ? used : capacity - 1] = 0;
        result = used ? used - 1 : 0;
    } else {
        result = profile_single(output, capacity, 0, 0, 0, fallback);
    }
    HeapFree(GetProcessHeap(), 0, bytes);
    return result;
}

__declspec(dllexport) DWORD GetProfileStringW(const WCHAR *section,
        const WCHAR *key, const WCHAR *fallback, WCHAR *output,
        DWORD capacity)
{
    static const WCHAR filename[] = {'w','i','n','.','i','n','i',0};
    return GetPrivateProfileStringW(section, key, fallback, output,
                                    capacity, filename);
}

__declspec(dllexport) UINT GetProfileIntW(const WCHAR *section,
                                           const WCHAR *key, int fallback)
{
    WCHAR value[64];
    if(!GetProfileStringW(section,key,L"",value,64))return (UINT)fallback;
    DWORD i=0;while(value[i]==' '||value[i]=='\t')i++;
    BOOL negative=0;if(value[i]=='+'||value[i]=='-'){negative=value[i]=='-';i++;}
    unsigned base=10;if(value[i]=='0'&&(value[i+1]=='x'||value[i+1]=='X')){base=16;i+=2;}
    UINT result=0;BOOL any=0;
    for(;value[i];i++){
        unsigned d=value[i]>='0'&&value[i]<='9'?value[i]-'0':
                   value[i]>='a'&&value[i]<='f'?value[i]-'a'+10:
                   value[i]>='A'&&value[i]<='F'?value[i]-'A'+10:base;
        if(d>=base)break;result=result*base+d;any=1;
    }
    return any?(negative?(UINT)(-(int)result):result):(UINT)fallback;
}
__declspec(dllexport) UINT GetPrivateProfileIntW(const WCHAR *section,
    const WCHAR *key,int fallback,const WCHAR *filename)
{
    WCHAR value[64];if(!GetPrivateProfileStringW(section,key,L"",value,64,filename))return (UINT)fallback;
    DWORD i=0;while(value[i]==' '||value[i]=='\t')i++;BOOL neg=0;
    if(value[i]=='+'||value[i]=='-'){neg=value[i]=='-';i++;}
    unsigned base=10;if(value[i]=='0'&&(value[i+1]=='x'||value[i+1]=='X')){base=16;i+=2;}
    UINT result=0;BOOL any=0;for(;value[i];i++){
        unsigned d=value[i]>='0'&&value[i]<='9'?value[i]-'0':value[i]>='a'&&value[i]<='f'?value[i]-'a'+10:value[i]>='A'&&value[i]<='F'?value[i]-'A'+10:base;
        if(d>=base)break;result=result*base+d;any=1;
    }
    return any?(neg?(UINT)(-(int)result):result):(UINT)fallback;
}

__declspec(dllexport) UINT GetTempFileNameW(const WCHAR *directory,
        const WCHAR *prefix, UINT unique, WCHAR *output)
{
    static UINT next_unique = 1;
    WCHAR path[260];
    DWORD length = 0;
    if (!directory || !directory[0]) {
        length = GetTempPathW(260, path);
        if (!length || length >= 260) return 0;
    } else {
        while (directory[length] && length + 1 < 260) {
            path[length] = directory[length]; length++;
        }
        if (directory[length]) { SetLastError(206); return 0; }
        if (length && path[length - 1] != '\\' && path[length - 1] != '/')
            path[length++] = '\\';
    }
    DWORD base = length;
    for (DWORD i = 0; i < 3; i++) {
        WCHAR ch = prefix && prefix[i] ? prefix[i] : '0';
        path[length++] = ch;
    }
    static const WCHAR hex[] = {'0','1','2','3','4','5','6','7',
                                '8','9','A','B','C','D','E','F'};
    for (DWORD attempt = 0; attempt < 256; attempt++) {
        UINT id = unique ? unique : next_unique++;
        DWORD p = base + 3;
        for (int shift = 12; shift >= 0; shift -= 4)
            path[p++] = hex[(id >> shift) & 15];
        path[p++] = '.'; path[p++] = 'T'; path[p++] = 'M'; path[p++] = 'P';
        path[p] = 0;
        if (output) {
            for (DWORD i = 0; i <= p; i++) output[i] = path[i];
        }
        if (unique) return id;
        HANDLE file = CreateFileW(path, 0x40000000u, 0, 0, 1,
                                  0x100u, 0);
        if (file != NT_INVALID_HANDLE) {
            CloseHandle(file);
            return id;
        }
    }
    SetLastError(80);
    return 0;
}
