__declspec(dllimport) int MultiByteToWideChar(unsigned, unsigned long,
    const char *, int, WCHAR *, int);

typedef struct {
    unsigned Type;
    union { WCHAR *Wide; unsigned Offset; char Ansi[260]; } Value;
} SHELL_STRRET;

__declspec(dllexport) long StrRetToStrW(SHELL_STRRET *value, const void *item, WCHAR **out)
{
    if (!out) return (long)0x80004003u;
    *out = 0;
    if (!value) return (long)0x80070057u;
    if (value->Type == 0) {
        if (!value->Value.Wide) return (long)0x80070057u;
        *out = value->Value.Wide;
        value->Value.Wide = 0;
        return 0;
    }

    const char *text;
    unsigned limit;
    if (value->Type == 2) {
        text = value->Value.Ansi;
        limit = sizeof(value->Value.Ansi);
    } else if (value->Type == 1 && item) {
        const unsigned char *bytes = item;
        unsigned size = bytes[0] | ((unsigned)bytes[1] << 8);
        if (value->Value.Offset < 2 || value->Value.Offset >= size)
            return (long)0x80070057u;
        text = (const char *)item + value->Value.Offset;
        limit = size - value->Value.Offset;
    } else return (long)0x80070057u;

    unsigned length = 0;
    while (length < limit && text[length]) ++length;
    if (length == limit) return (long)0x80070057u;
    int chars = MultiByteToWideChar(0, 0, text, (int)length + 1, 0, 0);
    if (!chars) return (long)0x80070459u; /* ERROR_NO_UNICODE_TRANSLATION */
    WCHAR *wide = CoTaskMemAlloc((unsigned long long)chars * sizeof(*wide));
    if (!wide) return (long)0x8007000eu;
    if (!MultiByteToWideChar(0, 0, text, (int)length + 1, wide, chars)) {
        CoTaskMemFree(wide);
        return (long)0x80070459u;
    }
    *out = wide;
    return 0;
}

__declspec(dllexport) long StrRetToBufW(SHELL_STRRET *value, const void *item,
    WCHAR *out, unsigned capacity)
{
    if (!out || !capacity) return (long)0x80070057u;
    *out = 0;
    WCHAR *wide;
    long status = StrRetToStrW(value, item, &wide);
    if (status < 0) return status;
    unsigned length = 0;
    while (length + 1 < capacity && wide[length]) {
        out[length] = wide[length];
        ++length;
    }
    out[length] = 0;
    status = wide[length] ? (long)0x8007007au : 0;
    CoTaskMemFree(wide);
    return status;
}
