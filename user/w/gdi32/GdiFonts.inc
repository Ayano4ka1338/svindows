/* The GDI raster uses the built-in Selawik atlas at every supported size. */
static const WCHAR gdi_face_name[] = L"Selawik";

GDI32_API HFONT CreateFontW(int height, int width, int escapement,
    int orientation, int weight, DWORD italic, DWORD underline,
    DWORD strikeout, DWORD charset, DWORD out_precision,
    DWORD clip_precision, DWORD quality, DWORD pitch_and_family,
    const WCHAR *face)
{
    LOGFONTW font = {
        .lfHeight = height,
        .lfWidth = width,
        .lfEscapement = escapement,
        .lfOrientation = orientation,
        .lfWeight = weight,
        .lfItalic = italic != 0,
        .lfUnderline = underline != 0,
        .lfStrikeOut = strikeout != 0,
        .lfCharSet = (BYTE)charset,
        .lfOutPrecision = (BYTE)out_precision,
        .lfClipPrecision = (BYTE)clip_precision,
        .lfQuality = (BYTE)quality,
        .lfPitchAndFamily = (BYTE)pitch_and_family,
    };
    for (UINT i = 0; face && i < 31 && face[i]; i++)
        font.lfFaceName[i] = face[i];
    return CreateFontIndirectW(&font);
}

GDI32_API int GetTextFaceW(HDC dc, int capacity, WCHAR *name)
{
    if (object_type(dc) != SV_GDI_TYPE_DC)
        return 0;

    int length = sizeof(gdi_face_name) / sizeof(gdi_face_name[0]);
    if (!name) return length;
    if (capacity <= 0) return 0;
    if (length > capacity) length = capacity;
    memcpy(name, gdi_face_name, (length - 1) * sizeof(*name));
    name[length - 1] = 0;
    return length;
}

static BOOL is_builtin_face(const WCHAR *name)
{
    for (UINT i = 0; i < sizeof(gdi_face_name) / sizeof(gdi_face_name[0]); i++) {
        WCHAR ch = name[i];
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        WCHAR expected = gdi_face_name[i];
        if (expected >= 'A' && expected <= 'Z') expected += 'a' - 'A';
        if (ch != expected) return FALSE;
    }
    return TRUE;
}

typedef struct {
    LOGFONTW Font;
    WCHAR FullName[64];
    WCHAR Style[32];
    WCHAR Script[32];
} SV_ENUMLOGFONTEXW;

static int enumerate_builtin_font(HDC dc, const WCHAR *name, BYTE charset,
    BOOL extended,
    int (*callback)(const LOGFONTW *, const TEXTMETRICW *, DWORD, LONG_PTR),
    LONG_PTR param)
{
    if (!callback || object_type(dc) != SV_GDI_TYPE_DC) return 0;
    if (name && *name && !is_builtin_face(name)) return 1;

    HDC metrics_dc = CreateCompatibleDC(dc);
    if (!metrics_dc) return 0;
    TEXTMETRICW metrics;
    BOOL ok = GetTextMetricsW(metrics_dc, &metrics);
    DeleteDC(metrics_dc);
    if (!ok) return 0;

    if (extended && metrics.tmCharSet == 1 /* DEFAULT_CHARSET */)
        metrics.tmCharSet = 0; /* The built-in atlas supplies the Western face. */
    if (charset != 1 /* DEFAULT_CHARSET */ && charset != metrics.tmCharSet)
        return 1;

    SV_ENUMLOGFONTEXW entry = {0};
    entry.Font.lfHeight = metrics.tmHeight;
    entry.Font.lfWeight = metrics.tmWeight;
    entry.Font.lfCharSet = metrics.tmCharSet;
    entry.Font.lfPitchAndFamily = 0x22; /* VARIABLE_PITCH | FF_SWISS */
    memcpy(entry.Font.lfFaceName, gdi_face_name, sizeof(gdi_face_name));
    if (extended) {
        memcpy(entry.FullName, gdi_face_name, sizeof(gdi_face_name));
        memcpy(entry.Style, L"Regular", sizeof(L"Regular"));
        if (metrics.tmCharSet == 0 /* ANSI_CHARSET */)
            memcpy(entry.Script, L"Western", sizeof(L"Western"));
    }
    return callback(&entry.Font, &metrics, 1 /* RASTER_FONTTYPE */, param);
}

GDI32_API int EnumFontsW(HDC dc, const WCHAR *name,
    int (*callback)(const LOGFONTW *, const TEXTMETRICW *, DWORD, LONG_PTR),
    LONG_PTR param)
{
    return enumerate_builtin_font(dc, name, 1, FALSE, callback, param);
}

GDI32_API int EnumFontFamiliesExW(HDC dc, const LOGFONTW *filter,
    int (*callback)(const LOGFONTW *, const TEXTMETRICW *, DWORD, LONG_PTR),
    LONG_PTR param, DWORD flags)
{
    if (!filter || flags) {
        RtlSetLastWin32Error(87);
        return 0;
    }
    return enumerate_builtin_font(dc, filter->lfFaceName, filter->lfCharSet,
                                  TRUE, callback, param);
}

typedef struct { UINT Charset, CodePage; DWORD Unicode[4], CodePages[2]; } SV_CHARSET_INFO;
GDI32_API BOOL TranslateCharsetInfo(DWORD *source, SV_CHARSET_INFO *out, DWORD flags)
{
    static const struct { UINT Charset, CodePage, Bit; } pages[] = {
        {0,1252,0},{238,1250,1},{204,1251,2},{161,1253,3},
        {162,1254,4},{177,1255,5},{178,1256,6},{186,1257,7},
        {163,1258,8},{222,874,16},{128,932,17},{134,936,18},
        {129,949,19},{136,950,20},{130,1361,21},{2,42,31}
    };
    if (!out || flags<1 || flags>3 || (flags==3 && !source)) {
        RtlSetLastWin32Error(87); return FALSE;
    }
    for (UINT i=0; i<sizeof(pages)/sizeof(pages[0]); i++) {
        BOOL match = flags==1 ? (ULONG_PTR)source==pages[i].Charset :
                     flags==2 ? (ULONG_PTR)source==pages[i].CodePage :
                     (source[0] & (1u<<pages[i].Bit))!=0;
        if (match) {
            out->Charset=pages[i].Charset; out->CodePage=pages[i].CodePage;
            for (UINT j=0;j<4;j++) out->Unicode[j]=0;
            out->CodePages[0]=1u<<pages[i].Bit; out->CodePages[1]=0;
            return TRUE;
        }
    }
    RtlSetLastWin32Error(87); return FALSE;
}

GDI32_API int SetROP2(HDC dc, int mode)
{
    if (!dc_attr(dc)) { RtlSetLastWin32Error(6); return 0; }
    if (mode!=13) { RtlSetLastWin32Error(mode<1 || mode>16 ? 87 : 50); return 0; }
    return 13; /* The pen rasterizer currently supports R2_COPYPEN only. */
}
GDI32_API UINT SetTextAlign(HDC dc, UINT alignment)
{
    ULONG *attr = dc_attr(dc);
    if (!attr) { RtlSetLastWin32Error(6); return (UINT)-1; }
    if (alignment & ~0x11fu || (alignment & 6) == 4 || (alignment & 24) == 16) {
        RtlSetLastWin32Error(87);
        return (UINT)-1;
    }
    UINT previous = attr[DCATTR_TEXT_ALIGN / sizeof(ULONG)];
    attr[DCATTR_TEXT_ALIGN / sizeof(ULONG)] = alignment;
    return previous;
}
typedef struct {
    BYTE Fields[__builtin_offsetof(LOGFONTW, lfFaceName)];
    char FaceName[32];
} SV_LOGFONTA;

GDI32_API HFONT CreateFontIndirectA(const SV_LOGFONTA *font)
{
    if (!font) return NULL;
    LOGFONTW wide = {0};
    memcpy(&wide, font->Fields, sizeof(font->Fields));
    UINT count = 0;
    while (count < sizeof(font->FaceName) - 1 && font->FaceName[count])
        ++count;
    if (RtlMultiByteToUnicodeN(wide.lfFaceName, sizeof(wide.lfFaceName), NULL,
                               font->FaceName, count) < 0)
        return NULL;
    return CreateFontIndirectW(&wide);
}

typedef struct {
    LONG Measurements[11];
    char Characters[4];
    BYTE Attributes[5];
} SV_TEXTMETRICA;

GDI32_API BOOL GetTextMetricsA(HDC dc, SV_TEXTMETRICA *metrics)
{
    TEXTMETRICW wide;
    if (!metrics || !GetTextMetricsW(dc, &wide)) return FALSE;
    SV_TEXTMETRICA narrow = {0};
    const WCHAR characters[] = {wide.tmFirstChar, wide.tmLastChar,
                                wide.tmDefaultChar, wide.tmBreakChar};
    memcpy(narrow.Measurements, &wide, sizeof(narrow.Measurements));
    memcpy(narrow.Attributes, &wide.tmItalic, sizeof(narrow.Attributes));
    for (UINT i = 0; i < sizeof(characters) / sizeof(characters[0]); ++i)
        if (RtlUnicodeToMultiByteN(&narrow.Characters[i], 1, NULL,
                                   &characters[i], sizeof(WCHAR)) < 0)
            narrow.Characters[i] = '?';
    *metrics = narrow;
    return TRUE;
}

GDI32_API int GetTextCharsetInfo(HDC dc, void *signature, DWORD flags)
{
    TEXTMETRICW metrics;
    if (flags || !GetTextMetricsW(dc, &metrics)) return 1; /* DEFAULT_CHARSET */
    if (signature) memset(signature, 0, 6 * sizeof(DWORD));
    return metrics.tmCharSet;
}

typedef int (*SV_FONTENUMPROC)(const LOGFONTW*,const TEXTMETRICW*,DWORD,LONG_PTR);
GDI32_API int EnumFontFamiliesW(HDC dc,const WCHAR *face,SV_FONTENUMPROC callback,LONG_PTR data)
{
    (void)face;(void)callback;(void)data;
    if(!dc_attr(dc)){RtlSetLastWin32Error(6);return 0;}
    return 0;
}
