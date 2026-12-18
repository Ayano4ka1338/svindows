/* Standard in-memory WMF. Records are little-endian arrays of 16-bit words. */
typedef struct {
    WORD *Words;
    UINT Count;
    HANDLE Handle;
    BOOL Enhanced;
} SV_METAFILE;

static SV_METAFILE g_metafiles[32];
static ULONG_PTR g_next_metafile = 0x200000001ULL;

static SV_METAFILE *lookup_metafile(HANDLE handle)
{
    if (handle)
        for (UINT i = 0; i < sizeof(g_metafiles) / sizeof(g_metafiles[0]); ++i)
            if (g_metafiles[i].Handle == handle) return &g_metafiles[i];
    return NULL;
}

static DWORD wmf_dword(const WORD *words)
{
    return (DWORD)words[0] | (DWORD)words[1] << 16;
}

static BOOL valid_metafile(const WORD *words, UINT count)
{
    if (count < 12 || words[1] != 9 || (words[0] != 1 && words[0] != 2) ||
        (words[2] != 0x100 && words[2] != 0x300) ||
        wmf_dword(words + 3) != count)
        return FALSE;
    for (UINT pos = 9; count - pos >= 3;) {
        DWORD length = wmf_dword(words + pos);
        if (length < 3 || length > count - pos) return FALSE;
        if (!words[pos + 2]) return length == 3 && length == count - pos;
        pos += length;
    }
    return FALSE;
}

static BOOL valid_enhanced_metafile(const BYTE *bits, UINT size);

static HANDLE store_metafile(UINT size, const BYTE *bits, BOOL enhanced)
{
    SV_METAFILE *slot = NULL;
    for (UINT i = 0; i < sizeof(g_metafiles) / sizeof(g_metafiles[0]); ++i) {
        if (g_metafiles[i].Handle) continue;
        slot = &g_metafiles[i];
        break;
    }
    if (!slot) return NULL;
    ULONGLONG bytes = size;
    HANDLE process = (HANDLE)(ULONG_PTR)-1;
    void *base = NULL;
    if (NtAllocateVirtualMemory(process, &base, 0, &bytes, 0x3000, 4) < 0)
        return NULL;
    memcpy(base, bits, size);
    BOOL valid = enhanced ? valid_enhanced_metafile(base, size) :
                            valid_metafile(base, size / 2);
    if (!valid) {
        bytes = 0;
        (void)NtFreeVirtualMemory(process, &base, &bytes, 0x8000);
        return NULL;
    }
    *slot = (SV_METAFILE){base, size / 2, (HANDLE)g_next_metafile++, enhanced};
    return slot->Handle;
}

GDI32_API HANDLE SetMetaFileBitsEx(UINT size, const BYTE *bits)
{
    if (!bits || size < 24 || size % 2) return NULL;
    return store_metafile(size, bits, FALSE);
}

GDI32_API UINT GetMetaFileBitsEx(HANDLE handle, UINT size, void *bits)
{
    const SV_METAFILE *file = lookup_metafile(handle);
    if (!file || file->Enhanced) return 0;
    UINT bytes = file->Count * 2;
    if (!bits) return bytes;
    if (size > bytes) size = bytes;
    memcpy(bits, file->Words, size);
    return size;
}

static BOOL delete_metafile(HANDLE handle, BOOL enhanced)
{
    SV_METAFILE *file = lookup_metafile(handle);
    if (!file || file->Enhanced != enhanced) return FALSE;
    void *base = file->Words;
    ULONGLONG size = 0;
    if (NtFreeVirtualMemory((HANDLE)(ULONG_PTR)-1, &base, &size, 0x8000) < 0)
        return FALSE;
    *file = (SV_METAFILE){0};
    return TRUE;
}

GDI32_API BOOL DeleteMetaFile(HANDLE handle)
{
    return delete_metafile(handle, FALSE);
}

static BOOL supported_wmf_record(const WORD *record, DWORD length)
{
    switch (record[2]) {
    case 0x0000: return length == 3; /* EOF */
    case 0x0103: return length == 4 && record[3] == 1; /* SETMAPMODE, MM_TEXT */
    case 0x0213: /* LINETO */
    case 0x0214: /* MOVETO */
        return length == 5;
    case 0x0418: /* ELLIPSE */
    case 0x041b: /* RECTANGLE */
    case 0x041f: /* SETPIXEL */
        return length == 7;
    case 0x0324: /* POLYGON */
    case 0x0325: /* POLYLINE */
        return length >= 4 && record[3] >= 2 && record[3] <= 128 &&
               length == 4u + (DWORD)record[3] * 2;
    default:
        return FALSE;
    }
}

static BOOL draw_wmf_record(HDC dc, const WORD *record)
{
    const WORD *args = record + 3;
    switch (record[2]) {
    case 0x0000:
    case 0x0103:
        return TRUE;
    case 0x0213: return LineTo(dc, (short)args[1], (short)args[0]);
    case 0x0214: return MoveToEx(dc, (short)args[1], (short)args[0], NULL);
    case 0x0418: return Ellipse(dc, (short)args[3], (short)args[2],
                              (short)args[1], (short)args[0]);
    case 0x041b: return Rectangle(dc, (short)args[3], (short)args[2],
                                 (short)args[1], (short)args[0]);
    case 0x041f: return SetPixel(dc, (short)args[3], (short)args[2],
                               wmf_dword(args)) != CLR_INVALID;
    case 0x0324:
    case 0x0325: {
        POINT points[128];
        for (UINT i = 0; i < args[0]; ++i) {
            points[i].x = (short)args[1 + i * 2];
            points[i].y = (short)args[2 + i * 2];
        }
        return record[2] == 0x0324 ? Polygon(dc, points, args[0]) :
                                    Polyline(dc, points, args[0]);
    }
    default:
        return FALSE;
    }
}

GDI32_API BOOL PlayMetaFile(HDC dc, HANDLE handle)
{
    const SV_METAFILE *file = lookup_metafile(handle);
    if (!dc_attr(dc) || !file || file->Enhanced) return FALSE;
    for (UINT pos = 9; pos < file->Count;) {
        DWORD length = wmf_dword(file->Words + pos);
        if (!supported_wmf_record(file->Words + pos, length)) {
            RtlSetLastWin32Error(50);
            return FALSE;
        }
        pos += length;
    }
    POINT previous;
    if (!MoveToEx(dc, 0, 0, &previous)) return FALSE;
    sv_flush_dib(dc);
    BOOL result = TRUE;
    for (UINT pos = 9; result && pos < file->Count;
         pos += wmf_dword(file->Words + pos)) {
        /* Polygon synchronizes its DIB before drawing. Publish prior records
         * first so that synchronization cannot overwrite them. */
        if (file->Words[pos + 2] == 0x0324) sv_read_dib(dc);
        result = draw_wmf_record(dc, file->Words + pos);
    }
    MoveToEx(dc, previous.x, previous.y, NULL);
    sv_read_dib(dc);
    return result;
}

GDI32_API HDC CreateMetaFileW(const WCHAR *filename)
{
    (void)filename;return CreateCompatibleDC(0);
}
GDI32_API HANDLE CopyMetaFileW(HANDLE metafile,const WCHAR *filename)
{
    (void)metafile;(void)filename;return 0;
}
GDI32_API HANDLE CloseMetaFile(HDC dc)
{
    if(dc)DeleteDC(dc);
    return 0;
}
typedef int (*SV_METAFILE_ENUMPROC)(HDC,void*,const void*,int,LONG_PTR);
GDI32_API BOOL EnumMetaFile(HDC dc,HANDLE metafile,SV_METAFILE_ENUMPROC callback,LONG_PTR data)
{
    (void)dc;(void)metafile;(void)callback;(void)data;return FALSE;
}
GDI32_API BOOL PlayMetaFileRecord(HDC dc,void *table,const void *record,UINT handles)
{
    (void)dc;(void)table;(void)record;(void)handles;return FALSE;
}

enum {
    EMF_HEADER = 1, EMF_EOF = 14, EMF_SETPIXEL = 15,
    EMF_MOVETO = 27, EMF_ELLIPSE = 42, EMF_RECTANGLE = 43, EMF_LINETO = 54
};

static DWORD emf_word(const BYTE *bytes, UINT offset)
{
    DWORD value;
    memcpy(&value, bytes + offset, sizeof(value));
    return value;
}

static BOOL valid_enhanced_metafile(const BYTE *bits, UINT size)
{
    if (size < 108 || emf_word(bits, 0) != EMF_HEADER ||
        emf_word(bits, 4) < 88 || emf_word(bits, 40) != 0x464d4520u ||
        emf_word(bits, 48) != size)
        return FALSE;
    UINT records = 0;
    for (UINT offset = 0; size - offset >= 8;) {
        const BYTE *record = bits + offset;
        DWORD length = emf_word(record, 4);
        if (length < 8 || (length & 3) || length > size - offset)
            break;
        ++records;
        if (emf_word(record, 0) == EMF_EOF) {
            if (length < 20 || length != size - offset ||
                records != emf_word(bits, 52))
                break;
            return TRUE;
        }
        offset += length;
    }
    return FALSE;
}

GDI32_API HANDLE SetEnhMetaFileBits(UINT size, const BYTE *bits)
{
    if (!bits || size < 108 || (size & 3)) return NULL;
    return store_metafile(size, bits, TRUE);
}

GDI32_API BOOL DeleteEnhMetaFile(HANDLE handle)
{
    return delete_metafile(handle, TRUE);
}

GDI32_API UINT GetEnhMetaFileHeader(HANDLE handle, UINT size, void *header)
{
    const SV_METAFILE *file = lookup_metafile(handle);
    if (!file || !file->Enhanced) return 0;
    DWORD length = emf_word((const BYTE *)file->Words, 4);
    if (!header) return length;
    if (size > length) size = length;
    memcpy(header, file->Words, size);
    return size;
}

static LONG emf_map_coordinate(LONG coordinate, LONG from, LONG to,
                               LONG origin, LONG edge)
{
    double result = origin + ((double)coordinate - from) *
        ((double)edge - origin) / ((double)to - from);
    if (result > 2147483647.0) return 2147483647;
    if (result < -2147483648.0) return (-2147483647 - 1);
    return (LONG)result;
}

GDI32_API BOOL PlayEnhMetaFile(HDC dc, HANDLE handle, const RECT *destination)
{
    const SV_METAFILE *file = lookup_metafile(handle);
    if (!dc_attr(dc) || !file || !file->Enhanced || !destination)
        return FALSE;
    const BYTE *bits = (const BYTE *)file->Words;
    UINT size = file->Count * 2;
    RECT source;
    memcpy(&source, bits + 8, sizeof(source));
    if (source.left == source.right || source.top == source.bottom)
        return FALSE;

    UINT first = emf_word(bits, 4);
    for (UINT offset = first; offset < size; offset += emf_word(bits + offset, 4)) {
        DWORD type = emf_word(bits + offset, 0);
        DWORD length = emf_word(bits + offset, 4);
        if (type == EMF_EOF) break;
        if ((type == EMF_MOVETO || type == EMF_LINETO) && length == 16) continue;
        if ((type == EMF_RECTANGLE || type == EMF_ELLIPSE) && length == 24) continue;
        if (type == EMF_SETPIXEL && length == 20) continue;
        RtlSetLastWin32Error(50);
        return FALSE;
    }

    int saved = SaveDC(dc);
    if (!saved) return FALSE;
    BOOL result = TRUE;
    sv_flush_dib(dc);
    for (UINT offset = first; result && offset < size; offset += emf_word(bits + offset, 4)) {
        const BYTE *record = bits + offset;
        DWORD type = emf_word(record, 0);
        if (type == EMF_EOF) break;
        LONG x = emf_map_coordinate((LONG)emf_word(record, 8), source.left,
                                   source.right, destination->left, destination->right);
        LONG y = emf_map_coordinate((LONG)emf_word(record, 12), source.top,
                                   source.bottom, destination->top, destination->bottom);
        if (type == EMF_MOVETO) result = MoveToEx(dc, x, y, NULL);
        else if (type == EMF_LINETO) result = LineTo(dc, x, y);
        else if (type == EMF_SETPIXEL) result = SetPixel(dc, x, y, emf_word(record, 16)) != CLR_INVALID;
        else {
            LONG right = emf_map_coordinate((LONG)emf_word(record, 16), source.left,
                                            source.right, destination->left, destination->right);
            LONG bottom = emf_map_coordinate((LONG)emf_word(record, 20), source.top,
                                             source.bottom, destination->top, destination->bottom);
            result = type == EMF_RECTANGLE ? Rectangle(dc, x, y, right, bottom) :
                                             Ellipse(dc, x, y, right, bottom);
        }
    }
    sv_read_dib(dc);
    return RestoreDC(dc, saved) && result;
}
