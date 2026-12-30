/*
 * user/w/gdi32/Gdi32.c - GDI objects and device contexts over the NtGdi* services.
 *
 * Everything here is a thin translation of the documented Win32 entry point
 * into the kernel ABI documented by the kernel/win32k/gdi parts. Two pieces of
 * client-side state exist because the kernel has no service for them:
 *
 *   1. The stock object table. win32k keeps a table of pre-made stock brushes,
 *      pens and fonts reachable through NtGdiGetStockObject; Svindows does not
 *      register that service, so GetStockObject materialises equivalent real
 *      GDI objects through NtGdiCreateSolidBrush/NtGdiCreatePen/NtGdiHfontCreate
 *      and caches them. They are genuine handles: SelectObject, Rectangle and
 *      TextOut accept them exactly like a created object.
 *
 *   2. The background mode. NtGdiExtTextOutW decides from its ETO_OPAQUE flag
 *      whether it paints the text background; the kernel never reads a DC
 *      "bk mode" field, so SetBkMode records the mode per DC here and TextOutW
 *      turns it into the flag the kernel honours.
 */

typedef unsigned char      UINT8;
typedef unsigned short     UINT16;
typedef unsigned int       UINT32;
typedef unsigned long long UINT64;
typedef long long          INT64;

#include "Gdi32.h"

extern LONG NtSetInformationProcess(HANDLE, ULONG, const void *, ULONG);
extern LONG NtQueryInformationProcess(HANDLE, ULONG, void *, ULONG, ULONG *);

/* Graphics scheduling is separate from the CPU priority class. */
#define PROCESS_GRAPHICS_PRIORITY 0x1004
GDI32_API LONG D3DKMTSetProcessSchedulingPriorityClass(HANDLE process, UINT priority)
{
    return NtSetInformationProcess(process, PROCESS_GRAPHICS_PRIORITY,
                                   &priority, sizeof(priority));
}

GDI32_API LONG D3DKMTGetProcessSchedulingPriorityClass(HANDLE process, UINT *priority)
{
    return NtQueryInformationProcess(process, PROCESS_GRAPHICS_PRIORITY,
                                     priority, sizeof(*priority), NULL);
}

typedef struct { int A; UINT B; int C; } SV_ABC;

GDI32_API BOOL GetCharABCWidthsW(HDC hdc, UINT first, UINT last,
                                 SV_ABC *widths)
{
    if (!widths || last < first || last - first > 0xffffu)
        return FALSE;
    for (UINT code = first; code <= last; ++code) {
        WCHAR ch = (WCHAR)code;
        SIZE extent;
        if (!GetTextExtentPoint32W(hdc, &ch, 1, &extent))
            return FALSE;
        widths[code - first].A = 0;
        widths[code - first].B = extent.cx > 0 ? (UINT)extent.cx : 0;
        widths[code - first].C = 0;
    }
    return TRUE;
}
#include <String.h>

__declspec(dllimport) void RtlSetLastWin32Error(DWORD);


/* ------------------------------------------------------------------ */
/* Native services (user/w/ntdll/Ntdll.asm -> kernel/win32k/gdi)          */
/* ------------------------------------------------------------------ */

__declspec(dllimport) UINT64 NtGdiGetEntry(ULONG handle, void *cell);
__declspec(dllimport) UINT64 NtGdiGetDCObject(HDC dc, int type);
__declspec(dllimport) UINT64 NtGdiBlitUserBuffer(HDC dc, const UINT32 *pixels,
    UINT32 width, UINT32 height, UINT32 source_x, UINT32 source_y,
    UINT32 copy_width, UINT32 copy_height);
__declspec(dllimport) long NtAllocateVirtualMemory(HANDLE process,
    void **base, ULONG_PTR zero_bits, ULONGLONG *size, ULONG allocation_type,
    ULONG protect);
__declspec(dllimport) long NtFreeVirtualMemory(HANDLE process,
    void **base, ULONGLONG *size, ULONG free_type);
__declspec(dllimport) UINT64 NtGdiCreatePatternBrush(HBITMAP bitmap);
__declspec(dllimport) UINT64 NtGdiClearWindowBackground(HDC dc);
__declspec(dllimport) UINT64 NtGdiCreateSolidBrush(COLORREF colour, ULONG unused);
__declspec(dllimport) UINT64 NtGdiCreatePen(int style, int width, COLORREF colour,
                                            ULONG unused);
__declspec(dllimport) UINT64 NtGdiHfontCreate(const LOGFONTW *logical_font);
__declspec(dllimport) UINT64 NtGdiSelectBrush(HDC hdc, HBRUSH brush);
__declspec(dllimport) UINT64 NtGdiSelectPen(HDC hdc, HPEN pen);
__declspec(dllimport) UINT64 NtGdiSelectFont(HDC hdc, HFONT font);
__declspec(dllimport) UINT64 NtGdiSelectBitmap(HDC hdc, HBITMAP bitmap);
__declspec(dllimport) UINT64 NtGdiDeleteObjectApp(ULONG object);
__declspec(dllimport) UINT64 NtGdiPatBlt(HDC hdc, int x, int y, int width, int height,
                                         ULONG rop);
__declspec(dllimport) UINT64 NtGdiBitBlt(HDC dst, int x, int y, int width, int height,
                                         HDC src, int src_x, int src_y, ULONG rop,
                                         ULONG background, ULONG flags);
__declspec(dllimport) UINT64 NtGdiStretchBlt(HDC dst, int x, int y, int width,
    int height, HDC src, int src_x, int src_y, int src_width, int src_height,
    ULONG rop);
__declspec(dllimport) UINT64 SvNtGdiTransparentBlt(HDC dst, int x, int y, int width,
    int height, HDC src, int src_x, int src_y, int src_width, int src_height,
    COLORREF key);
__declspec(dllimport) UINT64 SvNtGdiAlphaBlend(HDC dst, int x, int y, int width,
    int height, HDC src, int src_x, int src_y, int src_width, int src_height,
    DWORD blend);
__declspec(dllimport) UINT64 NtGdiExtTextOutW(HDC hdc, int x, int y, ULONG options,
                                              const RECT *clip, const WCHAR *text,
                                              int count, const int *dx,
                                              ULONG code_page);
__declspec(dllimport) UINT64 NtGdiGetTextMetricsW(HDC hdc, void *metrics, ULONG size);
__declspec(dllimport) UINT64 NtGdiGetTextExtent(HDC hdc, const WCHAR *text, int count,
                                                SIZE *size, ULONG flags);
__declspec(dllimport) UINT64 NtGdiSetPixel(HDC hdc, int x, int y, COLORREF colour);
__declspec(dllimport) UINT64 NtGdiRectangle(HDC hdc, int left, int top, int right,
                                            int bottom);
__declspec(dllimport) UINT64 NtGdiMoveTo(HDC hdc, int x, int y, POINT *previous);
__declspec(dllimport) UINT64 NtGdiLineTo(HDC hdc, int x, int y);
__declspec(dllimport) UINT64 NtGdiCreateCompatibleDC(HDC reference);
__declspec(dllimport) UINT64 SvNtGdiCreateDisplayDC(void);
__declspec(dllimport) UINT64 NtGdiCreateCompatibleBitmap(HDC reference, int width,
                                                         int height);
__declspec(dllimport) UINT64 NtGdiCreateBitmap(int width, int height, ULONG planes,
                                               ULONG bits_per_pixel, const void *bits);
__declspec(dllimport) int    NtGdiGetDeviceCaps(HDC hdc, int index);

/* ------------------------------------------------------------------ */
/* The shared GDI handle table                                          */
/* ------------------------------------------------------------------ */

/* GDICELL64 as published by win32k: NtGdiGetEntry(handle, &cell) is how a
 * client learns an object's type, which is what lets one SelectObject entry
 * point dispatch to the per-type NtGdiSelect* service. */
typedef struct _SV_GDICELL {
    UINT64 pKernelInfo;
    UINT32 ProcessId;
    UINT16 nUpper;
    UINT16 nType;
    UINT64 pUserInfo;
} SV_GDICELL;

_Static_assert(sizeof(SV_GDICELL) == 24, "GDICELL64 is 24 bytes on x64");

/* nType values (the GDI handle type nibble). */
#define SV_GDI_TYPE_DC     0x01
#define SV_GDI_TYPE_REGION 0x04
#define SV_GDI_TYPE_BITMAP 0x05
#define SV_GDI_TYPE_FONT   0x0A
#define SV_GDI_TYPE_BRUSH  0x10
#define SV_GDI_TYPE_PEN    0x30

/* DC_ATTR offsets win32k reads the drawing colours from. The block lives in a
 * user-writable arena and its address arrives as the handle cell's pUserInfo,
 * which is exactly the path a client uses: SetTextColor and SetBkColor never
 * enter the kernel. */
#define DCATTR_CRBACKGND 0x20
#define DCATTR_ULBACKGND 0x24
#define DCATTR_CRFOREGND 0x28
#define DCATTR_ULFOREGND 0x2C
#define DCATTR_CRBRUSH   0x30
#define DCATTR_ULBRUSH   0x34
/* Private DC attributes shared with win32k/gdi/Objects.inc. */
#define DCATTR_STRETCH_MODE 0x40
#define DCATTR_BRUSH_ORG_X  0x44
#define DCATTR_BRUSH_ORG_Y  0x48
#define DCATTR_TEXT_ALIGN   0x4C
#define DCATTR_CUR_X        0x50
#define DCATTR_CUR_Y        0x54
#define DCATTR_BKMODE       0x58

__declspec(dllimport) LONG RtlMultiByteToUnicodeN(WCHAR *, ULONG, ULONG *,
                                                  const char *, ULONG);
__declspec(dllimport) LONG RtlUnicodeToMultiByteN(char *, ULONG, ULONG *,
                                                  const WCHAR *, ULONG);

static ULONG *dc_attr(HDC hdc)
{
    SV_GDICELL cell;
    if (!hdc)
        return NULL;
    if (NtGdiGetEntry((ULONG)(ULONG_PTR)hdc, &cell) != 0)
        return NULL; /* STATUS_INVALID_HANDLE: not one of our DCs */
    return (ULONG *)(ULONG_PTR)cell.pUserInfo;
}

static UINT16 object_type(HGDIOBJ object)
{
    SV_GDICELL cell;
    if (!object)
        return 0;
    if (NtGdiGetEntry((ULONG)(ULONG_PTR)object, &cell) != 0)
        return 0;
    return cell.nType;
}

typedef struct {
    HBITMAP Handle;
    int Width, Height;
    void *Bits;
    DWORD *RgbBits, *ColorTable;
    UINT ColorCount, DibStride;
    WORD DibBitsPixel;
    BOOL DibTopDown;
    BOOL DibSection, BorrowedBits;
    DWORD DibCompression, DibImageSize, DibColorsUsed, DibColorsImportant;
} BITMAP_DIMENSIONS;
/* Match the kernel's GDI_MAX_OBJECTS. Index by slot, but match the complete
 * handle on lookup so a recycled slot cannot return an old bitmap's bits. */
static BITMAP_DIMENSIONS g_bitmap_dimensions[4096];

typedef struct { DWORD Style; POINT Width; COLORREF Color; } SV_LOGPEN;
typedef struct { UINT Style; COLORREF Color; ULONG_PTR Hatch; } SV_LOGBRUSH;
typedef struct {
    HGDIOBJ Handle;
    UINT Type;
    union { SV_LOGPEN Pen; SV_LOGBRUSH Brush; LOGFONTW Font; } Value;
} SV_GDI_OBJECT_INFO;
static SV_GDI_OBJECT_INFO g_gdi_object_info[4096];

static void remember_gdi_object(HGDIOBJ handle, UINT type, const void *value,
                                UINT size)
{
    if (!handle || !value || size > sizeof(g_gdi_object_info[0].Value)) return;
    UINT index = (UINT)(ULONG_PTR)handle & 0xffffu;
    if (!index || index >= sizeof(g_gdi_object_info) / sizeof(g_gdi_object_info[0])) return;
    SV_GDI_OBJECT_INFO *entry = &g_gdi_object_info[index];
    memset(entry, 0, sizeof(*entry));
    entry->Handle = handle;
    entry->Type = type;
    memcpy(&entry->Value, value, size);
}

static SV_GDI_OBJECT_INFO *gdi_object_info(HGDIOBJ handle)
{
    UINT index = (UINT)(ULONG_PTR)handle & 0xffffu;
    if (!index || index >= sizeof(g_gdi_object_info) / sizeof(g_gdi_object_info[0])) return NULL;
    SV_GDI_OBJECT_INFO *entry = &g_gdi_object_info[index];
    return entry->Handle == handle ? entry : NULL;
}

static BITMAP_DIMENSIONS *bitmap_slot(HBITMAP bitmap)
{
    UINT index = (WORD)(ULONG_PTR)bitmap;
    return index && index < sizeof(g_bitmap_dimensions) / sizeof(g_bitmap_dimensions[0])
        ? &g_bitmap_dimensions[index] : NULL;
}

static BITMAP_DIMENSIONS *bitmap_dimensions(HBITMAP bitmap)
{
    BITMAP_DIMENSIONS *entry = bitmap_slot(bitmap);
    return entry && entry->Handle == bitmap ? entry : NULL;
}

typedef struct {
    HRGN Handle;
    RECT Bounds;
    BOOL Used;
    RECT *Spans;
    DWORD SpanCount;
} SV_REGION;
static SV_REGION g_regions[128];
typedef struct { HDC Dc; HBITMAP Bitmap; } SV_DC_BITMAP;
static SV_DC_BITMAP g_dc_bitmaps[128];
typedef struct { HDC Dc; RECT Bounds; BOOL Used; } SV_DC_CLIP;
static SV_DC_CLIP g_dc_clips[128];
static SV_REGION *sv_region(HRGN region);
static SV_DC_CLIP *sv_dc_clip(HDC dc, BOOL create);
static void sv_track_dc_bitmap(HDC dc, HBITMAP bitmap);
static void sv_flush_dib(HDC dc);
static void sv_read_dib(HDC dc);
static BYTE *dib_row(const BITMAP_DIMENSIONS *entry, int y);

static void remember_bitmap_dimensions(HBITMAP bitmap, int width, int height)
{
    BITMAP_DIMENSIONS *entry = bitmap_slot(bitmap);
    if (entry && width > 0 && height > 0)
        *entry = (BITMAP_DIMENSIONS){.Handle = bitmap, .Width = width, .Height = height};
}

/* ------------------------------------------------------------------ */
/* Device contexts and bitmaps                                          */
/* ------------------------------------------------------------------ */

static BOOL display_driver(const WCHAR *name)
{
    static const WCHAR display[] = L"DISPLAY";
    if (!name) return FALSE;
    for (UINT i = 0; i < sizeof(display) / sizeof(display[0]); i++) {
        WCHAR ch = name[i];
        if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
        if (ch != display[i]) return FALSE;
    }
    return TRUE;
}

GDI32_API HDC CreateDCW(const WCHAR *driver, const WCHAR *device,
                       const WCHAR *output, const void *mode)
{
    (void)output;
    /* Only the default display is installed. Printer drivers and display
     * modes requiring a device configuration cannot be opened here. */
    if (mode || (driver ? !display_driver(driver) : !display_driver(device)))
        return NULL;
    return (HDC)(ULONG_PTR)SvNtGdiCreateDisplayDC();
}

GDI32_API HDC CreateDCA(const char *driver, const char *device,
                       const char *output, const void *mode)
{
    (void)output;
    const char *name = driver ? driver : device;
    WCHAR wide[8];
    if (!name) return NULL;
    for (UINT i = 0; i < sizeof(wide) / sizeof(wide[0]); ++i) {
        wide[i] = (unsigned char)name[i];
        if (!wide[i]) return CreateDCW(wide, NULL, NULL, mode);
    }
    return NULL;
}

GDI32_API HDC CreateCompatibleDC(HDC reference)
{
    HDC dc = (HDC)(ULONG_PTR)NtGdiCreateCompatibleDC(reference);
    if (!dc) return NULL;
    HBITMAP stock = (HBITMAP)(ULONG_PTR)NtGdiGetDCObject(dc, SV_GDI_TYPE_BITMAP);
    BITMAP_DIMENSIONS *entry = bitmap_slot(stock);
    if (entry && entry->Handle != stock) {
        *entry = (BITMAP_DIMENSIONS){
            .Handle = stock, .Width = 1, .Height = 1, .DibBitsPixel = 1, .DibStride = 2
        };
    }
    return dc;
}

GDI32_API HBITMAP CreateCompatibleBitmap(HDC reference, int width, int height)
{
    HBITMAP bitmap = (HBITMAP)(ULONG_PTR)NtGdiCreateCompatibleBitmap(
        reference, width, height);
    remember_bitmap_dimensions(bitmap, width, height);
    return bitmap;
}

GDI32_API HBITMAP CreateBitmap(int width, int height, UINT planes,
                               UINT bits_per_pixel, const void *bits)
{
    HBITMAP bitmap = (HBITMAP)(ULONG_PTR)NtGdiCreateBitmap(width, height,
                                      planes, bits_per_pixel, bits);
    remember_bitmap_dimensions(bitmap, width, height);
    BITMAP_DIMENSIONS *entry = bitmap_dimensions(bitmap);
    if (entry && planes == 1 && bits_per_pixel == 1) {
        entry->DibBitsPixel = 1;
        entry->DibStride = ((UINT)width + 15) / 16 * 2;
    }
    return bitmap;
}

GDI32_API int GetObjectW(HGDIOBJ object, int bytes, LPVOID out)
{
    UINT type = object_type(object);
    if (!object || (out && bytes <= 0)) return 0;
    SV_GDI_OBJECT_INFO *info = gdi_object_info(object);
    if (info && info->Type == type) {
        const void *value = NULL;
        UINT size = 0;
        switch (type) {
        case SV_GDI_TYPE_PEN: size = sizeof(info->Value.Pen); value = &info->Value.Pen; break;
        case SV_GDI_TYPE_BRUSH: size = sizeof(info->Value.Brush); value = &info->Value.Brush; break;
        case SV_GDI_TYPE_FONT: size = sizeof(info->Value.Font); value = &info->Value.Font; break;
        }
        if (value) {
            if (!out) return (int)size;
            UINT copied = (UINT)bytes < size ? (UINT)bytes : size;
            memcpy(out, value, copied);
            return (int)copied;
        }
    }
    if (type != SV_GDI_TYPE_BITMAP) return 0;
    const BITMAP_DIMENSIONS *entry = bitmap_dimensions((HBITMAP)object);
    if (!entry) return 0;
    if (!out) return sizeof(BITMAP);
    if (bytes < (int)sizeof(BITMAP)) return 0;
    BITMAP bitmap = {0};
    bitmap.bmWidth = entry->Width;
    bitmap.bmHeight = entry->Height;
    bitmap.bmWidthBytes = entry->DibStride ? entry->DibStride : entry->Width * 4;
    bitmap.bmPlanes = 1;
    bitmap.bmBitsPixel = entry->DibBitsPixel ? entry->DibBitsPixel : 32;
    bitmap.bmBits = entry->Bits;
    if (entry->DibSection && bytes >= 104) {
        /* GDI returns a DIBSECTION, rather than only BITMAP, for a bitmap
         * created by CreateDIBSection. UIRibbon's image factory uses the
         * trailing DIB metadata to validate and copy ribbon glyphs. */
        BYTE dibsection[104] = {0};
        memcpy(dibsection, &bitmap, sizeof(bitmap));
        DWORD header_size = 40;
        memcpy(dibsection + 32, &header_size, sizeof(header_size));
        memcpy(dibsection + 36, &entry->Width, sizeof(entry->Width));
        LONG signed_height = entry->DibTopDown ? -entry->Height : entry->Height;
        memcpy(dibsection + 40, &signed_height, sizeof(signed_height));
        WORD planes = 1, bit_count = entry->DibBitsPixel ? entry->DibBitsPixel : 32;
        memcpy(dibsection + 44, &planes, sizeof(planes));
        memcpy(dibsection + 46, &bit_count, sizeof(bit_count));
        memcpy(dibsection + 48, &entry->DibCompression, sizeof(DWORD));
        memcpy(dibsection + 52, &entry->DibImageSize, sizeof(DWORD));
        memcpy(dibsection + 64, &entry->DibColorsUsed, sizeof(DWORD));
        memcpy(dibsection + 68, &entry->DibColorsImportant, sizeof(DWORD));
        memcpy(out, dibsection, sizeof(dibsection));
        return sizeof(dibsection);
    }
    memcpy(out, &bitmap, sizeof(bitmap));
    return sizeof(bitmap);
}

GDI32_API int GetObjectA(HGDIOBJ object, int bytes, LPVOID out)
{
    /* The supported BITMAP object has the same layout for both entry points. */
    return GetObjectW(object, bytes, out);
}

typedef struct {
    DWORD Size;
    LONG Width, Height;
    WORD Planes, BitsPixel;
    DWORD Compression, SizeImage;
    LONG XPelsPerMeter, YPelsPerMeter;
    DWORD ClrUsed, ClrImportant;
} SV_BITMAPINFOHEADER;
typedef struct { SV_BITMAPINFOHEADER Header; DWORD Colors[1]; } SV_BITMAPINFO;

GDI32_API int SetDIBits(HDC dc, HBITMAP bitmap, UINT start_scan,
                        UINT scan_lines, const void *bits,
                        const void *bitmap_info, UINT usage)
{
    (void)dc;
    BITMAP_DIMENSIONS *entry = bitmap_dimensions(bitmap);
    const SV_BITMAPINFO *info = (const SV_BITMAPINFO *)bitmap_info;
    if (usage || !entry || !entry->Bits || entry->DibBitsPixel != 32 ||
        !bits || !info ||
        info->Header.BitsPixel != 32 || info->Header.Compression != 0 ||
        info->Header.Width != entry->Width ||
        (info->Header.Height != entry->Height &&
         info->Header.Height != -entry->Height) ||
        start_scan >= (UINT)entry->Height)
        return 0;

    UINT rows = scan_lines;
    if (rows > (UINT)entry->Height - start_scan)
        rows = (UINT)entry->Height - start_scan;
    UINT stride = (UINT)entry->Width * sizeof(UINT32);
    const UINT8 *source = (const UINT8 *)bits;
    for (UINT row = 0; row < rows; ++row) {
        UINT target_row = info->Header.Height > 0
            ? (UINT)entry->Height - 1 - (start_scan + row)
            : start_scan + row;
        memcpy(dib_row(entry, (int)target_row),
               source + (ULONG_PTR)row * stride, stride);
    }
    return (int)rows;
}

GDI32_API HBITMAP CreateDIBSection(HDC dc, const void *info, UINT usage,
                                    void **bits, HANDLE section, DWORD offset)
{
    if (bits) *bits = 0;
    if (!info || usage || section || offset) return 0;
    const SV_BITMAPINFOHEADER *header = (const SV_BITMAPINFOHEADER *)info;
    if (header->Size < sizeof(*header) || header->Width <= 0 ||
        !header->Height || header->Height == (-2147483647L - 1) ||
        header->Planes != 1 || (header->BitsPixel != 32 && header->BitsPixel != 24 && header->BitsPixel != 8) ||
        header->Compression != 0) return 0;
    int height = header->Height < 0 ? -header->Height : header->Height;
    if (header->Width > 4096 || height > 2160) return 0;
    ULONGLONG bytes = (ULONGLONG)(UINT)header->Width * (UINT)height * 4;
    UINT stride = ((UINT)header->Width * (header->BitsPixel / 8) + 3u) & ~3u;
    UINT colors = 0;
    if (header->BitsPixel == 8) {
        colors = header->ClrUsed ? header->ClrUsed : 256;
        if (colors > 256) return 0;
    }
    ULONGLONG dib_bytes = (ULONGLONG)stride * height;
    BOOL needs_conversion = header->BitsPixel != 32 || header->Height > 0;
    if (needs_conversion)
        bytes += dib_bytes + colors * sizeof(DWORD);
    ULONGLONG allocation = (bytes + 0xfff) & ~0xfffULL;
    void *memory = 0;
    if (NtAllocateVirtualMemory((HANDLE)(ULONGLONG)-1, &memory, 0,
                                &allocation, 0x3000, 4) < 0)
        return 0;
    HBITMAP bitmap = CreateCompatibleBitmap(dc, header->Width, height);
    if (!bitmap) {
        (void)NtFreeVirtualMemory((HANDLE)(ULONGLONG)-1, &memory,
                                 &allocation, 0x8000);
        return 0;
    }
    BITMAP_DIMENSIONS *entry = bitmap_dimensions(bitmap);
    if (!entry) {
        DeleteObject(bitmap);
        (void)NtFreeVirtualMemory((HANDLE)(ULONGLONG)-1, &memory,
                                 &allocation, 0x8000);
        return NULL;
    }
    entry->Bits = memory;
    if (needs_conversion)
        entry->RgbBits = (DWORD *)((BYTE *)memory + dib_bytes);
    if (colors) {
        entry->ColorTable = entry->RgbBits + (ULONG_PTR)header->Width * height;
        entry->ColorCount = colors;
        memcpy(entry->ColorTable, (const BYTE *)info + header->Size,
               colors * sizeof(DWORD));
    }
    entry->DibSection = TRUE;
    entry->DibStride = stride;
    entry->DibBitsPixel = header->BitsPixel;
    entry->DibTopDown = header->Height < 0;
    entry->DibCompression = header->Compression;
    entry->DibImageSize = header->SizeImage ? header->SizeImage : (DWORD)dib_bytes;
    entry->DibColorsUsed = header->ClrUsed;
    entry->DibColorsImportant = header->ClrImportant;
    if (bits) *bits = memory;
    return bitmap;
}

GDI32_API HFONT CreateFontIndirectW(const LOGFONTW *logical_font)
{
    HFONT font = (HFONT)(ULONG_PTR)NtGdiHfontCreate(logical_font);
    if (font && logical_font)
        remember_gdi_object((HGDIOBJ)font, SV_GDI_TYPE_FONT,
                            logical_font, sizeof(*logical_font));
    return font;
}

__declspec(dllexport) BOOL SvGdiClearWindowBackground(HDC dc)
{
    return NtGdiClearWindowBackground(dc) != 0;
}

GDI32_API HBRUSH CreatePatternBrush(HBITMAP bitmap)
{
    if (object_type(bitmap) != SV_GDI_TYPE_BITMAP) return NULL;
    const BITMAP_DIMENSIONS *entry = bitmap_dimensions(bitmap);
    if (entry && entry->Bits) {
        HDC dc = CreateCompatibleDC(NULL);
        if (!dc) return NULL;
        SelectObject(dc, bitmap);
        sv_flush_dib(dc);
        DeleteDC(dc);
    }
    return (HBRUSH)(ULONG_PTR)NtGdiCreatePatternBrush(bitmap);
}

GDI32_API HPEN ExtCreatePen(DWORD style, DWORD width, const void *brush,
                             DWORD style_count, const DWORD *styles)
{
    (void)style_count; (void)styles;
    if (!brush) return 0;
    const SV_LOGBRUSH *lb = (const SV_LOGBRUSH *)brush;
    return CreatePen((int)(style & 0xf), width ? (int)width : 1, lb->Color);
}

GDI32_API BOOL GetTextExtentPointW(HDC dc, const WCHAR *text, int count,
                                    LPSIZE size)
{ return GetTextExtentPoint32W(dc, text, count, size); }

static SV_DC_CLIP *sv_dc_clip(HDC dc, BOOL create)
{
    SV_DC_CLIP *available = NULL;
    for (UINT i = 0; i < 128; ++i) {
        if (g_dc_clips[i].Used && g_dc_clips[i].Dc == dc)
            return &g_dc_clips[i];
        if (!g_dc_clips[i].Used && !available)
            available = &g_dc_clips[i];
    }
    if (!create || !available) return NULL;
    available->Used = TRUE;
    available->Dc = dc;
    available->Bounds = (RECT){0, 0, 0, 0};
    return available;
}

static SV_REGION *sv_region(HRGN region)
{
    for (UINT i=0;i<128;i++)if(g_regions[i].Used&&g_regions[i].Handle==region)return &g_regions[i];
    return 0;
}

static void release_region_spans(SV_REGION *region)
{
    if (!region->Spans) return;
    void *base = region->Spans;
    ULONGLONG size = 0;
    (void)NtFreeVirtualMemory((HANDLE)(ULONGLONG)-1, &base, &size, 0x8000);
    region->Spans = NULL;
    region->SpanCount = 0;
}

static int region_complexity(const SV_REGION *region)
{
    if (region->SpanCount > 1) return 3;
    return region->Bounds.left >= region->Bounds.right ||
           region->Bounds.top >= region->Bounds.bottom ? 1 : 2;
}
__declspec(dllimport) UINT64 SvNtGdiClipRect(HDC dc, UINT exclude, const RECT *rect);

static int select_clip_rect(HDC dc, const RECT *bounds)
{
    SV_DC_CLIP *state = sv_dc_clip(dc, FALSE);
    BOOL new_state = bounds && !state;
    if (new_state) {
        state = sv_dc_clip(dc, TRUE);
        if (!state) {
            RtlSetLastWin32Error(8);
            return 0;
        }
    }
    UINT64 result = SvNtGdiClipRect(dc, 0, bounds);
    if (!result) {
        if (new_state) state->Used = FALSE;
        return 0;
    }
    if (!bounds) {
        if (state) state->Used = FALSE;
    } else if (state) {
        state->Bounds = *bounds;
    }
    return (int)result;
}

GDI32_API int SelectClipRgn(HDC dc, HRGN region)
{
    SV_REGION *clip = region ? sv_region(region) : NULL;
    if (region && (!clip || clip->Spans)) return 0;
    return select_clip_rect(dc, clip ? &clip->Bounds : NULL);
}

GDI32_API int ExtSelectClipRgn(HDC dc, HRGN region, int mode)
{
    if (mode == 5 /* RGN_COPY */) return SelectClipRgn(dc, region);
    SV_REGION *clip = sv_region(region);
    if (!clip || clip->Spans || mode != 1 /* RGN_AND */) {
        RtlSetLastWin32Error(mode < 1 || mode > 5 || !clip ? 87 : 50);
        return 0;
    }

    RECT bounds = clip->Bounds;
    SV_DC_CLIP *old = sv_dc_clip(dc, FALSE);
    if (old) {
        if (bounds.left < old->Bounds.left) bounds.left = old->Bounds.left;
        if (bounds.top < old->Bounds.top) bounds.top = old->Bounds.top;
        if (bounds.right > old->Bounds.right) bounds.right = old->Bounds.right;
        if (bounds.bottom > old->Bounds.bottom) bounds.bottom = old->Bounds.bottom;
        if (bounds.right <= bounds.left || bounds.bottom <= bounds.top)
            bounds = (RECT){0};
    }
    return select_clip_rect(dc, &bounds);
}

typedef struct { RECT Bounds; ULONG HasClip; } SV_RESTORED_DC;
GDI32_API HGDIOBJ GetCurrentObject(HDC dc, UINT type);
__declspec(dllimport) UINT64 SvNtGdiSaveDC(HDC dc);
__declspec(dllimport) UINT64 SvNtGdiRestoreDC(HDC dc, int level, BOOL has_slot,
                                             SV_RESTORED_DC *state);

GDI32_API int SaveDC(HDC dc)
{
    return (int)SvNtGdiSaveDC(dc);
}

GDI32_API BOOL RestoreDC(HDC dc, int level)
{
    if (!dc_attr(dc)) return FALSE;
    SV_DC_CLIP *clip = sv_dc_clip(dc, FALSE);
    BOOL new_clip = !clip;
    if (new_clip) clip = sv_dc_clip(dc, TRUE);
    SV_RESTORED_DC state;
    sv_flush_dib(dc);
    if (!SvNtGdiRestoreDC(dc, level, clip != NULL, &state)) {
        if (new_clip && clip) clip->Used = FALSE;
        return FALSE;
    }
    if (clip) {
        clip->Used = state.HasClip != 0;
        if (clip->Used) clip->Bounds = state.Bounds;
    }
    sv_track_dc_bitmap(dc, GetCurrentObject(dc, 7 /* OBJ_BITMAP */));
    sv_flush_dib(dc);
    return TRUE;
}

GDI32_API int GetClipRgn(HDC dc, HRGN region)
{
    SV_DC_CLIP *state = sv_dc_clip(dc, FALSE);
    SV_REGION *target = sv_region(region);
    if (!target) return -1;
    if (!state) return 0;
    release_region_spans(target);
    target->Bounds = state->Bounds;
    return 1;
}

GDI32_API int GetClipBox(HDC dc, RECT *bounds)
{
    return bounds ? (int)SvNtGdiClipRect(dc, 2, bounds) : 0;
}

__declspec(dllexport) BOOL SvGdiUpdateLayer(HANDLE window, HDC source, int x, int y,
                                            DWORD blend, BOOL keyed, COLORREF key)
{
    __declspec(dllimport) UINT64 SvNtUserUpdateLayeredWindow(HANDLE,HDC,int,int,DWORD,BOOL,COLORREF);
    sv_flush_dib(source);
    return SvNtUserUpdateLayeredWindow(window,source,x,y,blend,keyed,key) != 0;
}

GDI32_API BOOL GdiAlphaBlend(HDC destination, int x, int y, int width,
                             int height, HDC source, int source_x,
                             int source_y, int source_width,
                             int source_height, DWORD blend)
{
    if (blend & 0xfe00ffffu || width < 0 || height < 0 ||
        source_width < 0 || source_height < 0) {
        RtlSetLastWin32Error(87);
        return FALSE;
    }
    if (!width || !height || !source_width || !source_height)
        return TRUE;
    sv_flush_dib(source);
    if (source != destination) sv_flush_dib(destination);
    BOOL result = SvNtGdiAlphaBlend(destination, x, y, width, height, source,
                                   source_x, source_y, source_width,
                                   source_height, blend) != 0;
    if (result) sv_read_dib(destination);
    return result;
}

GDI32_API int ExcludeClipRect(HDC dc, int left, int top, int right, int bottom)
{
    const RECT rect = {left, top, right, bottom};
    return (int)SvNtGdiClipRect(dc, 1, &rect);
}

GDI32_API BOOL LPtoDP(HDC dc, POINT *points, int count);

GDI32_API int IntersectClipRect(HDC dc, int left, int top, int right, int bottom)
{
    POINT points[] = {{left, top}, {right, bottom}};
    if (!LPtoDP(dc, points, 2)) return 0;
    RECT bounds = {points[0].x, points[0].y, points[1].x, points[1].y};
    const SV_DC_CLIP *state = sv_dc_clip(dc, FALSE);
    if (state) {
        const RECT *clip = &state->Bounds;
        if (bounds.left < clip->left) bounds.left = clip->left;
        if (bounds.top < clip->top) bounds.top = clip->top;
        if (bounds.right > clip->right) bounds.right = clip->right;
        if (bounds.bottom > clip->bottom) bounds.bottom = clip->bottom;
    }
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top)
        bounds = (RECT){0};
    return select_clip_rect(dc, &bounds);
}

GDI32_API HRGN CreateRectRgn(int left,int top,int right,int bottom)
{
    for(UINT i=0;i<128;i++)if(!g_regions[i].Used){
        g_regions[i].Used=TRUE;g_regions[i].Handle=(HRGN)&g_regions[i];
        g_regions[i].Bounds=(RECT){left,top,right,bottom};return g_regions[i].Handle;}
    return 0;
}
GDI32_API HRGN CreateRectRgnIndirect(const RECT *rect)
{ return rect?CreateRectRgn(rect->left,rect->top,rect->right,rect->bottom):0; }

#include "GdiPolygonRegions.inc"

GDI32_API HRGN ExtCreateRegion(const void *transform, DWORD bytes,
                                const void *data)
{
    if (transform || !data || bytes < 48) return 0;
    const DWORD *header = (const DWORD *)data;
    if (header[0] != 32 || header[1] != 1 || header[2] != 1 ||
        header[3] != 16)
        return 0;
    const RECT *rectangle = (const RECT *)((const UINT8 *)data + 32);
    return CreateRectRgn(rectangle->left, rectangle->top,
                         rectangle->right, rectangle->bottom);
}
GDI32_API int OffsetRgn(HRGN region, int dx, int dy)
{
    SV_REGION *r = sv_region(region);
    if (!r) return 0;
    INT64 shifted[] = {
        (INT64)r->Bounds.left + dx, (INT64)r->Bounds.top + dy,
        (INT64)r->Bounds.right + dx, (INT64)r->Bounds.bottom + dy,
    };
    for (UINT i = 0; i < 4; ++i)
        if (shifted[i] < -2147483648LL || shifted[i] > 2147483647LL)
            return 0;
    for (DWORD i = 0; i < r->SpanCount; ++i) {
        r->Spans[i].left += dx; r->Spans[i].right += dx;
        r->Spans[i].top += dy; r->Spans[i].bottom += dy;
    }
    r->Bounds.left += dx; r->Bounds.right += dx;
    r->Bounds.top += dy; r->Bounds.bottom += dy;
    return region_complexity(r);
}
GDI32_API BOOL SetRectRgn(HRGN region,int left,int top,int right,int bottom)
{ SV_REGION*r=sv_region(region);if(!r)return FALSE;release_region_spans(r);r->Bounds=(RECT){left,top,right,bottom};return TRUE; }
GDI32_API int GetRgnBox(HRGN region,LPRECT rect)
{ SV_REGION*r=sv_region(region);if(!r||!rect)return 0;*rect=r->Bounds;return region_complexity(r); }

GDI32_API DWORD GetRegionData(HRGN region, DWORD bytes, void *data)
{
    SV_REGION *r = sv_region(region);
    if (!r) return 0;
    if (r->Spans) {
        DWORD header_size = 32;
        DWORD span_bytes = r->SpanCount * sizeof(RECT);
        DWORD required = header_size + span_bytes;
        if (!data) return required;
        if (bytes < required) return 0;
        DWORD header[] = {header_size, 1, r->SpanCount, span_bytes};
        memcpy(data, header, sizeof(header));
        memcpy((BYTE *)data + sizeof(header), &r->Bounds, sizeof(RECT));
        memcpy((BYTE *)data + header_size, r->Spans, span_bytes);
        return required;
    }
    const DWORD required = 48;
    if (!data || bytes < required) return required;
    struct {
        DWORD size, type, count, region_bytes;
        RECT bounds;
        RECT rectangle;
    } result = {32, 1, 1, 16, r->Bounds, r->Bounds};
    memcpy(data, &result, sizeof(result));
    return required;
}
static int subtract_region_rect(SV_REGION *destination, RECT outer, RECT cut)
{
    if (cut.left < outer.left) cut.left = outer.left;
    if (cut.top < outer.top) cut.top = outer.top;
    if (cut.right > outer.right) cut.right = outer.right;
    if (cut.bottom > outer.bottom) cut.bottom = outer.bottom;

    RECT parts[4];
    DWORD count = 0;
    if (outer.left < outer.right && outer.top < outer.bottom) {
        if (cut.left >= cut.right || cut.top >= cut.bottom) {
            parts[count++] = outer;
        } else {
            if (outer.top < cut.top)
                parts[count++] = (RECT){outer.left, outer.top, outer.right, cut.top};
            if (outer.left < cut.left)
                parts[count++] = (RECT){outer.left, cut.top, cut.left, cut.bottom};
            if (cut.right < outer.right)
                parts[count++] = (RECT){cut.right, cut.top, outer.right, cut.bottom};
            if (cut.bottom < outer.bottom)
                parts[count++] = (RECT){outer.left, cut.bottom, outer.right, outer.bottom};
        }
    }

    void *spans = NULL;
    if (count > 1) {
        ULONGLONG bytes = count * sizeof(*parts);
        if (NtAllocateVirtualMemory((HANDLE)(ULONG_PTR)-1, &spans, 0,
                                    &bytes, 0x3000, 4) < 0)
            return 0;
        memcpy(spans, parts, count * sizeof(*parts));
    }
    release_region_spans(destination);
    destination->Bounds = count ? parts[0] : (RECT){0};
    for (DWORD i = 1; i < count; ++i) {
        RECT *bounds = &destination->Bounds;
        if (parts[i].left < bounds->left) bounds->left = parts[i].left;
        if (parts[i].top < bounds->top) bounds->top = parts[i].top;
        if (parts[i].right > bounds->right) bounds->right = parts[i].right;
        if (parts[i].bottom > bounds->bottom) bounds->bottom = parts[i].bottom;
    }
    destination->Spans = spans;
    destination->SpanCount = spans ? count : 0;
    return region_complexity(destination);
}

GDI32_API int CombineRgn(HRGN dst,HRGN src1,HRGN src2,int mode)
{
    SV_REGION*d=sv_region(dst),*a=sv_region(src1),*b=sv_region(src2);if(!d||!a)return 0;
    if (a->Spans || (mode != 5 && b && b->Spans)) return 0;
    if (mode == 4 /* RGN_DIFF */)
        return b ? subtract_region_rect(d, a->Bounds, b->Bounds) : 0;
    release_region_spans(d);
    if(mode==5||!b)d->Bounds=a->Bounds;
    else if(mode==1){RECT*r=&d->Bounds,*x=&a->Bounds,*y=&b->Bounds;
        r->left=x->left>y->left?x->left:y->left;r->top=x->top>y->top?x->top:y->top;
        r->right=x->right<y->right?x->right:y->right;r->bottom=x->bottom<y->bottom?x->bottom:y->bottom;
        if(r->right<r->left)r->right=r->left;if(r->bottom<r->top)r->bottom=r->top;
    }else{RECT*x=&a->Bounds,*y=&b->Bounds;d->Bounds=(RECT){
        x->left<y->left?x->left:y->left,x->top<y->top?x->top:y->top,
        x->right>y->right?x->right:y->right,x->bottom>y->bottom?x->bottom:y->bottom};}
    return d->Bounds.right<=d->Bounds.left||d->Bounds.bottom<=d->Bounds.top?1:2;
}
static BOOL same_region_rect(const RECT *a, const RECT *b)
{
    return a->left == b->left && a->top == b->top &&
           a->right == b->right && a->bottom == b->bottom;
}

GDI32_API BOOL EqualRgn(HRGN first,HRGN second)
{
    SV_REGION *a = sv_region(first), *b = sv_region(second);
    if (!a || !b || a->SpanCount != b->SpanCount ||
        !same_region_rect(&a->Bounds, &b->Bounds))
        return FALSE;
    for (DWORD i = 0; i < a->SpanCount; ++i)
        if (!same_region_rect(&a->Spans[i], &b->Spans[i])) return FALSE;
    return TRUE;
}

GDI32_API DWORD SetLayout(HDC dc, DWORD layout)
{
    /* Left-to-right drawing matches the DC coordinate model currently
     * implemented by Svindows. Reject RTL and invalid reserved bits. */
    if (object_type(dc) != SV_GDI_TYPE_DC || layout != 0)
        return 0xffffffffu;
    return 0;
}

static void sv_track_dc_bitmap(HDC dc,HBITMAP bitmap)
{
    UINT slot=0;
    for(UINT i=0;i<128;i++)if(g_dc_bitmaps[i].Dc==dc){slot=i;goto found;}
    for(UINT i=0;i<128;i++)if(!g_dc_bitmaps[i].Dc){slot=i;goto found;}
    return;
found:g_dc_bitmaps[slot].Dc=bitmap?dc:0;g_dc_bitmaps[slot].Bitmap=bitmap;
}

static BITMAP_DIMENSIONS *selected_dib(HDC dc)
{
    if (!dc) return NULL;
    for (UINT i = 0; i < 128; ++i) {
        if (g_dc_bitmaps[i].Dc != dc) continue;
        BITMAP_DIMENSIONS *entry = bitmap_dimensions(g_dc_bitmaps[i].Bitmap);
        return entry && entry->Bits ? entry : NULL;
    }
    return NULL;
}

GDI32_API UINT GetDIBColorTable(HDC dc, UINT start, UINT count, DWORD *colors)
{
    const BITMAP_DIMENSIONS *entry = selected_dib(dc);
    if (!entry || !colors || start >= entry->ColorCount) return 0;
    if (count > entry->ColorCount - start) count = entry->ColorCount - start;
    memcpy(colors, entry->ColorTable + start, count * sizeof(*colors));
    return count;
}

GDI32_API UINT SetDIBColorTable(HDC dc, UINT start, UINT count, const DWORD *colors)
{
    BITMAP_DIMENSIONS *entry = selected_dib(dc);
    if (!entry || !colors || start >= entry->ColorCount) return 0;
    if (count > entry->ColorCount - start) count = entry->ColorCount - start;
    memcpy(entry->ColorTable + start, colors, count * sizeof(*colors));
    return count;
}

static BYTE *dib_row(const BITMAP_DIMENSIONS *entry, int y)
{
    int row = entry->DibTopDown ? y : entry->Height - 1 - y;
    return (BYTE *)entry->Bits + (ULONG_PTR)row * entry->DibStride;
}

static void sv_flush_dib(HDC dc)
{
    const BITMAP_DIMENSIONS *entry = selected_dib(dc);
    if (!entry) return;
    const DWORD *pixels = entry->Bits;
    if (entry->RgbBits) {
        DWORD *rgb = entry->RgbBits;
        for (int y = 0; y < entry->Height; ++y) {
            const BYTE *row = dib_row(entry, y);
            if (entry->DibBitsPixel == 32) {
                memcpy(rgb, row, (ULONG_PTR)entry->Width * sizeof(*rgb));
                rgb += entry->Width;
            } else if (entry->ColorTable) {
                for (int x = 0; x < entry->Width; ++x)
                    *rgb++ = row[x] < entry->ColorCount ? entry->ColorTable[row[x]] : 0;
            } else {
                for (int x = 0; x < entry->Width; ++x, row += 3)
                    *rgb++ = (DWORD)row[0] | (DWORD)row[1] << 8 | (DWORD)row[2] << 16;
            }
        }
        pixels = entry->RgbBits;
    }
    (void)NtGdiBlitUserBuffer(dc, pixels, entry->Width, entry->Height,
                             0, 0, entry->Width, entry->Height);
}

__declspec(dllimport) UINT64 NtGdiReadUserBuffer(HDC,void*,UINT,UINT);
static BYTE dib_nearest_index(const BITMAP_DIMENSIONS *entry, DWORD pixel)
{
    UINT best = 0, minimum = (UINT)-1;
    for (UINT i = 0; i < entry->ColorCount; ++i) {
        DWORD color = entry->ColorTable[i];
        int r = (int)((pixel >> 16) & 255) - (int)((color >> 16) & 255);
        int g = (int)((pixel >> 8) & 255) - (int)((color >> 8) & 255);
        int b = (int)(pixel & 255) - (int)(color & 255);
        UINT distance = r * r + g * g + b * b;
        if (!distance) return (BYTE)i;
        if (distance < minimum) {
            minimum = distance;
            best = i;
        }
    }
    return (BYTE)best;
}

static void sv_read_dib(HDC dc)
{
    const BITMAP_DIMENSIONS *entry = selected_dib(dc);
    if (!entry) return;
    if (!entry->RgbBits) {
        NtGdiReadUserBuffer(dc, entry->Bits, entry->Width, entry->Height);
        return;
    }
    if (!NtGdiReadUserBuffer(dc, entry->RgbBits, entry->Width, entry->Height))
        return;
    const DWORD *rgb = entry->RgbBits;
    for (int y = 0; y < entry->Height; ++y) {
        BYTE *row = dib_row(entry, y);
        if (entry->DibBitsPixel == 32) {
            memcpy(row, rgb, (ULONG_PTR)entry->Width * sizeof(*rgb));
            rgb += entry->Width;
        } else if (entry->ColorTable) {
            for (int x = 0; x < entry->Width; ++x, ++rgb) {
                UINT index = row[x];
                if (index >= entry->ColorCount ||
                    ((entry->ColorTable[index] ^ *rgb) & 0xffffffu))
                    row[x] = dib_nearest_index(entry, *rgb);
            }
        } else {
            for (int x = 0; x < entry->Width; ++x, ++rgb, row += 3) {
                row[0] = (BYTE)*rgb;
                row[1] = (BYTE)(*rgb >> 8);
                row[2] = (BYTE)(*rgb >> 16);
            }
        }
    }
}

GDI32_API BOOL DeleteDC(HDC hdc)
{
    if (!hdc)
        return FALSE;
    /* DeleteDC is NtGdiDeleteObjectApp on a DC handle, which is what win32k
     * itself does. The kernel refuses to free an object still selected into a
     * device context, so this cannot strand a live DC. */
    if (!NtGdiDeleteObjectApp((ULONG)(ULONG_PTR)hdc))
        return FALSE;
    SV_DC_CLIP *clip = sv_dc_clip(hdc, FALSE);
    if (clip) clip->Used = FALSE;
    sv_track_dc_bitmap(hdc, 0);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Objects                                                             */
/* ------------------------------------------------------------------ */

GDI32_API HBRUSH CreateSolidBrush(COLORREF colour)
{
    HBRUSH brush = (HBRUSH)(ULONG_PTR)NtGdiCreateSolidBrush(colour, 0);
    SV_LOGBRUSH value = {0, colour, 0};
    remember_gdi_object((HGDIOBJ)brush, SV_GDI_TYPE_BRUSH, &value, sizeof(value));
    return brush;
}
GDI32_API COLORREF SetDCBrushColor(HDC dc, COLORREF color)
{
    ULONG *attrs = dc_attr(dc);
    if (!attrs) return CLR_INVALID;
    COLORREF previous = attrs[DCATTR_CRBRUSH / sizeof(*attrs)];
    attrs[DCATTR_CRBRUSH / sizeof(*attrs)] = color;
    attrs[DCATTR_ULBRUSH / sizeof(*attrs)] = color;
    return previous;
}
GDI32_API HBRUSH CreateDIBPatternBrushPt(const void *packed_dib,UINT usage)
{
    (void)packed_dib;(void)usage;RtlSetLastWin32Error(50);return NULL;
}
GDI32_API HBRUSH CreateHatchBrush(int style,COLORREF colour)
{
    (void)style;(void)colour;RtlSetLastWin32Error(50);return NULL;
}
GDI32_API UINT GetObjectType(HGDIOBJ object)
{
    switch (object_type(object)) {
    case SV_GDI_TYPE_PEN:    return 1; /* OBJ_PEN */
    case SV_GDI_TYPE_BRUSH:  return 2; /* OBJ_BRUSH */
    case SV_GDI_TYPE_DC:     return 3; /* OBJ_DC */
    case SV_GDI_TYPE_FONT:   return 6; /* OBJ_FONT */
    case SV_GDI_TYPE_BITMAP: return 7; /* OBJ_BITMAP */
    case SV_GDI_TYPE_REGION: return 8; /* OBJ_REGION */
    default:                return 0;
    }
}
GDI32_API BOOL SetColorAdjustment(HDC dc,const void *adjustment)
{
    (void)adjustment;return dc_attr(dc)!=0;
}

GDI32_API HPEN CreatePen(int style, int width, COLORREF colour)
{
    /* NtGdiCreatePen(style, width, colour, hbrush) records the colour and
     * whether the pen is hollow (PS_NULL); width and style beyond that are not
     * modelled by the kernel's one-pixel rasteriser. */
    HPEN pen = (HPEN)(ULONG_PTR)NtGdiCreatePen(style, width, colour, 0);
    SV_LOGPEN value = {(DWORD)style, {width, 0}, colour};
    remember_gdi_object((HGDIOBJ)pen, SV_GDI_TYPE_PEN, &value, sizeof(value));
    return pen;
}

GDI32_API HGDIOBJ SelectObject(HDC hdc, HGDIOBJ object)
{
    /* One Win32 entry point, four typed kernel services: the object type comes
     * from the shared handle table. A stock-object handle created by this DLL
     * is a real brush/pen/font, so it takes the same path. */
    switch (object_type(object)) {
    case SV_GDI_TYPE_BRUSH: {
        if (!dc_attr(hdc)) return NULL;
        /* An implicit DC brush still needs a restorable handle. Callers
         * select it back before deleting the temporary drawing brush. */
        HGDIOBJ previous = (HGDIOBJ)(ULONG_PTR)NtGdiSelectBrush(hdc, (HBRUSH)object);
        return previous ? previous : GetStockObject(DC_BRUSH);
    }
    case SV_GDI_TYPE_PEN:
        return (HGDIOBJ)(ULONG_PTR)NtGdiSelectPen(hdc, (HPEN)object);
    case SV_GDI_TYPE_FONT: {
        if (!dc_attr(hdc)) return NULL;
        HGDIOBJ previous = (HGDIOBJ)(ULONG_PTR)NtGdiSelectFont(hdc, (HFONT)object);
        return previous ? previous : GetStockObject(SYSTEM_FONT);
    }
    case SV_GDI_TYPE_BITMAP:
    {
        HGDIOBJ previous=(HGDIOBJ)(ULONG_PTR)NtGdiSelectBitmap(hdc,(HBITMAP)object);
        if(previous||object)sv_track_dc_bitmap(hdc,(HBITMAP)object);
        return previous;
    }
    default:
        /* Also the "handle belongs to another process or is not a GDI object"
         * case: deleting or selecting it would corrupt the drawing state. */
        return NULL;
    }
}

#include "GdiPalettes.inc"

GDI32_API HGDIOBJ GetCurrentObject(HDC dc, UINT type)
{
    if (type == 5 /* OBJ_PAL */) {
        ULONG *attr = dc_attr(dc);
        return attr ? selected_palette(attr) : NULL;
    }
    UINT native_type;
    switch (type) {
    case 1: native_type = SV_GDI_TYPE_PEN; break;    /* OBJ_PEN */
    case 2: native_type = SV_GDI_TYPE_BRUSH; break;  /* OBJ_BRUSH */
    case 6: native_type = SV_GDI_TYPE_FONT; break;   /* OBJ_FONT */
    case 7: native_type = SV_GDI_TYPE_BITMAP; break; /* OBJ_BITMAP */
    default: RtlSetLastWin32Error(87); return NULL;
    }
    HGDIOBJ selected = (HGDIOBJ)(ULONG_PTR)NtGdiGetDCObject(dc, (int)native_type);
    if (!selected && native_type == SV_GDI_TYPE_FONT && dc_attr(dc))
        return GetStockObject(SYSTEM_FONT);
    return selected;
}

/* Stock objects this DLL materialised, so DeleteObject can leave them alone
 * exactly like the real stock table does. */
#define SV_STOCK_SLOTS 16
static HGDIOBJ g_stock[SV_STOCK_SLOTS];
static UINT    g_stock_count;

static BOOL is_stock(HGDIOBJ object)
{
    for (UINT i = 0; i < g_stock_count; i++)
        if (g_stock[i] == object)
            return TRUE;
    return FALSE;
}

static HGDIOBJ remember_stock(HGDIOBJ object)
{
    if (object && g_stock_count < SV_STOCK_SLOTS)
        g_stock[g_stock_count++] = object;
    return object;
}

GDI32_API BOOL DeleteObject(HGDIOBJ object)
{
    if (!object)
        return FALSE;
    SV_REGION *region=sv_region((HRGN)object);
    if(region){release_region_spans(region);region->Used=FALSE;region->Handle=0;return TRUE;}
    SV_PALETTE *palette = lookup_palette(object);
    if (palette) {
        if (palette == &g_default_palette) return TRUE;
        void *base = palette->Entries;
        ULONGLONG bytes = 0;
        if (NtFreeVirtualMemory((HANDLE)(ULONG_PTR)-1, &base, &bytes, 0x8000) < 0)
            return FALSE;
        *palette = (SV_PALETTE){0};
        return TRUE;
    }
    /* Deleting a stock object is a documented no-op that succeeds. */
    if (is_stock(object))
        return TRUE;
    /* The kernel answers 0 when the object is still selected into a DC, which
     * is the documented failure for DeleteObject. */
    if (!NtGdiDeleteObjectApp((ULONG)(ULONG_PTR)object))
        return FALSE;
    BITMAP_DIMENSIONS *entry = bitmap_dimensions((HBITMAP)object);
    if (entry) {
        if (entry->BorrowedBits ? entry->RgbBits != NULL : entry->Bits != NULL) {
            void *base = entry->BorrowedBits ? entry->RgbBits : entry->Bits;
            ULONGLONG size = 0;
            (void)NtFreeVirtualMemory((HANDLE)(ULONGLONG)-1, &base, &size, 0x8000);
        }
        *entry = (BITMAP_DIMENSIONS){0};
    }
    SV_GDI_OBJECT_INFO *info = gdi_object_info(object);
    if (info) *info = (SV_GDI_OBJECT_INFO){0};
    return TRUE;
}

GDI32_API HGDIOBJ GetStockObject(int index)
{
    /* Lazily created once per index; see the file comment. NULL is the honest
     * answer for a stock object this build cannot represent. */
    static HGDIOBJ cache[DC_PEN + 1];
    switch (index) {
    case 15: /* DEFAULT_PALETTE */
        return SV_DEFAULT_PALETTE;
    case WHITE_BRUSH:
    case LTGRAY_BRUSH:
    case GRAY_BRUSH:
    case DKGRAY_BRUSH:
    case BLACK_BRUSH:
        if (!cache[index]) {
            static const COLORREF colours[] = {0x00FFFFFF, 0x00C0C0C0, 0x00808080,
                                               0x00404040, 0x00000000};
            cache[index] = remember_stock(CreateSolidBrush(colours[index]));
        }
        return cache[index];
    case NULL_BRUSH:
        if (!cache[index]) {
            cache[index] = remember_stock((HGDIOBJ)(ULONG_PTR)NtGdiCreatePatternBrush(NULL));
            SV_LOGBRUSH value = {1, 0, 0};
            remember_gdi_object(cache[index], SV_GDI_TYPE_BRUSH, &value, sizeof(value));
        }
        return cache[index];
    case DC_BRUSH:
        if (!cache[index]) {
            cache[index] = remember_stock((HGDIOBJ)(ULONG_PTR)NtGdiCreateSolidBrush(
                0x00ffffff, 0xffffffffu));
            SV_LOGBRUSH value = {0, 0x00ffffff, 0};
            remember_gdi_object(cache[index], SV_GDI_TYPE_BRUSH, &value, sizeof(value));
        }
        return cache[index];
    case WHITE_PEN:
    case BLACK_PEN:
    case NULL_PEN:
        if (!cache[index]) {
            COLORREF colour = index == WHITE_PEN ? 0x00FFFFFF : 0x00000000;
            int style = index == NULL_PEN ? PS_NULL : PS_SOLID;
            cache[index] = remember_stock(CreatePen(style, 1, colour));
        }
        return cache[index];
    case DEFAULT_GUI_FONT:
    case SYSTEM_FONT:
    case ANSI_VAR_FONT:
    case ANSI_FIXED_FONT:
    case SYSTEM_FIXED_FONT:
    case OEM_FIXED_FONT:
    case DEVICE_DEFAULT_FONT:
        /* One bitmap font exists in the kernel, so every logical font handle
         * selects it. Always a real object: SelectObject must accept it. */
        if (!cache[index]) {
            cache[index] = remember_stock((HGDIOBJ)(ULONG_PTR)NtGdiHfontCreate(NULL));
            LOGFONTW value = {0};
            value.lfHeight = -20;
            value.lfWeight = 400;
            value.lfCharSet = 1;
            remember_gdi_object(cache[index], SV_GDI_TYPE_FONT, &value, sizeof(value));
        }
        return cache[index];
    default:
        /* DC_PEN is not represented. */
        return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Device capabilities                                                 */
/* ------------------------------------------------------------------ */

GDI32_API int GetDeviceCaps(HDC hdc, int index)
{
    /* Answered by the kernel from the framebuffer geometry and the one display
     * format this build supports; a DC that does not belong to this process
     * yields 0 rather than a fabricated capability. */
    return NtGdiGetDeviceCaps(hdc, index);
}

GDI32_API UINT GetSystemPaletteEntries(HDC dc, UINT start, UINT count,
                                      void *entries)
{
    /* Svindows display and memory DCs use truecolor raster surfaces. A DIB's
     * color table is separate from a device-wide hardware palette. */
    (void)dc;
    (void)start;
    (void)count;
    (void)entries;
    return 0;
}

#include "GdiDraw.inc"
#include "GdiMetafile.inc"
#include "GdiFonts.inc"
#include "GdiMapping.inc"
#include "GdiPrint.inc"

__declspec(dllexport) int SvGdiDrawTextW(HDC dc, const WCHAR *text,
                                         int count, LPRECT rect, UINT format)
{ return DrawTextW(dc, text, count, rect, format); }

__declspec(dllimport) UINT64 SvNtGdiRedirectedSurface(HANDLE, DWORD, UINT64, DWORD *);

DWORD DwmQueryCompositionId(void)
{ return (DWORD)SvNtGdiRedirectedSurface(NULL, 0, 0, NULL); }

BOOL DwmHLsurfSetPresentFlags(HANDLE surface, DWORD flags)
{ return SvNtGdiRedirectedSurface(surface, 1, flags, NULL) != 0; }

BOOL DwmHLSurfOpenCompositorRef(HANDLE surface)
{ return SvNtGdiRedirectedSurface(surface, 7, 0, NULL) != 0; }

BOOL DwmHLSurfCloseCompositorRef(HANDLE surface)
{ return SvNtGdiRedirectedSurface(surface, 8, 0, NULL) != 0; }

BOOL DwmHLSurfGetDirtyRgn(HANDLE surface, UINT64 update, HRGN *dirty, HRGN *scroll, DWORD *flags)
{
    DWORD data[5];
    HRGN region = dirty ? CreateRectRgn(0, 0, 0, 0) : NULL;
    if (dirty && !region) return FALSE;
    if (!SvNtGdiRedirectedSurface(surface, 4, update, data)) {
        if (region) DeleteObject(region);
        return FALSE;
    }
    if (region) {
        if (data[2] && data[3]) SetRectRgn(region, data[0], data[1], data[2], data[3]);
        else { DeleteObject(region); region = NULL; }
        *dirty = region;
    }
    if (scroll) *scroll = NULL;
    if (flags) *flags = data[4];
    return TRUE;
}

GDI32_API BOOL RectInRegion(HRGN region, const RECT *rect)
{
    SV_REGION *r = sv_region(region);
    if (!r || !rect || rect->right <= rect->left || rect->bottom <= rect->top) return FALSE;
    DWORD count = r->SpanCount ? r->SpanCount : 1;
    const RECT *spans = r->SpanCount ? r->Spans : &r->Bounds;
    for (DWORD i = 0; i < count; ++i) {
        const RECT *s = &spans[i];
        if (s->right > s->left && s->bottom > s->top &&
            rect->left < s->right && rect->right > s->left &&
            rect->top < s->bottom && rect->bottom > s->top) return TRUE;
    }
    return FALSE;
}

GDI32_API BOOL PtInRegion(HRGN region, int x, int y)
{
    if (x == 0x7fffffff || y == 0x7fffffff) return FALSE;
    RECT point = {x, y, x + 1, y + 1};
    return RectInRegion(region, &point);
}

#include "GdiDisplay.inc"
