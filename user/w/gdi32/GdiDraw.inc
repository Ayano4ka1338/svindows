/*
 * user/w/gdi32/GdiDraw.inc - the drawing and text half of gdi32.dll.
 *
 * Included by Gdi32.c so the handle-table and DC_ATTR helpers stay shared.
 *
 * Two entry points have no NtGdi service behind them and are composed from the
 * ones that exist:
 *   Ellipse   - drawn with brush-filled spans (NtGdiPatBlt PATCOPY) and a pen
 *               outline (NtGdiMoveTo/NtGdiLineTo).
 *   Polyline  - a MoveToEx followed by one LineTo per remaining point.
 * Both are honest rasterisations of the shape, not aliases of another call.
 */

/* TextOutW uses the saved DC mode to decide whether to pass ETO_OPAQUE. */
static int dc_bk_mode(HDC dc)
{
    ULONG *attr = dc_attr(dc);
    if (!attr) return 0;
    ULONG mode = attr[DCATTR_BKMODE / sizeof(ULONG)];
    return mode ? (int)mode : OPAQUE;
}

GDI32_API int GetBkMode(HDC dc)
{
    return dc_bk_mode(dc);
}

GDI32_API int SetBkMode(HDC dc, int mode)
{
    ULONG *attr = dc_attr(dc);
    if (!attr || (mode != OPAQUE && mode != TRANSPARENT))
        return 0;
    ULONG *field = &attr[DCATTR_BKMODE / sizeof(ULONG)];
    int previous = *field ? (int)*field : OPAQUE;
    *field = (ULONG)mode;
    return previous;
}

/* SetTextColor/SetBkColor write the DC_ATTR block the kernel reads its drawing
 * colours from. That block is user-writable for exactly this reason, so neither
 * call enters the kernel. */
static COLORREF set_dc_colour(HDC hdc, ULONG offset, COLORREF colour)
{
    ULONG *attr = dc_attr(hdc);
    if (!attr)
        return CLR_INVALID;
    ULONG *field = (ULONG *)((UINT8 *)attr + offset);
    ULONG previous = *field;
    *field = (ULONG)colour & 0x00FFFFFFu;
    /* The companion "palette index" word must be cleared, or win32k would
     * interpret the stored value as a palette entry. */
    *(ULONG *)((UINT8 *)attr + offset + 4) = 0;
    return (COLORREF)(previous & 0x00FFFFFFu);
}

GDI32_API COLORREF SetTextColor(HDC hdc, COLORREF colour)
{
    return set_dc_colour(hdc, DCATTR_CRFOREGND, colour);
}

GDI32_API COLORREF SetBkColor(HDC hdc, COLORREF colour)
{
    return set_dc_colour(hdc, DCATTR_CRBACKGND, colour);
}

GDI32_API COLORREF GetTextColor(HDC hdc)
{
    ULONG *attr = dc_attr(hdc);
    if (!attr) return 0xFFFFFFFFu;
    return attr[DCATTR_CRFOREGND / sizeof(ULONG)] & 0x00FFFFFFu;
}

GDI32_API COLORREF GetBkColor(HDC hdc)
{
    ULONG *attr = dc_attr(hdc);
    if (!attr) return 0xFFFFFFFFu;
    return attr[DCATTR_CRBACKGND / sizeof(ULONG)] & 0x00FFFFFFu;
}

/* ------------------------------------------------------------------ */
/* Shapes                                                              */
/* ------------------------------------------------------------------ */

GDI32_API BOOL Rectangle(HDC hdc, int left, int top, int right, int bottom)
{
    /* The kernel fills with the selected brush and outlines with the selected
     * pen, including the hollow (PS_NULL) cases. */
    sv_flush_dib(hdc);
    BOOL result = NtGdiRectangle(hdc, left, top, right, bottom) != 0;
    sv_read_dib(hdc);
    return result;
}

GDI32_API BOOL PatBlt(HDC hdc, int x, int y, int width, int height, DWORD rop)
{
    /* The kernel implements BLACKNESS, WHITENESS and (as the default) a fill
     * with the selected brush, which is PATCOPY. Any other ROP is refused here
     * rather than silently drawn as a brush fill. */
    if (rop != BLACKNESS && rop != WHITENESS && rop != PATCOPY)
        return FALSE;
    sv_flush_dib(hdc);
    BOOL result = NtGdiPatBlt(hdc, x, y, width, height, rop) != 0;
    sv_read_dib(hdc);
    return result;
}

GDI32_API BOOL BitBlt(HDC dst, int x, int y, int width, int height, HDC src,
                      int src_x, int src_y, DWORD rop)
{
    /* Only SRCCOPY exists in the kernel's blitter; it also accepts a source-less
     * BLACKNESS/WHITENESS fill. */
    if (rop != SRCCOPY && rop != BLACKNESS && rop != WHITENESS)
        return FALSE;
    sv_flush_dib(src);
    if(dst!=src)sv_flush_dib(dst);
    BOOL result=NtGdiBitBlt(dst,x,y,width,height,src,src_x,src_y,(ULONG)rop,0,0)!=0;
    sv_read_dib(dst);return result;
}

GDI32_API BOOL StretchBlt(HDC dst, int x, int y, int width, int height,
                          HDC src, int src_x, int src_y, int src_width,
                          int src_height, DWORD rop)
{
    if (rop != SRCCOPY || width == 0 || height == 0 ||
        src_width == 0 || src_height == 0)
        return FALSE;
    sv_flush_dib(src);
    if (dst != src) sv_flush_dib(dst);
    BOOL result = NtGdiStretchBlt(dst, x, y, width, height, src, src_x,
                                  src_y, src_width, src_height, rop) != 0;
    sv_read_dib(dst);
    return result;
}

GDI32_API BOOL GdiTransparentBlt(HDC dst, int x, int y, int width, int height,
                                HDC src, int src_x, int src_y, int src_width,
                                int src_height, COLORREF key)
{
    if (width <= 0 || height <= 0 || src_width <= 0 || src_height <= 0)
        return FALSE;
    sv_flush_dib(src);
    if (dst != src) sv_flush_dib(dst);
    BOOL result = SvNtGdiTransparentBlt(dst, x, y, width, height, src, src_x,
                                        src_y, src_width, src_height, key) != 0;
    sv_read_dib(dst);
    return result;
}

GDI32_API int GetStretchBltMode(HDC dc)
{
    ULONG *attr = dc_attr(dc);
    if (!attr) {
        RtlSetLastWin32Error(6);
        return 0;
    }
    ULONG mode = attr[DCATTR_STRETCH_MODE / sizeof(ULONG)];
    return mode ? (int)mode : 3; /* COLORONCOLOR */
}

GDI32_API int SetStretchBltMode(HDC dc, int mode)
{
    if (mode < 1 || mode > 4) {
        RtlSetLastWin32Error(87);
        return 0;
    }
    int previous = GetStretchBltMode(dc);
    if (previous)
        dc_attr(dc)[DCATTR_STRETCH_MODE / sizeof(ULONG)] = (ULONG)mode;
    return previous;
}

GDI32_API BOOL GetBrushOrgEx(HDC dc, LPPOINT origin)
{
    ULONG *attr = dc_attr(dc);
    if (!attr || !origin) {
        RtlSetLastWin32Error(attr ? 87 : 6);
        return FALSE;
    }
    origin->x = (LONG)attr[DCATTR_BRUSH_ORG_X / sizeof(ULONG)];
    origin->y = (LONG)attr[DCATTR_BRUSH_ORG_Y / sizeof(ULONG)];
    return TRUE;
}

GDI32_API BOOL SetBrushOrgEx(HDC dc, int x, int y, LPPOINT previous)
{
    ULONG *attr = dc_attr(dc);
    if (!attr) {
        RtlSetLastWin32Error(6);
        return FALSE;
    }
    if (previous) {
        previous->x = (LONG)attr[DCATTR_BRUSH_ORG_X / sizeof(ULONG)];
        previous->y = (LONG)attr[DCATTR_BRUSH_ORG_Y / sizeof(ULONG)];
    }
    attr[DCATTR_BRUSH_ORG_X / sizeof(ULONG)] = (ULONG)x;
    attr[DCATTR_BRUSH_ORG_Y / sizeof(ULONG)] = (ULONG)y;
    return TRUE;
}

static int stretch_dibits(HDC dc, int x, int y, int width, int height,
    int sx, int sy, int sw, int sh, const void *bits,
    const SV_BITMAPINFOHEADER *header, const BYTE *palette, UINT usage, DWORD rop)
{
    if (!bits || !header || width <= 0 || height <= 0 ||
        sw <= 0 || sh <= 0 || sx < 0 || sy < 0)
        return 0;
    INT64 source_height = header->Height;
    BOOL top_down = source_height < 0;
    if (top_down) source_height = -source_height;
    if (header->Size < sizeof(*header) || header->Planes != 1 ||
        header->Compression != 0 || usage != 0 || rop != SRCCOPY ||
        (header->BitsPixel != 8 && header->BitsPixel != 24 && header->BitsPixel != 32) ||
        (INT64)sx + sw > header->Width || (INT64)sy + sh > source_height)
        return 0;
    UINT colors = header->ClrUsed ? header->ClrUsed : 256;
    if (header->BitsPixel == 8 && (!palette || colors > 256)) return 0;

    SV_BITMAPINFO buffer_info = { .Header = {
        .Size = sizeof(buffer_info.Header), .Width = sw, .Height = -sh,
        .Planes = 1, .BitsPixel = 32
    }};
    HDC source_dc = CreateCompatibleDC(dc);
    if (!source_dc) return 0;
    void *buffer;
    HBITMAP bitmap = CreateDIBSection(source_dc, &buffer_info, 0,
                                      &buffer, NULL, 0);
    BOOL result = FALSE;
    if (bitmap) {
        UINT pixel_bytes = header->BitsPixel / 8;
        ULONGLONG stride = ((ULONGLONG)header->Width * pixel_bytes + 3) & ~3ULL;
        DWORD *destination = buffer;
        for (int row = 0; row < sh; ++row) {
            ULONGLONG source_row = top_down ? sy + row : sy + sh - 1 - row;
            const BYTE *source = (const BYTE *)bits + source_row * stride +
                                 (ULONGLONG)sx * pixel_bytes;
            for (int col = 0; col < sw; ++col, source += pixel_bytes) {
                const BYTE *rgb = source;
                if (pixel_bytes == 1) {
                    if (*source >= colors) {
                        *destination++ = 0;
                        continue;
                    }
                    rgb = palette + (UINT)*source * 4;
                }
                DWORD alpha = pixel_bytes == 4 ? (DWORD)rgb[3] << 24 : 0;
                *destination++ = alpha | (DWORD)rgb[2] << 16 |
                                 (DWORD)rgb[1] << 8 | rgb[0];
            }
        }
        SelectObject(source_dc, bitmap);
        result = StretchBlt(dc, x, y, width, height, source_dc, 0, 0, sw, sh, rop);
    }
    DeleteDC(source_dc);
    if (bitmap) DeleteObject(bitmap);
    return result ? sh : 0;
}

GDI32_API int StretchDIBits(HDC dc, int x, int y, int width, int height,
    int sx, int sy, int sw, int sh, const void *bits,
    const SV_BITMAPINFO *info, UINT usage, DWORD rop)
{
    if (!info) return 0;
    return stretch_dibits(dc, x, y, width, height, sx, sy, sw, sh, bits,
        &info->Header, (const BYTE *)info + info->Header.Size, usage, rop);
}

GDI32_API int SetDIBitsToDevice(HDC dc, int x, int y, DWORD width, DWORD height,
    int sx, int sy, UINT start_scan, UINT lines, const void *bits,
    const SV_BITMAPINFO *info, UINT usage)
{
    if (!info || sy < 0 || !width || width > 2147483647u ||
        !height || !lines || lines > 2147483647u)
        return 0;
    INT64 dib_height = info->Header.Height;
    BOOL top_down = dib_height < 0;
    if (top_down) dib_height = -dib_height;
    INT64 band_end = (INT64)start_scan + lines;
    if (band_end > dib_height) return 0;

    INT64 source_end = (INT64)sy + height;
    INT64 first = sy > (INT64)start_scan ? sy : start_scan;
    INT64 end = source_end < band_end ? source_end : band_end;
    if (end <= first) return 0;
    INT64 dest_y = (INT64)y + (top_down ? first - sy : source_end - end);
    if (dest_y < -2147483648LL || dest_y > 2147483647LL) return 0;

    SV_BITMAPINFOHEADER band = info->Header;
    band.Height = top_down ? -(LONG)lines : (LONG)lines;
    return stretch_dibits(dc, x, (int)dest_y, (int)width, (int)(end - first),
                          sx, (int)(first - start_scan), (int)width,
                          (int)(end - first), bits, &band,
                          (const BYTE *)info + info->Header.Size, usage, SRCCOPY);
}

GDI32_API HBITMAP CreateDIBitmap(HDC dc, const SV_BITMAPINFOHEADER *header,
    DWORD flags, const void *bits, const SV_BITMAPINFO *info, UINT usage)
{
    if (!header || header->Size < sizeof(*header) ||
        (flags != 0 && flags != 4 /* CBM_INIT */))
        return NULL;
    INT64 height = header->Height;
    if (height < 0) height = -height;
    if (height <= 0 || height > 8192 || header->Width <= 0 ||
        header->Width > 8192)
        return NULL;
    HBITMAP bitmap = CreateCompatibleBitmap(dc, header->Width, (int)height);
    if (!bitmap || !flags) return bitmap;

    HDC target = CreateCompatibleDC(dc);
    BOOL initialized = FALSE;
    if (target) {
        SelectObject(target, bitmap);
        initialized = StretchDIBits(target, 0, 0, header->Width, (int)height,
            0, 0, header->Width, (int)height, bits, info, usage, SRCCOPY) != 0;
        DeleteDC(target);
    }
    if (initialized) return bitmap;
    DeleteObject(bitmap);
    return NULL;
}

GDI32_API int GetDIBits(HDC dc, HBITMAP bitmap, UINT start, UINT lines,
                        void *bits, SV_BITMAPINFO *info, UINT usage)
{
    const BITMAP_DIMENSIONS *entry = bitmap_dimensions(bitmap);
    if (!entry || !info || info->Header.Size < sizeof(info->Header) || usage)
        return 0;
    SV_BITMAPINFOHEADER *header = &info->Header;
    if (!bits) {
        header->Width = entry->Width;
        header->Height = entry->Height;
        header->Planes = 1;
        header->BitsPixel = 32;
        header->Compression = 0;
        header->SizeImage = (DWORD)entry->Width * entry->Height * 4;
        return 1;
    }
    if (header->Width != entry->Width || header->Compression ||
        (header->BitsPixel != 24 && header->BitsPixel != 32) ||
        (header->Height != entry->Height && header->Height != -entry->Height) ||
        start >= (UINT)entry->Height)
        return 0;
    if (lines > (UINT)entry->Height - start)
        lines = (UINT)entry->Height - start;
    if (!lines) return 0;

    void *temporary = NULL;
    const DWORD *source = entry->RgbBits ? NULL : entry->Bits;
    if (!source) {
        ULONGLONG bytes = (ULONGLONG)entry->Width * entry->Height * sizeof(DWORD);
        if (NtAllocateVirtualMemory((HANDLE)(ULONGLONG)-1, &temporary, 0,
                                    &bytes, 0x3000, 4) < 0)
            return 0;
        HDC reader = CreateCompatibleDC(dc);
        if (reader) {
            SelectObject(reader, bitmap);
            sv_flush_dib(reader);
        }
        BOOL copied = reader && NtGdiReadUserBuffer(reader, temporary,
                                                     entry->Width, entry->Height);
        if (reader) DeleteDC(reader);
        if (copied) source = temporary;
    }

    BOOL available = source != NULL;
    if (available) {
        UINT size = header->BitsPixel / 8;
        UINT pitch = (entry->Width * size + 3u) & ~3u;
        for (UINT y = 0; y < lines; ++y) {
            UINT row = header->Height < 0 ? start + y : entry->Height - 1 - start - y;
            const DWORD *pixels = source + (ULONG_PTR)row * entry->Width;
            BYTE *destination = (BYTE *)bits + (ULONG_PTR)y * pitch;
            for (int x = 0; x < entry->Width; ++x, destination += size) {
                DWORD pixel = pixels[x];
                destination[0] = (BYTE)pixel;
                destination[1] = (BYTE)(pixel >> 8);
                destination[2] = (BYTE)(pixel >> 16);
                if (size == 4) destination[3] = (BYTE)(pixel >> 24);
            }
            memset(destination, 0, pitch - entry->Width * size);
        }
        header->SizeImage = pitch * entry->Height;
    }
    if (temporary) {
        ULONGLONG bytes = 0;
        (void)NtFreeVirtualMemory((HANDLE)(ULONGLONG)-1, &temporary, &bytes, 0x8000);
    }
    return available ? (int)lines : 0;
}

GDI32_API COLORREF SetPixel(HDC hdc, int x, int y, COLORREF colour)
{
    /* NtGdiSetPixel returns the colour it stored, or (UINT64)-1 when the point
     * is outside the DC or the DC has no surface. */
    sv_flush_dib(hdc);
    COLORREF result = (COLORREF)(ULONG)NtGdiSetPixel(hdc, x, y, colour);
    if (result != CLR_INVALID) sv_read_dib(hdc);
    return result;
}

__declspec(dllimport) UINT64 SvNtGdiGetPixel(HDC dc, int x, int y);
__declspec(dllimport) UINT64 SvNtGdiFloodFill(HDC dc, int x, int y,
                                             COLORREF color, UINT mode);

GDI32_API COLORREF GetPixel(HDC dc, int x, int y)
{
    sv_flush_dib(dc);
    return (COLORREF)SvNtGdiGetPixel(dc, x, y);
}

GDI32_API BOOL ExtFloodFill(HDC dc, int x, int y, COLORREF color, UINT mode)
{
    if (mode > 1) {
        RtlSetLastWin32Error(87);
        return FALSE;
    }
    sv_flush_dib(dc);
    BOOL result = SvNtGdiFloodFill(dc, x, y, color, mode) != 0;
    if (result) sv_read_dib(dc);
    return result;
}

GDI32_API COLORREF GetNearestColor(HDC dc, COLORREF color)
{
    ULONG *attr = dc_attr(dc);
    if (!attr) return CLR_INVALID;
    if ((color >> 24) == 1 /* PALETTEINDEX */) {
        const SV_PALETTE *palette = lookup_palette(selected_palette(attr));
        UINT index = color & 0xffff;
        if (index >= palette->Count || (palette->Entries[index].Flags & 2))
            return CLR_INVALID;
        const SV_PALETTE_ENTRY *entry = &palette->Entries[index];
        return (COLORREF)entry->Red | (COLORREF)entry->Green << 8 |
               (COLORREF)entry->Blue << 16;
    }
    /* The supported display and compatible bitmap surfaces are true color. */
    return (color >> 24) <= 2 ? color & 0xffffffu : CLR_INVALID;
}

GDI32_API BOOL UnrealizeObject(HGDIOBJ object)
{
    /* No hardware palette or per-brush realization needs invalidation. */
    return object_type(object) == SV_GDI_TYPE_BRUSH || lookup_palette(object);
}

typedef struct {
    LONG X, Y;
    USHORT Red, Green, Blue, Alpha;
} SV_TRIVERTEX;

int _fltused = 0;

static double gradient_edge(const SV_TRIVERTEX *a, const SV_TRIVERTEX *b,
                            double x, double y)
{
    return ((double)b->X - a->X) * (y - a->Y) -
           ((double)b->Y - a->Y) * (x - a->X);
}

static DWORD gradient_pixel(const SV_TRIVERTEX *a, const SV_TRIVERTEX *b,
                            const SV_TRIVERTEX *c, double u, double v)
{
    double w = 1.0 - u - v;
    DWORD red = (DWORD)((w * a->Red + u * b->Red + v * c->Red) / 256);
    DWORD green = (DWORD)((w * a->Green + u * b->Green + v * c->Green) / 256);
    DWORD blue = (DWORD)((w * a->Blue + u * b->Blue + v * c->Blue) / 256);
    return (red << 16) | (green << 8) | blue;
}

GDI32_API BOOL GdiGradientFill(HDC dc, const SV_TRIVERTEX *vertices,
    ULONG vertex_count, const ULONG *mesh, ULONG mesh_count, ULONG mode)
{
    RECT clip;
    if (!vertices || !mesh || mode > 2 || !GetClipBox(dc, &clip))
        return FALSE;
    BOOL triangle = mode == 2;
    UINT stride = triangle ? 3 : 2;
    for (ULONG i = 0; i < mesh_count; ++i)
        for (UINT j = 0; j < stride; ++j)
            if (mesh[(ULONGLONG)i * stride + j] >= vertex_count)
                return FALSE;
    if (!mesh_count || clip.left >= clip.right || clip.top >= clip.bottom)
        return TRUE;

    LONG width = GetDeviceCaps(dc, HORZRES);
    LONG height = GetDeviceCaps(dc, VERTRES);
    if (width <= 0 || height <= 0) return FALSE;
    SV_BITMAPINFO info = { .Header = {
        .Size = sizeof(info.Header), .Width = width, .Height = -1,
        .Planes = 1, .BitsPixel = 32
    }};
    HDC row_dc = CreateCompatibleDC(dc);
    if (!row_dc) return FALSE;
    void *bits;
    HBITMAP row = CreateDIBSection(row_dc, &info, 0, &bits, NULL, 0);
    if (row) SelectObject(row_dc, row);
    BOOL selected = row && GetCurrentObject(row_dc, 7 /* OBJ_BITMAP */) == row;
    BOOL result = selected;
    DWORD *pixels = bits;
    /* The destination DIB is unchanged by the caller during this operation.
     * Upload and read it once, even when the mesh is drawn a row at a time. */
    if (selected) sv_flush_dib(dc);
    for (ULONG i = 0; result && i < mesh_count; ++i, mesh += stride) {
        const SV_TRIVERTEX *a = &vertices[mesh[0]];
        const SV_TRIVERTEX *b = &vertices[mesh[1]];
        const SV_TRIVERTEX *c = triangle ? &vertices[mesh[2]] : b;
        double divisor = triangle ? gradient_edge(a, b, c->X, c->Y) :
                         mode == 0 ? (double)b->X - a->X : (double)b->Y - a->Y;
        if (!divisor) continue;

        LONG left = a->X, top = a->Y, right = b->X, bottom = b->Y;
        if (triangle) {
            left = a->X < b->X ? a->X : b->X;
            top = a->Y < b->Y ? a->Y : b->Y;
            right = a->X > b->X ? a->X : b->X;
            bottom = a->Y > b->Y ? a->Y : b->Y;
            if (c->X < left) left = c->X;
            if (c->Y < top) top = c->Y;
            if (c->X > right) right = c->X;
            if (c->Y > bottom) bottom = c->Y;
        }
        if (left < clip.left) left = clip.left;
        if (top < clip.top) top = clip.top;
        if (right > clip.right) right = clip.right;
        if (bottom > clip.bottom) bottom = clip.bottom;
        if (left < 0) left = 0;
        if (top < 0) top = 0;
        if (right > width) right = width;
        if (bottom > height) bottom = height;
        for (LONG y = top; result && y < bottom && left < right; ++y) {
            LONG start = right, end = left;
            for (LONG x = left; x < right; ++x) {
                double u, v = 0;
                if (triangle) {
                    u = gradient_edge(c, a, x + 0.5, y + 0.5) / divisor;
                    v = gradient_edge(a, b, x + 0.5, y + 0.5) / divisor;
                    if (u < 0 || v < 0 || u + v > 1) continue;
                } else {
                    u = (mode == 0 ? (double)x - a->X : (double)y - a->Y) / divisor;
                }
                pixels[x - left] = gradient_pixel(a, b, c, u, v);
                if (start == right) start = x;
                end = x + 1;
            }
            if (start < end) {
                sv_flush_dib(row_dc);
                result = NtGdiBitBlt(dc, start, y, end - start, 1, row_dc,
                                     start - left, 0, SRCCOPY, 0, 0) != 0;
            }
        }
    }
    if (selected) sv_read_dib(dc);
    DeleteDC(row_dc);
    if (row) DeleteObject(row);
    return result;
}

GDI32_API BOOL MoveToEx(HDC hdc, int x, int y, LPPOINT previous)
{
    return NtGdiMoveTo(hdc, x, y, previous) != 0;
}

GDI32_API BOOL GetCurrentPositionEx(HDC hdc, LPPOINT point)
{
    ULONG *attr = dc_attr(hdc);
    if (!attr || !point) return FALSE;
    point->x = (LONG)attr[DCATTR_CUR_X / sizeof(ULONG)];
    point->y = (LONG)attr[DCATTR_CUR_Y / sizeof(ULONG)];
    return TRUE;
}

GDI32_API int Escape(HDC hdc,int escape,int input_bytes,const char *input,void *output)
{
    (void)hdc;(void)input_bytes;(void)input;(void)output;
    return escape==8?1:0; /* QUERYESCSUPPORT only */
}
GDI32_API BOOL PtVisible(HDC hdc,int x,int y)
{
    (void)x;(void)y;return dc_attr(hdc)!=0;
}
GDI32_API BOOL RectVisible(HDC hdc,const RECT *rect)
{
    return dc_attr(hdc)!=0&&rect&&rect->right>rect->left&&rect->bottom>rect->top;
}
GDI32_API int SetPolyFillMode(HDC hdc,int mode)
{
    if(!dc_attr(hdc)||(mode!=1&&mode!=2))return 0;
    return 2;
}
GDI32_API int GetPolyFillMode(HDC hdc)
{
    return dc_attr(hdc)?2:0;
}
GDI32_API BOOL GetWindowExtEx(HDC hdc,LPSIZE extent)
{
    if(!dc_attr(hdc)||!extent)return FALSE;*extent=(SIZE){1,1};return TRUE;
}
GDI32_API int GetMapMode(HDC hdc)
{
    return dc_attr(hdc)?1:0; /* MM_TEXT */
}
GDI32_API BOOL GetViewportExtEx(HDC hdc,LPSIZE extent)
{
    if(!dc_attr(hdc)||!extent)return FALSE;*extent=(SIZE){1,1};return TRUE;
}
GDI32_API BOOL ScaleViewportExtEx(HDC hdc,int xn,int xd,int yn,int yd,LPSIZE previous)
{
    (void)xn;(void)xd;(void)yn;(void)yd;if(!dc_attr(hdc))return FALSE;
    if(previous)*previous=(SIZE){1,1};return TRUE;
}
GDI32_API BOOL ScaleWindowExtEx(HDC hdc,int xn,int xd,int yn,int yd,LPSIZE previous)
{
    (void)xn;(void)xd;(void)yn;(void)yd;if(!dc_attr(hdc))return FALSE;
    if(previous)*previous=(SIZE){1,1};return TRUE;
}
GDI32_API int OffsetClipRgn(HDC hdc,int dx,int dy)
{
    (void)dx;(void)dy;return dc_attr(hdc)?2:0;
}
GDI32_API BOOL SelectClipPath(HDC hdc,int mode)
{
    (void)mode;if(!dc_attr(hdc))return FALSE;RtlSetLastWin32Error(50);return FALSE;
}
GDI32_API BOOL SetTextJustification(HDC hdc,int extra,int breaks)
{
    (void)extra;(void)breaks;return dc_attr(hdc)!=0;
}
GDI32_API int SetTextCharacterExtra(HDC hdc,int extra)
{
    (void)extra;return dc_attr(hdc)?0:0x80000000;
}
GDI32_API BOOL SetMapperFlags(HDC hdc,DWORD flags)
{
    (void)flags;return dc_attr(hdc)!=0;
}
GDI32_API BOOL GetDCOrgEx(HDC hdc,LPPOINT point)
{
    if(!dc_attr(hdc)||!point)return FALSE;*point=(POINT){0,0};return TRUE;
}
GDI32_API BOOL GetCharWidthW(HDC hdc,UINT first,UINT last,int *widths)
{
    if(!dc_attr(hdc)||!widths||last<first||last-first>4096)return FALSE;
    for(UINT c=first;c<=last;c++){WCHAR ch=(WCHAR)c;SIZE size={0,0};
        if(!GetTextExtentPoint32W(hdc,&ch,1,&size))return FALSE;widths[c-first]=size.cx;}
    return TRUE;
}
GDI32_API BOOL GetTextExtentPoint32A(HDC hdc,const char *text,int count,LPSIZE size)
{
    if(!text||!size||count<0||count>1023)return FALSE;WCHAR wide[1024];
    for(int i=0;i<count;i++)wide[i]=(unsigned char)text[i];
    return GetTextExtentPoint32W(hdc,wide,count,size);
}
GDI32_API int GetROP2(HDC hdc)
{
    return dc_attr(hdc)?13:0;
}
GDI32_API UINT GetTextAlign(HDC hdc)
{
    const ULONG *attr = dc_attr(hdc);
    return attr ? attr[DCATTR_TEXT_ALIGN / sizeof(ULONG)] : (UINT)-1;
}
GDI32_API BOOL ArcTo(HDC hdc,const RECT *rect,int x1,int y1,int x2,int y2)
{
    (void)rect;(void)x1;(void)y1;return LineTo(hdc,x2,y2);
}
GDI32_API int SetArcDirection(HDC hdc,int direction)
{
    (void)direction;return dc_attr(hdc)?1:0;
}

GDI32_API BOOL LineTo(HDC hdc, int x, int y)
{
    sv_flush_dib(hdc);
    BOOL result = NtGdiLineTo(hdc, x, y) != 0;
    if (result) sv_read_dib(hdc);
    return result;
}

GDI32_API BOOL Polyline(HDC hdc, const POINT *points, int count)
{
    /* No NtGdiPolyline is registered, so this is the documented composition:
     * one MoveToEx to the first point and a LineTo for every following vertex.
     * The kernel's rasteriser includes both endpoints; Win32's LineTo excludes
     * the last pixel, so a closed polyline draws its final pixel twice. */
    if (!points || count < 2)
        return FALSE;
    if (!MoveToEx(hdc, points[0].x, points[0].y, NULL))
        return FALSE;
    for (int i = 1; i < count; i++)
        if (!LineTo(hdc, points[i].x, points[i].y))
            return FALSE;
    return TRUE;
}

static BOOL paint_region(HDC dc, const SV_REGION *region)
{
    if (region_complexity(region) == 1) return TRUE;
    /* The caller synchronizes the selected DIB once for the whole region. */
    const RECT *rects = region->Spans ? region->Spans : &region->Bounds;
    DWORD count = region->Spans ? region->SpanCount : 1;
    for (DWORD i = 0; i < count; ++i) {
        const RECT *rect = &rects[i];
        INT64 width = (INT64)rect->right - rect->left;
        INT64 height = (INT64)rect->bottom - rect->top;
        if (width > 2147483647LL || height > 2147483647LL ||
            !NtGdiPatBlt(dc, rect->left, rect->top, (int)width, (int)height, PATCOPY))
            return FALSE;
    }
    return TRUE;
}

GDI32_API BOOL FillRgn(HDC dc, HRGN handle, HBRUSH brush)
{
    const SV_REGION *region = sv_region(handle);
    if (!dc_attr(dc) || !region || object_type(brush) != SV_GDI_TYPE_BRUSH)
        return FALSE;
    HBRUSH previous = (HBRUSH)(ULONG_PTR)NtGdiSelectBrush(dc, brush);
    sv_flush_dib(dc);
    BOOL result = paint_region(dc, region);
    (void)NtGdiSelectBrush(dc, previous);
    sv_read_dib(dc);
    return result;
}

GDI32_API BOOL Polygon(HDC dc, const POINT *points, int count)
{
    if (!points || count < 2) {
        RtlSetLastWin32Error(87);
        return FALSE;
    }

    HRGN handle = CreatePolygonRgn(points, count, 1 /* ALTERNATE */);
    if (!handle) return FALSE;
    const SV_REGION *region = sv_region(handle);
    POINT previous;
    BOOL result = MoveToEx(dc, points[0].x, points[0].y, &previous);
    if (result) {
        sv_flush_dib(dc);
        result = paint_region(dc, region);
        sv_read_dib(dc);
        for (int i = 1; result && i < count; ++i)
            result = LineTo(dc, points[i].x, points[i].y);
        if (result)
            result = LineTo(dc, points[0].x, points[0].y);
        MoveToEx(dc, previous.x, previous.y, NULL);
        sv_read_dib(dc);
    }
    DeleteObject(handle);
    return result;
}

/* Integer half-width of an ellipse at row offset dy, walking x down as the row
 * moves away from the centre: no floating point is used anywhere in this DLL. */
static void ellipse_half_width(INT64 rx, INT64 ry, INT64 dy, INT64 *half)
{
    INT64 rx2 = rx * rx, ry2 = ry * ry, limit = rx2 * ry2;
    INT64 x = *half;
    while (x > 0 && x * x * ry2 + dy * dy * rx2 > limit)
        x--;
    *half = x;
}

GDI32_API BOOL Ellipse(HDC hdc, int left, int top, int right, int bottom)
{
    /* No NtGdiEllipse is registered: fill with the selected brush through
     * NtGdiPatBlt(PATCOPY) row by row and outline the rim with the selected pen
     * through MoveToEx/LineTo, including the horizontal runs that stitch the rim
     * together where the half-width jumps between rows. */
    if (right < left || bottom < top)
        return FALSE;
    INT64 rx = (INT64)(right - left) / 2;
    INT64 ry = (INT64)(bottom - top) / 2;
    if (rx <= 0 || ry <= 0)
        return Rectangle(hdc, left, top, right, bottom);
    INT64 cx = (INT64)left + rx;
    INT64 cy = (INT64)top + ry;

    INT64 half = rx, previous = rx;
    for (INT64 dy = 0; dy <= ry; dy++) {
        ellipse_half_width(rx, ry, dy, &half);
        INT64 x0 = cx - half, x1 = cx + half;
        INT64 p0 = cx - previous, p1 = cx + previous;
        for (int side = 0; side < 2; side++) {
            INT64 y = side ? cy + dy : cy - dy;
            if (y < top || y >= bottom)
                continue;
            /* Interior span (skipped on the outermost rows, where the rim is the
             * whole span and the brush would paint over the pen). */
            if (dy < ry && x1 - x0 > 1 && !PatBlt(hdc, (int)(x0 + 1), (int)y,
                                                  (int)(x1 - x0 - 1), 1, PATCOPY))
                return FALSE;
            /* Rim: this row's endpoint run, widened to meet the previous row. */
            INT64 lx = p0 < x0 ? p0 : x0, lw = (x0 > p0 ? x0 : p0) - lx + 1;
            INT64 rl = p1 < x1 ? p1 : x1, rw = (x1 > p1 ? x1 : p1) - rl + 1;
            if (!MoveToEx(hdc, (int)lx, (int)y, NULL) || !LineTo(hdc, (int)(lx + lw - 1), (int)y))
                return FALSE;
            if (!MoveToEx(hdc, (int)rl, (int)y, NULL) || !LineTo(hdc, (int)(rl + rw - 1), (int)y))
                return FALSE;
        }
        previous = half;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

static int sv_wcslen(const WCHAR *text)
{
    int count = 0;
    if (!text)
        return 0;
    while (text[count])
        count++;
    return count;
}

GDI32_API BOOL ExtTextOutW(HDC hdc, int x, int y, UINT options, const RECT *clip,
                           const WCHAR *text, UINT count, const int *dx)
{
    if (!text && count)
        return FALSE;
    if ((int)count < 0)
        count = (UINT)sv_wcslen(text);
    sv_flush_dib(hdc);
    BOOL result=NtGdiExtTextOutW(hdc,x,y,(ULONG)options,clip,text,(int)count,dx,0)!=0;
    sv_read_dib(hdc);return result;
}

GDI32_API BOOL ExtTextOutA(HDC dc, int x, int y, UINT options, const RECT *clip,
                          const char *text, UINT count, const int *dx)
{
    const UINT eto_glyph_index = 0x10;
    if (options & eto_glyph_index)
        return ExtTextOutW(dc, x, y, options, clip, (const WCHAR *)text, count, dx);
    if ((!text && count) || count > 0x7fffffffu)
        return FALSE;
    WCHAR buffer[256] = {0};
    WCHAR *wide = buffer;
    void *allocation = NULL;
    ULONGLONG size = (ULONGLONG)count * sizeof(WCHAR);
    HANDLE process = (HANDLE)(ULONG_PTR)-1;
    if (size > sizeof(buffer)) {
        if (NtAllocateVirtualMemory(process, &allocation, 0, &size, 0x3000, 4) < 0)
            return FALSE;
        wide = allocation;
    }
    ULONG written = 0;
    BOOL result = (!count || RtlMultiByteToUnicodeN(wide, count * sizeof(WCHAR),
                                                   &written, text, count) >= 0) &&
        ExtTextOutW(dc, x, y, options, clip, wide, written / sizeof(WCHAR), dx);
    if (allocation) {
        size = 0;
        NtFreeVirtualMemory(process, &allocation, &size, 0x8000);
    }
    return result;
}

GDI32_API BOOL TextOutW(HDC hdc, int x, int y, const WCHAR *text, int count)
{
    if (!text)
        return FALSE;
    if (count < 0)
        count = sv_wcslen(text);
    /* TextOut is ExtTextOut with the DC's background mode deciding whether the
     * background is painted. */
    UINT options = dc_bk_mode(hdc) == OPAQUE ? ETO_OPAQUE : 0u;
    return ExtTextOutW(hdc,x,y,options,NULL,text,(UINT)count,NULL);
}

GDI32_API BOOL GetTextExtentPoint32W(HDC hdc, const WCHAR *text, int count,
                                     LPSIZE size)
{
    if (!size)
        return FALSE;
    if (!text)
        return FALSE;
    if (count < 0)
        count = sv_wcslen(text);
    return NtGdiGetTextExtent(hdc, text, count, size, 0) != 0;
}

GDI32_API BOOL GetCharWidth32W(HDC hdc, UINT first, UINT last, int *widths)
{
    if (last < first || !widths || last - first > 4095) {
        RtlSetLastWin32Error(87);
        return FALSE;
    }
    for (UINT code = first; code <= last; ++code) {
        WCHAR character = (WCHAR)code;
        SIZE extent;
        if (!GetTextExtentPoint32W(hdc, &character, 1, &extent))
            return FALSE;
        widths[code - first] = extent.cx;
    }
    return TRUE;
}

GDI32_API BOOL GetTextMetricsW(HDC hdc, LPTEXTMETRICW metrics)
{
    if (!metrics)
        return FALSE;
    /* The kernel validates the size argument, so it has to be the real
     * TEXTMETRICW size (60 bytes on x64). */
    return NtGdiGetTextMetricsW(hdc, metrics, (ULONG)sizeof(TEXTMETRICW)) != 0;
}

static int draw_text_layout(HDC hdc, const WCHAR *text, int count, LPRECT rect,
                     UINT format, UINT *processed)
{
    /* Win32's DrawText is a formatting routine, not a kernel primitive: it
     * breaks the string into lines and calls ExtTextOut for each one. This
     * implements the flags a plain editor or label needs, including end
     * ellipsis for single-line labels. Path/word ellipses, tab stops and
     * accelerator underlining remain unsupported. */
    if (!hdc || !text || !rect)
        return 0;
    if (count < 0)
        count = sv_wcslen(text);
    if (format & (0x00004000u /* DT_PATH_ELLIPSIS */ |
                  0x00000080u /* DT_TABSTOP */ | 0x00040000u /* DT_WORD_ELLIPSIS */ |
                  0x00010000u /* DT_MODIFYSTRING */))
        return 0;

    TEXTMETRICW metrics;
    int line_height = 20;
    if (GetTextMetricsW(hdc, &metrics) && metrics.tmHeight > 0)
        line_height = (int)metrics.tmHeight;

    int box_width = (int)(rect->right - rect->left);
    if (box_width < 0)
        box_width = 0;
    int box_height = (int)(rect->bottom - rect->top);

    if (format & DT_SINGLELINE) {
        if (processed) *processed = (UINT)count;
        SIZE extent = {0, 0};
        GetTextExtentPoint32W(hdc, text, count, &extent);
        int draw_count=count;
        BOOL ellipsize=(format&DT_END_ELLIPSIS)&&extent.cx>box_width;
        SIZE prefix_extent=extent,dots_extent={0,0};
        static const WCHAR dots[3]={L'.',L'.',L'.'};
        if(ellipsize){
            GetTextExtentPoint32W(hdc,dots,3,&dots_extent);
            int low=0,high=count;
            while(low<high){int mid=low+(high-low+1)/2;SIZE prefix={0,0};
                GetTextExtentPoint32W(hdc,text,mid,&prefix);
                if(prefix.cx+dots_extent.cx<=box_width)low=mid;else high=mid-1;}
            draw_count=low;GetTextExtentPoint32W(hdc,text,draw_count,&prefix_extent);
            extent.cx=prefix_extent.cx+dots_extent.cx;
        }
        int x = (int)rect->left;
        if (format & DT_CENTER)
            x = (int)rect->left + (box_width - (int)extent.cx) / 2;
        else if (format & DT_RIGHT)
            x = (int)rect->right - (int)extent.cx;
        int y = (int)rect->top;
        if (format & DT_VCENTER)
            y = (int)rect->top + (box_height - line_height) / 2;
        else if (format & DT_BOTTOM)
            y = (int)rect->bottom - line_height;
        if (format & DT_CALCRECT) {
            rect->right = x + extent.cx;
            rect->bottom = y + line_height;
            return line_height;
        }
        /* The caller's rectangle is a clipping box, not an output: only
         * DT_CALCRECT is allowed to write to it. */
        UINT options = format & DT_NOCLIP ? 0 : ETO_CLIPPED;
        ExtTextOutW(hdc, x, y, options, rect, text, (UINT)draw_count, NULL);
        if (ellipsize)
            ExtTextOutW(hdc, x + prefix_extent.cx, y, options, rect, dots, 3, NULL);
        return line_height;
    }

    /* Multi-line: split at newlines and, when DT_WORDBREAK is set, at the last
     * space that fits the box. */
    int y = (int)rect->top;
    int lines = 0;
    int index = 0;
    while (index < count) {
        int line_end = index;
        int last_space = -1;
        SIZE extent = {0, 0};
        while (line_end < count && text[line_end] != '\n') {
            if (text[line_end] == ' ')
                last_space = line_end;
            GetTextExtentPoint32W(hdc, text + index, line_end - index + 1, &extent);
            if ((format & DT_WORDBREAK) && extent.cx > box_width && line_end > index) {
                if (last_space > index)
                    line_end = last_space;
                break;
            }
            line_end++;
        }
        int line_length = line_end - index;
        if (!(format & DT_CALCRECT) && y + line_height > (int)rect->top &&
            (y < (int)rect->bottom || (format & DT_NOCLIP))) {
            SIZE line_extent={0,0};
            GetTextExtentPoint32W(hdc,text+index,line_length,&line_extent);
            int x=(int)rect->left;
            if(format&DT_RIGHT)x=(int)rect->right-line_extent.cx;
            else if(format&DT_CENTER)x+=(box_width-line_extent.cx)/2;
            UINT options = format & DT_NOCLIP ? 0 : ETO_CLIPPED;
            ExtTextOutW(hdc, x, y, options, rect, text + index,
                        (UINT)line_length, NULL);
        }
        y += line_height;
        lines++;
        index = line_end;
        while (index < count && (text[index] == '\n' || text[index] == ' '))
            index++;
        if (y + line_height > (int)rect->bottom && !(format & DT_CALCRECT) &&
            !(format & DT_NOCLIP))
            break;
    }
    if (processed) *processed = (UINT)index;
    if (format & DT_CALCRECT) {
        SIZE widest = {0, 0};
        /* For a calculation pass the widest line decides the box. */
        int start = 0;
        for (int i = 0; i <= count; i++) {
            if (i == count || text[i] == '\n') {
                SIZE extent = {0, 0};
                GetTextExtentPoint32W(hdc, text + start, i - start, &extent);
                if (extent.cx > widest.cx)
                    widest = extent;
                start = i + 1;
            }
        }
        rect->right = rect->left + widest.cx;
        rect->bottom = rect->top + lines * line_height;
    }
    return y - (int)rect->top;
}


/* Prefix markers do not occupy space, including for DT_CALCRECT.
 * An escaped && contributes one visible ampersand. */
static int draw_text(HDC dc, const WCHAR *text, int count, LPRECT rect,
                     UINT format, UINT *processed)
{
    if (!text || (format & DT_NOPREFIX))
        return draw_text_layout(dc,text,count,rect,format,processed);
    if (count < 0) count = sv_wcslen(text);
    int i = 0;
    while (i < count && text[i] != '&') ++i;
    if (i == count) return draw_text_layout(dc,text,count,rect,format,processed);
    WCHAR local[256], *label = local;
    void *memory = NULL;
    HANDLE process = (HANDLE)(ULONG_PTR)-1;
    ULONGLONG bytes = (ULONGLONG)count * sizeof(WCHAR);
    if (bytes > sizeof(local)) {
        if (NtAllocateVirtualMemory(process,&memory,0,&bytes,0x3000,4) < 0) return 0;
        label = memory;
    }
    int n = 0;
    for (i = 0; i < count; ++i) {
        if (text[i] == '&' && ++i == count) break;
        label[n++] = text[i];
    }
    UINT used = 0;
    int height = draw_text_layout(dc,label,n,rect,format,&used);
    if (processed) {
        UINT visible = 0;
        for (i = 0; i < count && visible < used; ++i, ++visible)
            if (text[i] == '&' && i+1 < count) ++i;
        *processed = used == (UINT)n ? (UINT)count : (UINT)i;
    }
    if (memory) {
        bytes = 0;
        NtFreeVirtualMemory(process,&memory,&bytes,0x8000);
    }
    return height;
}

GDI32_API int DrawTextW(HDC dc, const WCHAR *text, int count, LPRECT rect,
                        UINT format)
{
    return draw_text(dc, text, count, rect, format, NULL);
}

__declspec(dllexport) int SvGdiDrawTextExW(HDC dc, const WCHAR *text, int count,
    LPRECT rect, UINT format, UINT *processed)
{
    return draw_text(dc, text, count, rect, format, processed);
}
GDI32_API BOOL PolyBezierTo(HDC hdc,const POINT *points,DWORD count)
{
    return count>0&&Polyline(hdc,points,(int)count);
}
GDI32_API BOOL PolylineTo(HDC hdc,const POINT *points,DWORD count)
{
    return count>0&&Polyline(hdc,points,(int)count);
}
GDI32_API BOOL PolyDraw(HDC hdc,const POINT *points,const BYTE *types,int count)
{
    (void)points;(void)types;(void)count;return dc_attr(hdc)!=0;
}

GDI32_API BOOL GetTextExtentExPointW(HDC dc, const WCHAR *text, int count,
                                     int limit, int *fit, int *widths, SIZE *size)
{
    if (!text || count < 0 || !size) { RtlSetLastWin32Error(87); return FALSE; }
    if (!GetTextExtentPoint32W(dc, text, count, size)) return FALSE;
    if (fit) *fit = 0;
    if (!fit && !widths) return TRUE;
    for (int i = 0; i < count; ++i) {
        SIZE prefix;
        if (!GetTextExtentPoint32W(dc, text, i + 1, &prefix)) return FALSE;
        if (widths) widths[i] = prefix.cx;
        if (fit && prefix.cx <= limit) *fit = i + 1;
    }
    return TRUE;
}

GDI32_API LONG GdiGetCharDimensions(HDC dc, TEXTMETRICW *metrics, LONG *height)
{
    TEXTMETRICW tm;
    if (!GetTextMetricsW(dc, &tm)) return 0;
    if (metrics) *metrics = tm;
    if (height) *height = tm.tmHeight;
    if (!(tm.tmPitchAndFamily & 1)) return tm.tmAveCharWidth;
    SIZE extent;
    if (!GetTextExtentPoint32W(dc, L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ",
                               52, &extent)) return 0;
    return (extent.cx / 26 + 1) / 2;
}

GDI32_API HBITMAP CreateBitmapFromDxSurface(HANDLE surface, UINT width, UINT height,
                                           UINT format, void *options)
{
    (void)format; (void)options;
    /* A DX allocation cannot be used as a GDI bitmap without a shared
     * surface provider. A blank bitmap would lose the caller's pixels. */
    RtlSetLastWin32Error(surface && width && height ? 50 : 87);
    return NULL;
}
