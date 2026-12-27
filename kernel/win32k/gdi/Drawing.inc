/* GDI object lifetime, bitmaps, drawing primitives and text.
 * Included by kernel/win32k/Gdiobj.c. */
/* ------------------------------------------------------------------ */
/* Services: object lifetime                                           */
/* ------------------------------------------------------------------ */

/* NTSTATUS NtGdiGetEntry(ULONG handle, GDICELL64 *out) -- gdi32!GdiGetEntry
 * tail-jumps here for every handle whose upper bits it cannot match against the
 * table itself, which is every real handle. */
UINT64 NtGdiGetEntry(UINT64 *a)
{
    UINT64 handle = a[0];
    GDICELL64 *out = (GDICELL64 *)a[1];
    if (!out || !MmProbeForWrite((UINT64)out, sizeof(*out)))
        return (UINT64)STATUS_ACCESS_VIOLATION;

    W32K_OBJECT *object = gdi_object(handle, 0);
    if (!object) {
        memset(out, 0, sizeof(*out));
        return (UINT64)STATUS_INVALID_HANDLE;
    }
    *out = (GDICELL64){(UINT64)object, object->Owner->ProcessId,
                      object->Upper, object->Type, object->UserInfo};
    return (UINT64)STATUS_SUCCESS;
}

/* HBRUSH NtGdiCreateSolidBrush(COLORREF colour, HBRUSH reuse) */
UINT64 NtGdiCreateSolidBrush(UINT64 *a)
{
    W32K_OBJECT *object = NULL;
    UINT64 handle = gdi_allocate(GDI_TYPE_BRUSH, 0, &object);
    if (!handle)
        return 0;
    object->u.Brush.Color = (UINT32)a[0];
    object->u.Brush.Hollow = FALSE;
    /* Svindows' stock DC_BRUSH reads the color from the selected DC. */
    object->u.Brush.UseDcColor = a[1] == 0xffffffffu;
    return handle;
}

/* A pattern brush owns a snapshot. Its source bitmap can be deleted. */
UINT64 NtGdiCreatePatternBrush(UINT64 *a)
{
    if (!a[0]) { /* Private ABI: the stock hollow brush has no bitmap. */
        W32K_OBJECT *brush;
        UINT64 handle = gdi_allocate(GDI_TYPE_BRUSH, 0, &brush);
        if (handle) brush->u.Brush.Hollow = TRUE;
        return handle;
    }
    W32K_OBJECT *bitmap = gdi_object(a[0], GDI_TYPE_BITMAP);
    if (!bitmap) return 0;
    const W32K_SURFACE *source = &bitmap->u.Bitmap.Surface;
    SIZE_T bytes = (SIZE_T)source->Stride * source->Height * sizeof(UINT32);
    UINT32 *bits = ExAllocatePoolWithTag(NonPagedPool, bytes, 'taPG');
    if (!bits) return 0;
    memcpy(bits, source->Bits, bytes);
    W32K_OBJECT *brush;
    UINT64 handle = gdi_allocate(GDI_TYPE_BRUSH, 0, &brush);
    if (!handle) {
        ExFreePool(bits);
        return 0;
    }
    brush->u.Brush.Pattern = *source;
    brush->u.Brush.Pattern.Bits = bits;
    return handle;
}

/* HPEN NtGdiCreatePen(int style, int width, COLORREF colour, HBRUSH) */
UINT64 NtGdiCreatePen(UINT64 *a)
{
    W32K_OBJECT *object = NULL;
    UINT64 handle = gdi_allocate(GDI_TYPE_PEN, 0, &object);
    if (!handle)
        return 0;
    object->u.Brush.Color = (UINT32)a[2];
    object->u.Brush.Hollow = ((INT32)a[0] == 5); /* PS_NULL */
    return handle;
}

/* HFONT NtGdiHfontCreate(LOGFONTW *): preserve the logical font metrics on
 * the GDI object. The rasterizer selects the closest generated atlas size, so
 * drawing and text measurement use the same font height. */
UINT64 NtGdiHfontCreate(UINT64 *a)
{
    W32K_OBJECT *object = NULL;
    UINT64 handle = gdi_allocate(GDI_TYPE_FONT, 0, &object);
    if (!handle) return 0;
    object->u.Font.Height = 12;
    object->u.Font.Width = 0;
    object->u.Font.Weight = 400;
    if (a[0]) {
        struct { INT32 Height, Width, Escapement, Orientation, Weight;
                 UINT8 Italic, Underline, StrikeOut, CharSet, OutPrecision;
                 UINT8 ClipPrecision, Quality, PitchAndFamily;
                 UINT16 FaceName[32]; } font;
        if (!MmProbeForRead(a[0], sizeof(font))) {
            gdi_free(handle);
            return 0;
        }
        memcpy(&font, (const void *)a[0], sizeof(font));
        object->u.Font.Height = font.Height;
        object->u.Font.Width = font.Width;
        object->u.Font.Weight = font.Weight ? font.Weight : 400;
        object->u.Font.Italic = font.Italic;
        object->u.Font.Underline = font.Underline;
        object->u.Font.StrikeOut = font.StrikeOut;
        object->u.Font.CharSet = font.CharSet;
    }
    return handle;
}

UINT64 NtGdiCreateRectRgn(UINT64 *a)
{
    return gdi_allocate(GDI_TYPE_REGION, 0, NULL);
}

UINT64 NtGdiDeleteObjectApp(UINT64 *a)
{
    W32K_OBJECT *object = gdi_object(a[0], 0);
    if (!object) return 0;
    if (object->Type == GDI_TYPE_BITMAP && object->u.Bitmap.Stock)
        return 1;
    for (UINT16 i = 1; i < GDI_MAX_OBJECTS; i++) {
        if (g_gdi_objects[i].Type != GDI_TYPE_DC) continue;
        W32K_DC *dc = &g_gdi_objects[i].u.Dc;
        if (dc->SelectedBitmap == a[0] || dc->SelectedBrush == a[0] ||
            dc->SelectedPen == a[0] || dc->SelectedFont == a[0]) return 0;
        for (const W32K_SAVED_DC *state = dc->Saved; state; state = state->Next)
            if (state->Bitmap == a[0] || state->Brush == a[0] ||
                state->Pen == a[0] || state->Font == a[0]) return 0;
    }
    gdi_free(a[0]);
    return 1;
}

UINT64 NtGdiFlush(UINT64 *a)
{
    return 1;
}

UINT64 SvNtGdiSaveDC(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    UINT64 attr = dc_attr(a[0]);
    if (!dc || !attr || (dc->Saved && dc->Saved->Level >= 256)) return 0;
    W32K_SAVED_DC *state = ExAllocatePoolWithTag(NonPagedPool, sizeof(*state),
                                                 'sDcG');
    if (!state) return 0;
    *state = (W32K_SAVED_DC){
        .Next = dc->Saved, .Level = dc->Saved ? dc->Saved->Level + 1 : 1,
        .ViewX = dc->ViewX, .ViewY = dc->ViewY,
        .WindowX = dc->WindowX, .WindowY = dc->WindowY,
        .CurX = dc->CurX, .CurY = dc->CurY,
        .AppClip = dc->AppClip, .HasAppClip = dc->HasAppClip,
        .Brush = dc->SelectedBrush, .Pen = dc->SelectedPen,
        .Font = dc->SelectedFont, .Bitmap = dc->SelectedBitmap,
    };
    memcpy(state->Attr, (const void *)(attr + DCATTR_CRBACKGND), sizeof(state->Attr));
    dc->Saved = state;
    return state->Level;
}

UINT64 SvNtGdiRestoreDC(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    UINT64 attr = dc_attr(a[0]);
    if (!dc || !attr || !dc->Saved ||
        !MmProbeForWrite(a[3], sizeof(W32K_CLIP_RECT) + sizeof(UINT32)))
        return 0;
    INT64 level = (INT32)a[1];
    if (level < 0) level += dc->Saved->Level + 1;
    if (level <= 0 || level > dc->Saved->Level) return 0;
    const W32K_SAVED_DC *state = dc->Saved;
    while (state->Level > level) state = state->Next;
    if (state->HasAppClip && !(UINT32)a[2]) return 0;
    W32K_OBJECT *bitmap = state->Bitmap ? gdi_object(state->Bitmap, GDI_TYPE_BITMAP) : NULL;
    if (state->Bitmap && !bitmap) return 0;
    if (dc->SelectedBitmap != state->Bitmap) {
        dc->SelectedBitmap = state->Bitmap;
        dc->Surface = bitmap ? &bitmap->u.Bitmap.Surface : NULL;
        dc->OrgX = dc->OrgY = dc->ClipX = dc->ClipY = 0;
        dc->ClipW = bitmap ? (INT32)dc->Surface->Width : 0;
        dc->ClipH = bitmap ? (INT32)dc->Surface->Height : 0;
    }
    dc->ViewX = state->ViewX;
    dc->ViewY = state->ViewY;
    dc->WindowX = state->WindowX;
    dc->WindowY = state->WindowY;
    dc->CurX = state->CurX;
    dc->CurY = state->CurY;
    dc->AppClip = state->AppClip;
    dc->HasAppClip = state->HasAppClip;
    dc->SelectedBrush = state->Brush;
    dc->SelectedPen = state->Pen;
    dc->SelectedFont = state->Font;
    memcpy((void *)(attr + DCATTR_CRBACKGND), state->Attr, sizeof(state->Attr));
    memcpy((void *)a[3], &dc->AppClip, sizeof(dc->AppClip));
    *(UINT32 *)(a[3] + sizeof(dc->AppClip)) = dc->HasAppClip;
    while (dc->Saved && dc->Saved->Level >= level) {
        W32K_SAVED_DC *discard = dc->Saved;
        dc->Saved = discard->Next;
        ExFreePool(discard);
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Services: memory DCs and bitmaps                                    */
/* ------------------------------------------------------------------ */

static UINT64 gdi_stock_bitmap(void)
{
    PKPROCESS owner = gdi_current_process();
    for (UINT16 i = 1; i < GDI_MAX_OBJECTS; ++i) {
        W32K_OBJECT *object = &g_gdi_objects[i];
        if (object->Type == GDI_TYPE_BITMAP && object->Owner == owner &&
            object->u.Bitmap.Stock)
            return ((UINT64)object->Upper << 16) | i;
    }

    W32K_OBJECT *object = NULL;
    UINT64 handle = gdi_allocate(GDI_TYPE_BITMAP, 0, &object);
    if (!handle) return 0;
    W32K_BITMAP *bitmap = &object->u.Bitmap;
    bitmap->Stock = TRUE;
    bitmap->Surface = (W32K_SURFACE){
        .Bits = &bitmap->StockPixel, .Width = 1, .Height = 1, .Stride = 1
    };
    return handle;
}

/* A memory DC starts with a real, restorable 1x1 stock bitmap. */
UINT64 NtGdiCreateCompatibleDC(UINT64 *a)
{
    UINT64 stock = gdi_stock_bitmap();
    if (!stock) return 0;
    UINT64 attr = gdi_allocate_attr();
    if (!attr)
        return 0;
    W32K_OBJECT *object = NULL;
    UINT64 hdc = gdi_allocate(GDI_TYPE_DC, attr, &object);
    if (!hdc)
        return 0;
    W32K_DC *dc = &object->u.Dc;
    dc->SelectedBitmap = stock;
    dc->Surface = &gdi_object(stock, GDI_TYPE_BITMAP)->u.Bitmap.Surface;
    dc->ClipW = dc->ClipH = 1;
    *(UINT32 *)(attr + DCATTR_CRBACKGND) = 0x00FFFFFF;
    *(UINT32 *)(attr + DCATTR_ULBACKGND) = 0x00FFFFFF;
    *(UINT32 *)(attr + DCATTR_CRBRUSH) = 0x00FFFFFF;
    *(UINT32 *)(attr + DCATTR_ULBRUSH) = 0x00FFFFFF;
    return hdc;
}

static UINT64 gdi_create_bitmap(INT32 width, INT32 height)
{
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192)
        return 0;
    SIZE_T bytes = (SIZE_T)width * (SIZE_T)height * 4;
    void *bits = ExAllocatePoolWithTag(NonPagedPool, bytes, 'mtiB');
    if (!bits)
        return 0;
    memset(bits, 0, bytes);

    W32K_OBJECT *object = NULL;
    UINT64 handle = gdi_allocate(GDI_TYPE_BITMAP, 0, &object);
    if (!handle) {
        ExFreePool(bits);
        return 0;
    }
    object->u.Bitmap.Storage = bits;
    object->u.Bitmap.Surface.Bits = bits;
    object->u.Bitmap.Surface.Width = (UINT32)width;
    object->u.Bitmap.Surface.Height = (UINT32)height;
    object->u.Bitmap.Surface.Stride = (UINT32)width;
    object->u.Bitmap.Surface.IsScreen = FALSE;
    return handle;
}

/* HBITMAP NtGdiCreateCompatibleBitmap(HDC, int cx, int cy) */
UINT64 NtGdiCreateCompatibleBitmap(UINT64 *a)
{
    return gdi_create_bitmap((INT32)a[1], (INT32)a[2]);
}

/* HBITMAP NtGdiCreateBitmap(int cx, int cy, UINT planes, UINT bpp, void *bits) */
UINT64 NtGdiCreateBitmap(UINT64 *a)
{
    INT32 width = (INT32)a[0], height = (INT32)a[1];
    const UINT8 *source = (const UINT8 *)a[4];
    if (!source) return gdi_create_bitmap(width, height);
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
        a[2] != 1 || a[3] != 1)
        return 0;

    /* CreateBitmap accepts word-aligned, MSB-first monochrome scanlines.
     * The renderer stores expanded pixels on the device surface. */
    SIZE_T stride = ((UINT32)width + 15) / 16 * 2;
    if (!MmProbeForRead(a[4], stride * height)) return 0;
    UINT64 handle = gdi_create_bitmap(width, height);
    W32K_OBJECT *bitmap = gdi_object(handle, GDI_TYPE_BITMAP);
    if (!bitmap) return 0;
    UINT32 white = GfxColor(255, 255, 255);
    UINT32 *destination = bitmap->u.Bitmap.Surface.Bits;
    for (INT32 y = 0; y < height; ++y) {
        const UINT8 *row = source + (SIZE_T)y * stride;
        for (INT32 x = 0; x < width; ++x)
            *destination++ = row[x / 8] & (0x80u >> (x % 8)) ? white : 0;
    }
    return handle;
}

/* HBITMAP NtGdiSelectBitmap(HDC, HBITMAP): binds the memory DC to the bitmap's
 * pixels, which is what makes a memory DC drawable. */
UINT64 NtGdiSelectBitmap(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    W32K_OBJECT *bitmap = gdi_object(a[1], GDI_TYPE_BITMAP);
    if (!dc || !bitmap || dc->Hwnd || dc->Surface == &dc->DeviceSurface)
        return 0;
    UINT64 previous = dc->SelectedBitmap;
    dc->SelectedBitmap = a[1];
    dc->Surface = &bitmap->u.Bitmap.Surface;
    dc->OrgX = dc->OrgY = 0;
    dc->ClipX = dc->ClipY = 0;
    dc->ClipW = (INT32)bitmap->u.Bitmap.Surface.Width;
    dc->ClipH = (INT32)bitmap->u.Bitmap.Surface.Height;
    return previous;
}

UINT64 NtGdiSelectBrush(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc || (a[1] && !gdi_object(a[1], GDI_TYPE_BRUSH)))
        return 0;
    UINT64 previous = dc->SelectedBrush;
    dc->SelectedBrush = a[1];
    return previous;
}

UINT64 NtGdiSelectPen(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc || !gdi_object(a[1], GDI_TYPE_PEN))
        return 0;
    UINT64 previous = dc->SelectedPen;
    dc->SelectedPen = a[1];
    return previous;
}

UINT64 NtGdiSelectFont(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc || !gdi_object(a[1], GDI_TYPE_FONT))
        return 0;
    UINT64 previous = dc->SelectedFont;
    dc->SelectedFont = a[1];
    return previous;
}

/* HANDLE NtGdiGetDCObject(HDC, int type): GDI_OBJECT_TYPE_BRUSH == 0x10,
 * _PEN == 0x30, _FONT == 0x0A, _BITMAP == 0x05. */
UINT64 NtGdiGetDCObject(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc)
        return 0;
    switch ((UINT32)a[1]) {
    case GDI_TYPE_BRUSH:  return dc->SelectedBrush;
    case GDI_TYPE_PEN:    return dc->SelectedPen;
    case GDI_TYPE_FONT:   return dc->SelectedFont;
    case GDI_TYPE_BITMAP: return dc->SelectedBitmap;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Services: drawing                                                   */
/* ------------------------------------------------------------------ */

/* The colour a fill uses: the selected brush, or the DC brush colour cached in
 * DC_ATTR when nothing has been selected. */
static void dc_fill_brush(UINT64 hdc, W32K_DC *dc,
                          INT32 x, INT32 y, INT32 w, INT32 h)
{
    W32K_OBJECT *brush = gdi_object(dc->SelectedBrush, GDI_TYPE_BRUSH);
    if (brush && brush->u.Brush.Hollow) return;
    const W32K_SURFACE *pattern = brush ? &brush->u.Brush.Pattern : NULL;
    if (!pattern || !pattern->Bits) {
        UINT64 attr = dc_attr(hdc);
        UINT32 color = brush && !brush->u.Brush.UseDcColor ? brush->u.Brush.Color :
            attr ? *(volatile UINT32 *)(attr + DCATTR_CRBRUSH) : 0x00FFFFFF;
        dc_fill(dc, x, y, w, h, color);
        return;
    }
    if (!dc_clip(dc, &x, &y, &w, &h)) return;
    dc_damage(dc, x, y, w, h);
    BOOLEAN clipped = dc->Surface->IsScreen && dc->Hwnd &&
        !W32kScreenRectUnobscured(dc->Hwnd, x, y, w, h);
    INT32 pw = (INT32)pattern->Width, ph = (INT32)pattern->Height;
    UINT64 attr = dc_attr(hdc);
    INT32 brush_x = attr ? *(volatile INT32 *)(attr + DCATTR_BRUSH_ORG_X) : 0;
    INT32 brush_y = attr ? *(volatile INT32 *)(attr + DCATTR_BRUSH_ORG_Y) : 0;
    INT32 px = (INT32)(((INT64)x - dc->OrgX - brush_x) % pw);
    INT32 py = (INT32)(((INT64)y - dc->OrgY - brush_y) % ph);
    if (px < 0) px += pw;
    if (py < 0) py += ph;
    for (INT32 row = 0; row < h; ++row) {
        const UINT32 *source = pattern->Bits + (SIZE_T)py * pattern->Stride;
        INT32 col_in_pattern = px;
        for (INT32 col = 0; col < w; ++col) {
            if (!clipped || W32kScreenPixelVisible(dc->Hwnd, x + col, y + row))
                surface_pixel(dc->Surface, x + col, y + row, source[col_in_pattern]);
            if (++col_in_pattern == pw) col_in_pattern = 0;
        }
        if (++py == ph) py = 0;
    }
}

static UINT32 dc_pen_color(UINT64 hdc, W32K_DC *dc, BOOLEAN *hollow)
{
    W32K_OBJECT *pen = gdi_object(dc->SelectedPen, GDI_TYPE_PEN);
    if (hollow)
        *hollow = pen ? pen->u.Brush.Hollow : FALSE;
    if (pen)
        return pen->u.Brush.Color;
    UINT64 attr = dc_attr(hdc);
    return attr ? *(volatile UINT32 *)(attr + DCATTR_CRPEN) : 0;
}

/* BOOL NtGdiPatBlt(HDC, int x, int y, int w, int h, DWORD rop) */
UINT64 NtGdiPatBlt(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc || !dc->Surface)
        return 0;
    UINT32 rop = (UINT32)a[5];
    INT32 x = (INT32)a[1], y = (INT32)a[2], w = (INT32)a[3], h = (INT32)a[4];
    switch (rop) {
    case 0x00000042: dc_fill(dc, x, y, w, h, 0x00000000); break; /* BLACKNESS */
    case 0x00FF0062: dc_fill(dc, x, y, w, h, 0x00FFFFFF); break; /* WHITENESS */
    default: dc_fill_brush(a[0], dc, x, y, w, h); break;
    }
    dc_present(dc);
    return 1;
}

/* BOOL NtGdiBitBlt(HDC dst, int x, int y, int w, int h, HDC src, int sx,
 *                  int sy, DWORD rop, DWORD backColour, FLONG flags) */
UINT64 NtGdiBitBlt(UINT64 *a)
{
    W32K_DC *dst = dc_from_handle(a[0]);
    W32K_DC *src = dc_from_handle(a[5]);
    if (!dst || !dst->Surface)
        return 0;
    INT32 x = (INT32)a[1], y = (INT32)a[2];
    INT32 w = (INT32)a[3], h = (INT32)a[4];
    UINT32 rop = (UINT32)a[8];
    /* A blit with no source is a pattern fill; that is how a lot of client code
     * clears a rectangle. */
    if (!src || !src->Surface) {
        if (rop == 0x00000042 || rop == 0x00FF0062) {
            dc_fill(dst, x, y, w, h,
                    rop == 0x00000042 ? 0x00000000 : 0x00FFFFFF);
            dc_present(dst);
            return 1;
        }
        return 0;
    }

    INT32 sx = (INT32)a[6], sy = (INT32)a[7];
    if (src->Surface->Bits != dst->Surface->Bits) {
        INT32 dx = x, dy = y, dw = w, dh = h;
        if (!dc_clip(dst, &dx, &dy, &dw, &dh))
            return 1;
        INT64 left = (INT64)src->OrgX + src->ViewX + sx +
                     ((INT64)dx - dst->OrgX - dst->ViewX - x);
        INT64 top = (INT64)src->OrgY + src->ViewY + sy +
                    ((INT64)dy - dst->OrgY - dst->ViewY - y);
        if (left >= 0 && top >= 0 && left + dw <= src->Surface->Width &&
            top + dh <= src->Surface->Height &&
            (!dst->Surface->IsScreen || !dst->Hwnd ||
             W32kScreenRectUnobscured(dst->Hwnd, dx, dy, dw, dh))) {
            UINT32 mask = !dst->SelectedBitmap && src->SelectedBitmap
                        ? ~gdi_inverse_alpha_mask() : 0xffffffffu;
            dc_damage(dst, dx, dy, dw, dh);
            for (INT32 row = 0; row < dh; ++row) {
                const UINT32 *source = src->Surface->Bits +
                    (UINT64)(top + row) * src->Surface->Stride + left;
                UINT32 *destination = dst->Surface->Bits +
                    (UINT64)(dy + row) * dst->Surface->Stride + dx;
                if (mask == 0xffffffffu) {
                    memcpy(destination, source, (UINT64)dw * sizeof(*destination));
                } else {
                    for (INT32 col = 0; col < dw; ++col)
                        destination[col] = source[col] & mask;
                }
            }
            dc_present(dst);
            return 1;
        }
    }
    for (INT32 row = 0; row < h; row++) {
        for (INT32 col = 0; col < w; col++) {
            INT64 source_x = (INT64)src->OrgX + src->ViewX + sx + col;
            INT64 source_y = (INT64)src->OrgY + src->ViewY + sy + row;
            if (source_x < 0 || source_y < 0 ||
                source_x >= (INT32)src->Surface->Width ||
                source_y >= (INT32)src->Surface->Height)
                continue;
            UINT32 pixel = src->Surface->Bits[(UINT32)source_y *
                                              src->Surface->Stride +
                                              (UINT32)source_x];
            INT32 dx = x + col, dy = y + row, dw = 1, dh = 1;
            if (!dc_clip(dst, &dx, &dy, &dw, &dh))
                continue;
            if (!dst->SelectedBitmap && src->SelectedBitmap)
                pixel &= ~gdi_inverse_alpha_mask();
            dc_pixel(dst, dx, dy, pixel);
        }
    }
    dc_present(dst);
    return 1;
}

static UINT32 stretch_sample(const W32K_SURFACE *surface, UINT32 mode,
                             INT64 left, INT64 top, INT64 right, INT64 bottom)
{
    if (right > surface->Width) right = surface->Width;
    if (bottom > surface->Height) bottom = surface->Height;
    if (mode == 3 || (right - left == 1 && bottom - top == 1))
        return surface->Bits[(SIZE_T)top * surface->Stride + left];

    UINT32 value = mode == 1 ? 0xffffffffu : 0;
    UINT64 red = 0, green = 0, blue = 0;
    for (INT64 y = top; y < bottom; ++y) {
        const UINT32 *row = surface->Bits + (SIZE_T)y * surface->Stride;
        for (INT64 x = left; x < right; ++x) {
            UINT32 pixel = row[x];
            if (mode == 1) value &= pixel;
            else if (mode == 2) value |= pixel;
            else {
                red += (pixel >> GfxFramebuffer.RedShift) & 255;
                green += (pixel >> GfxFramebuffer.GreenShift) & 255;
                blue += (pixel >> GfxFramebuffer.BlueShift) & 255;
            }
        }
    }
    if (mode != 4) return value;
    UINT64 count = (right - left) * (bottom - top);
    return (UINT32)(red / count) << GfxFramebuffer.RedShift |
           (UINT32)(green / count) << GfxFramebuffer.GreenShift |
           (UINT32)(blue / count) << GfxFramebuffer.BlueShift;
}

typedef enum { BlitCopy, BlitColorKey, BlitAlpha } W32K_BLIT_MODE;

static UINT32 alpha_blit_pixel(UINT32 source, UINT32 dest, UINT32 opacity,
                              BOOLEAN per_pixel, BOOLEAN inverse_dest)
{
    UINT32 alpha_mask = gdi_inverse_alpha_mask();
    UINT32 alpha_shift = alpha_mask ? __builtin_ctz(alpha_mask) : 24;
    UINT32 source_alpha = per_pixel ? (source & alpha_mask) >> alpha_shift : 255;
    UINT32 alpha = (source_alpha * opacity + 127) / 255;
    if (!alpha) return dest;
    UINT32 rest = 255 - alpha;
    const UINT8 shifts[] = {
        GfxFramebuffer.RedShift, GfxFramebuffer.GreenShift, GfxFramebuffer.BlueShift
    };
    UINT32 dest_alpha = (dest & alpha_mask) >> alpha_shift;
    if (inverse_dest) dest_alpha = 255 - dest_alpha;
    UINT32 result_alpha = alpha + (dest_alpha * rest + 127) / 255;
    if (inverse_dest) result_alpha = 255 - result_alpha;
    UINT32 result = (result_alpha << alpha_shift) & alpha_mask;
    for (UINT32 i = 0; i < sizeof(shifts); ++i) {
        UINT32 shift = shifts[i];
        UINT32 component = ((((source >> shift) & 255) * opacity) +
                            (((dest >> shift) & 255) * rest) + 127) / 255;
        result |= (component > 255 ? 255 : component) << shift;
    }
    return result;
}

/* Destination clipping preserves the original scale and source origin. */
static UINT64 stretch_blt(UINT64 *a, W32K_BLIT_MODE operation)
{
    W32K_DC *dst = dc_from_handle(a[0]);
    W32K_DC *src = dc_from_handle(a[5]);
    INT32 x = (INT32)a[1], y = (INT32)a[2];
    INT32 width = (INT32)a[3], height = (INT32)a[4];
    INT32 sx = (INT32)a[6], sy = (INT32)a[7];
    INT32 source_width = (INT32)a[8], source_height = (INT32)a[9];
    if (!dst || !dst->Surface || !src || !src->Surface ||
        width <= 0 || height <= 0 || source_width <= 0 || source_height <= 0 ||
        width > 8192 || height > 8192 || source_width > 8192 ||
        source_height > 8192 || (operation == BlitCopy && (UINT32)a[10] != 0x00CC0020))
        return 0;

    UINT32 blend = (UINT32)a[10];
    if (operation == BlitAlpha && (blend & 0xfe00ffffu))
        return 0;
    INT32 clipped_x = x, clipped_y = y, clipped_width = width,
          clipped_height = height;
    if (!dc_clip(dst, &clipped_x, &clipped_y, &clipped_width,
                 &clipped_height))
        return 1;
    INT64 origin_x = (INT64)dst->OrgX + dst->ViewX + x;
    INT64 origin_y = (INT64)dst->OrgY + dst->ViewY + y;
    INT64 source_origin_x = (INT64)src->OrgX + src->ViewX + sx;
    INT64 source_origin_y = (INT64)src->OrgY + src->ViewY + sy;
    if (operation != BlitCopy && src->Surface->Bits == dst->Surface->Bits &&
        origin_x < source_origin_x + source_width &&
        source_origin_x < origin_x + width &&
        origin_y < source_origin_y + source_height &&
        source_origin_y < origin_y + height)
        return 0;
    UINT32 key = gdi_pixel((UINT32)a[10]);
    UINT32 rgb_mask = GfxColor(255, 255, 255);
    UINT64 attr = dc_attr(a[0]);
    UINT32 mode = attr ? *(volatile UINT32 *)(attr + DCATTR_STRETCH_MODE) : 0;
    if (operation != BlitCopy || mode < 1 || mode > 4) mode = 3;
    /* HALFTONE includes every source pixel touched by the destination pixel. */
    INT32 round_x = mode == 4 ? width - 1 : 0;
    INT32 round_y = mode == 4 ? height - 1 : 0;
    for (INT32 row = 0; row < clipped_height; ++row) {
        INT32 dest_y = clipped_y + row;
        INT64 original_y = dest_y - origin_y;
        INT64 source_y = source_origin_y + original_y * source_height / height;
        INT64 source_bottom = source_origin_y +
            ((original_y + 1) * source_height + round_y) / height;
        if (source_bottom <= source_y) source_bottom = source_y + 1;
        if (source_y < 0 || source_y >= src->Surface->Height) continue;
        for (INT32 col = 0; col < clipped_width; ++col) {
            INT32 dest_x = clipped_x + col;
            INT64 original_x = dest_x - origin_x;
            INT64 source_x = source_origin_x + original_x * source_width / width;
            if (source_x < 0 || source_x >= src->Surface->Width ||
                (dst->Surface->IsScreen && dst->Hwnd &&
                 !W32kScreenPixelVisible(dst->Hwnd, dest_x, dest_y)))
                continue;
            INT64 source_right = source_origin_x +
                ((original_x + 1) * source_width + round_x) / width;
            if (source_right <= source_x) source_right = source_x + 1;
            UINT32 pixel = stretch_sample(src->Surface, mode, source_x,
                                          source_y, source_right, source_bottom);
            if (operation == BlitColorKey && (pixel & rgb_mask) == key)
                continue;
            if (operation == BlitAlpha) {
                UINT32 previous = dst->Surface->Bits[(UINT64)dest_y *
                    dst->Surface->Stride + dest_x];
                pixel = alpha_blit_pixel(pixel, previous, (blend >> 16) & 255,
                                         (blend >> 24) != 0,
                                         !dst->SelectedBitmap);
            } else if (!dst->SelectedBitmap && src->SelectedBitmap) {
                pixel &= rgb_mask;
            }
            surface_pixel(dst->Surface, dest_x, dest_y, pixel);
        }
    }
    dc_damage(dst, clipped_x, clipped_y, clipped_width, clipped_height);
    dc_present(dst);
    return 1;
}

UINT64 NtGdiStretchBlt(UINT64 *a)
{
    INT32 width = (INT32)a[3], height = (INT32)a[4];
    if (width > 0 && height > 0 && width <= 8192 && height <= 8192 &&
        width == (INT32)a[8] && height == (INT32)a[9] &&
        (UINT32)a[10] == 0x00cc0020) {
        W32K_DC *dst = dc_from_handle(a[0]), *src = dc_from_handle(a[5]);
        if (dst && dst->Surface && src && src->Surface &&
            dst->Surface->Bits != src->Surface->Bits) {
            UINT64 args[] = {a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[10]};
            return NtGdiBitBlt(args);
        }
    }
    return stretch_blt(a, BlitCopy);
}

UINT64 SvNtGdiTransparentBlt(UINT64 *a)
{
    return stretch_blt(a, BlitColorKey);
}

/* Snapshot the source DC. Store straight framebuffer RGB with inverse
 * opacity, as used by transparent window surfaces. AC_SRC_ALPHA sources
 * supply premultiplied components and must not be multiplied twice. */
BOOLEAN W32kReadLayer(UINT64 source, INT32 x, INT32 y, UINT32 width, UINT32 height,
                      UINT32 *pixels, UINT32 blend, BOOLEAN keyed, UINT32 key)
{
    W32K_DC *dc = dc_from_handle(source);
    if (!dc || !dc->Surface || !dc->Surface->Bits || (blend & 0xfe00ffffu)) return FALSE;
    INT64 sx = (INT64)x + dc->OrgX + dc->ViewX, sy = (INT64)y + dc->OrgY + dc->ViewY;
    if (sx < 0 || sy < 0 || sx + width > dc->Surface->Width || sy + height > dc->Surface->Height)
        return FALSE;
    UINT32 mask = gdi_inverse_alpha_mask();
    if (!mask || (mask >> __builtin_ctz(mask)) != 255) return FALSE;
    UINT32 shift = __builtin_ctz(mask), opacity = (blend >> 16) & 255;
    UINT32 color = gdi_pixel(key);
    for (UINT32 row = 0; row < height; ++row) {
        const UINT32 *src = dc->Surface->Bits + (sy + row) * dc->Surface->Stride + sx;
        for (UINT32 col = 0; col < width; ++col) {
            UINT32 pixel = src[col], rgb = pixel & ~mask;
            UINT32 alpha = (blend >> 24) ? (pixel & mask) >> shift : 255;
            if (keyed && rgb == color) alpha = 0;
            if (alpha && alpha != 255) {
                rgb = 0;
                for (UINT32 bit = 0; bit < 32; bit += 8) {
                    if (bit == shift) continue;
                    UINT32 c = (((pixel >> bit) & 255) * 255 + alpha/2) / alpha;
                    rgb |= (c > 255 ? 255 : c) << bit;
                }
            }
            *pixels++ = rgb | ((255 - (alpha * opacity + 127) / 255) << shift);
        }
    }
    return TRUE;
}

UINT64 SvNtGdiAlphaBlend(UINT64 *a)
{
    return stretch_blt(a, BlitAlpha);
}

/* Copy an RGB software surface into a DC's client rectangle. The service is
 * fast path for copying a user RGB surface into a window DC. */
/* Private readback for a DIB section after native raster operations. */
UINT64 NtGdiReadUserBuffer(UINT64 *a)
{
    W32K_DC *dc=dc_from_handle(a[0]);
    UINT32 *out=(UINT32*)a[1];UINT32 w=(UINT32)a[2],h=(UINT32)a[3];
    if(!dc||!dc->Surface||dc->Surface->IsScreen||!out||!w||!h||
       w>dc->Surface->Width||h>dc->Surface->Height||
       !MmProbeForWrite(a[1],(UINT64)w*h*4))return 0;
    UINT32 alpha_mask = gdi_inverse_alpha_mask();
    UINT32 alpha_shift = alpha_mask ? __builtin_ctz(alpha_mask) : 24;
    if (dc->SelectedBitmap && GfxFramebuffer.RedShift == 16 &&
        GfxFramebuffer.GreenShift == 8 && GfxFramebuffer.BlueShift == 0 &&
        alpha_mask == 0xff000000u) {
        for (UINT32 y = 0; y < h; ++y)
            memcpy(out + (UINT64)y * w, dc->Surface->Bits + (UINT64)y * dc->Surface->Stride,
                   (UINT64)w * sizeof(*out));
        return 1;
    }
    for(UINT32 y=0;y<h;y++)for(UINT32 x=0;x<w;x++){
        UINT32 v=dc->Surface->Bits[(UINT64)y*dc->Surface->Stride+x];
        UINT32 alpha = (v & alpha_mask) >> alpha_shift;
        if (!dc->SelectedBitmap) alpha = 255 - alpha;
        out[(UINT64)y*w+x]=(alpha<<24)|(((v>>GfxFramebuffer.RedShift)&255)<<16)|
            (((v>>GfxFramebuffer.GreenShift)&255)<<8)|((v>>GfxFramebuffer.BlueShift)&255);
    }
    return 1;
}

UINT64 NtGdiBlitUserBuffer(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    const UINT32 *source = (const UINT32 *)a[1];
    UINT32 width = (UINT32)a[2], height = (UINT32)a[3];
    UINT32 source_x = (UINT32)a[4], source_y = (UINT32)a[5];
    UINT32 copy_width = (UINT32)a[6], copy_height = (UINT32)a[7];
    if (!dc || !dc->Surface || !source || !width || !height ||
        width > 4096 || height > 2160 || !copy_width || !copy_height ||
        source_x >= width || source_y >= height ||
        copy_width > width - source_x || copy_height > height - source_y ||
        !MmProbeForRead((UINT64)source, (UINT64)width * height * sizeof(UINT32)))
        return 0;

    INT32 x = 0, y = 0, w = (INT32)copy_width, h = (INT32)copy_height;
    BOOLEAN bitmap = dc->SelectedBitmap && !dc->Surface->IsScreen;
    if (bitmap) {
        /* Synchronize DIB storage in bitmap coordinates, even with a clip or
         * viewport origin selected for later drawing operations. */
        if (copy_width > dc->Surface->Width || copy_height > dc->Surface->Height)
            return 0;
    } else {
        if (!dc_clip_coords(dc, &x, &y, &w, &h, FALSE))
            return 1;
        dc_damage(dc, x, y, w, h);
    }
    BOOLEAN unobscured = !dc->Surface->IsScreen || !dc->Hwnd ||
        W32kScreenRectUnobscured(dc->Hwnd, x, y, w, h);
    UINT32 alpha_mask = gdi_inverse_alpha_mask();
    UINT32 alpha_shift = alpha_mask ? __builtin_ctz(alpha_mask) : 24;
    if (bitmap && GfxFramebuffer.RedShift == 16 && GfxFramebuffer.GreenShift == 8 &&
        GfxFramebuffer.BlueShift == 0 && alpha_mask == 0xff000000u) {
        for (UINT32 row = 0; row < copy_height; ++row)
            memcpy(dc->Surface->Bits + (UINT64)row * dc->Surface->Stride,
                   source + (UINT64)(source_y + row) * width + source_x,
                   (UINT64)copy_width * sizeof(*source));
        return 1;
    }
    INT32 org_x = bitmap ? 0 : dc->OrgX;
    INT32 org_y = bitmap ? 0 : dc->OrgY;
    for (INT32 row = 0; row < h; ++row) {
        const UINT32 *src = source +
            (UINT64)(source_y + y + row - org_y) * width +
            (source_x + x - org_x);
        UINT32 *dst = dc->Surface->Bits + (UINT64)(y + row) *
                      dc->Surface->Stride + x;
        for (INT32 col = 0; col < w; ++col) {
            if (!unobscured &&
                !W32kScreenPixelVisible(dc->Hwnd, x + col, y + row))
                continue;
            UINT32 rgb = src[col];
            UINT32 alpha = dc->SelectedBitmap ? (rgb >> 24) << alpha_shift : 0;
            dst[col] = (alpha & alpha_mask) |
                       ((rgb >> 16) & 0xffu) << GfxFramebuffer.RedShift |
                       ((rgb >> 8) & 0xffu) << GfxFramebuffer.GreenShift |
                       (rgb & 0xffu) << GfxFramebuffer.BlueShift;
        }
    }
    dc_present(dc);
    return 1;
}

UINT64 NtGdiSetPixel(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc || !dc->Surface)
        return (UINT64)-1;
    INT32 x = (INT32)a[1], y = (INT32)a[2], w = 1, h = 1;
    if (dc_clip(dc, &x, &y, &w, &h))
        dc_pixel(dc, x, y, gdi_pixel((UINT32)a[3]));
    dc_present(dc);
    return a[3];
}

UINT64 SvNtGdiGetPixel(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    INT32 x = (INT32)a[1], y = (INT32)a[2], w = 1, h = 1;
    if (!dc || !dc->Surface || !dc_clip(dc, &x, &y, &w, &h) ||
        (dc->Surface->IsScreen && dc->Hwnd &&
         !W32kScreenPixelVisible(dc->Hwnd, x, y)))
        return 0xffffffffu;
    UINT32 pixel = dc->Surface->Bits[(SIZE_T)y * dc->Surface->Stride + x];
    return ((pixel >> GfxFramebuffer.RedShift) & 255) |
           (((pixel >> GfxFramebuffer.GreenShift) & 255) << 8) |
           (((pixel >> GfxFramebuffer.BlueShift) & 255) << 16);
}

static BOOLEAN flood_fill_matches(W32K_DC *dc, INT32 x, INT32 y,
                                   UINT32 color, BOOLEAN surface)
{
    if (dc->Surface->IsScreen && dc->Hwnd &&
        !W32kScreenPixelVisible(dc->Hwnd, x, y))
        return FALSE;
    UINT32 pixel = dc->Surface->Bits[(SIZE_T)y * dc->Surface->Stride + x];
    BOOLEAN equal = (pixel & ~gdi_inverse_alpha_mask()) == color;
    return surface ? equal : !equal;
}

UINT64 SvNtGdiFloodFill(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    INT32 seed_x = (INT32)a[1], seed_y = (INT32)a[2], one = 1, also_one = 1;
    UINT32 mode = (UINT32)a[4];
    if (!dc || !dc->Surface || mode > 1 ||
        !dc_clip(dc, &seed_x, &seed_y, &one, &also_one))
        return 0;
    UINT32 color = gdi_pixel((UINT32)a[3]) & ~gdi_inverse_alpha_mask();
    BOOLEAN surface = mode != 0;
    if (!flood_fill_matches(dc, seed_x, seed_y, color, surface))
        return 0;

    INT64 origin_x = (INT64)dc->OrgX + dc->ViewX;
    INT64 origin_y = (INT64)dc->OrgY + dc->ViewY;
    INT32 left = dc->ClipX - origin_x, top = dc->ClipY - origin_y;
    INT32 width = dc->ClipW, height = dc->ClipH;
    if (!dc_clip(dc, &left, &top, &width, &height)) return 0;
    SIZE_T cells = (SIZE_T)width * height;
    if (cells > 0xffffffffu) return 0;
    SIZE_T visited_bytes = (cells + 7) / 8;
    UINT32 *queue = ExAllocatePoolWithTag(NonPagedPool,
        cells * sizeof(*queue) + visited_bytes, 'dFlF');
    if (!queue) return 0;
    UINT8 *visited = (UINT8 *)(queue + cells);
    memset(visited, 0, visited_bytes);
    UINT32 seed = (UINT32)(seed_y - top) * width + (seed_x - left);
    queue[0] = seed;
    visited[seed / 8] |= 1u << (seed % 8);

    static const INT32 dx[] = {-1, 1, 0, 0};
    static const INT32 dy[] = {0, 0, -1, 1};
    SIZE_T tail = 1;
    for (SIZE_T head = 0; head < tail; ++head) {
        INT32 x = queue[head] % width, y = queue[head] / width;
        for (UINT32 direction = 0; direction < 4; ++direction) {
            INT32 nx = x + dx[direction], ny = y + dy[direction];
            if (nx < 0 || nx >= width || ny < 0 || ny >= height) continue;
            UINT32 i = (UINT32)ny * width + nx;
            UINT8 bit = 1u << (i % 8);
            if (!(visited[i / 8] & bit) &&
                flood_fill_matches(dc, left + nx, top + ny, color, surface)) {
                visited[i / 8] |= bit;
                queue[tail++] = i;
            }
        }
    }

    for (INT32 y = 0; y < height; ++y) {
        for (INT32 x = 0; x < width;) {
            UINT32 i = (UINT32)y * width + x;
            if (!(visited[i / 8] & (1u << (i % 8)))) {
                ++x;
                continue;
            }
            INT32 start = x;
            do { ++i; ++x; }
            while (x < width && (visited[i / 8] & (1u << (i % 8))));
            dc_fill_brush(a[0], dc, left + start - origin_x,
                          top + y - origin_y, x - start, 1);
        }
    }
    ExFreePool(queue);
    dc_present(dc);
    return 1;
}

static void dc_set_current_position(UINT64 hdc, W32K_DC *dc, INT32 x, INT32 y)
{
    dc->CurX = x;
    dc->CurY = y;
    UINT64 attr = dc_attr(hdc);
    if (attr) {
        *(INT32 *)(attr + DCATTR_CUR_X) = x;
        *(INT32 *)(attr + DCATTR_CUR_Y) = y;
    }
}

UINT64 NtGdiMoveTo(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc)
        return 0;
    INT32 *old = (INT32 *)a[3];
    if (old && MmProbeForWrite((UINT64)old, 8)) {
        old[0] = dc->CurX;
        old[1] = dc->CurY;
    }
    dc_set_current_position(a[0], dc, (INT32)a[1], (INT32)a[2]);
    return 1;
}

/* Straight Bresenham in DC coordinates; each pixel is clipped individually. */
UINT64 NtGdiLineTo(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc || !dc->Surface)
        return 0;
    BOOLEAN hollow = FALSE;
    UINT32 pixel = gdi_pixel(dc_pen_color(a[0], dc, &hollow));
    INT32 x0 = dc->CurX, y0 = dc->CurY;
    INT32 x1 = (INT32)a[1], y1 = (INT32)a[2];
    dc_set_current_position(a[0], dc, x1, y1);
    if (hollow)
        return 1;

    INT32 dx = x1 > x0 ? x1 - x0 : x0 - x1;
    INT32 dy = y1 > y0 ? y1 - y0 : y0 - y1;
    INT32 sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    INT32 err = dx - dy;
    for (;;) {
        INT32 px = x0, py = y0, pw = 1, ph = 1;
        if (dc_clip(dc, &px, &py, &pw, &ph))
            dc_pixel(dc, px, py, pixel);
        if (x0 == x1 && y0 == y1)
            break;
        INT32 e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx)  { err += dx; y0 += sy; }
    }
    dc_present(dc);
    return 1;
}

/* BOOL NtGdiRectangle(HDC, int left, int top, int right, int bottom):
 * brush-filled interior with a one-pixel pen border. */
UINT64 NtGdiRectangle(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc || !dc->Surface)
        return 0;
    INT32 left = (INT32)a[1], top = (INT32)a[2];
    INT32 right = (INT32)a[3], bottom = (INT32)a[4];
    if (right < left || bottom < top)
        return 0;

    BOOLEAN pen_hollow = FALSE;
    UINT32 edge = dc_pen_color(a[0], dc, &pen_hollow);
    dc_fill_brush(a[0], dc, left, top, right - left, bottom - top);
    if (!pen_hollow) {
        dc_fill(dc, left, top, right - left, 1, edge);
        dc_fill(dc, left, bottom - 1, right - left, 1, edge);
        dc_fill(dc, left, top, 1, bottom - top, edge);
        dc_fill(dc, right - 1, top, 1, bottom - top, edge);
    }
    dc_present(dc);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Services: text                                                      */
/* ------------------------------------------------------------------ */

static const GFX_FONT_FACE *dc_font_face(const W32K_DC *dc)
{
    W32K_OBJECT *font = dc && dc->SelectedFont ?
        gdi_object(dc->SelectedFont, GDI_TYPE_FONT) : NULL;
    return GfxUiFontForHeight(font ? font->u.Font.Height :
                              SvUiFontUiFace.EmPixels);
}

/* BOOL NtGdiExtTextOutW(HDC, int x, int y, UINT flags, const RECT *clip,
 *                       const WCHAR *text, int count, const INT *dx,
 *                       DWORD codePage)
 *
 * ETO_OPAQUE fills the supplied rectangle even for an empty string.
 * Advances come from the proportional UI face, so a string laid out by the
 * client and the same string measured by GetTextExtent line up exactly. */
UINT64 NtGdiExtTextOutW(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc || !dc->Surface)
        return 0;

    INT32 x = (INT32)a[1], y = (INT32)a[2];
    UINT32 flags = (UINT32)a[3];
    const UINT16 *text = (const UINT16 *)a[5];
    INT32 count = (INT32)a[6];
    if (count < 0 || count > 4096)
        return 0;
    if (count && (!text || !MmProbeForRead((UINT64)text,
                                           (SIZE_T)count * sizeof(UINT16))))
        return 0;

    UINT32 fg = dc_text_color(a[0]), bg = dc_bk_color(a[0]);
    BOOLEAN opaque = (flags & 0x0002) != 0;
    const W32K_CLIP_RECT *rect = (const W32K_CLIP_RECT *)a[4];
    if (rect && (flags & 0x0006) && !MmProbeForRead(a[4], sizeof(*rect)))
        return 0;
    const INT32 *dx = (const INT32 *)a[7];
    const GFX_FONT_FACE *face = dc_font_face(dc);
    UINT64 attr = dc_attr(a[0]);
    UINT32 align = attr ? *(const UINT32 *)(attr + DCATTR_TEXT_ALIGN) : 0;
    UINT32 stride = flags & 0x2000 ? 2 : 1; /* ETO_PDY */
    if (dx && count && !MmProbeForRead(a[7], (SIZE_T)count * stride * sizeof(*dx)))
        return 0;

    /* Use the complete advance for horizontal alignment, and convert the
     * baseline or bottom anchor to the rasterizer's top-of-line coordinate. */
    INT64 width = 0, advance_y = 0;
    if ((align & 7) || (opaque && !rect)) {
        for (INT32 i = 0; i < count; ++i) {
            width += dx ? dx[i * stride] : (INT32)GfxUiCharWidthForFace(face, text[i]);
            if (dx && stride == 2) advance_y += dx[i * stride + 1];
        }
    }
    if (align & 1) {
        x = dc->CurX;
        y = dc->CurY;
    }
    INT64 start_x = x, start_y = y;
    UINT32 horizontal = align & 6;
    if (horizontal) {
        UINT32 divisor = horizontal == 6 ? 2 : 1;
        start_x -= width / divisor;
        start_y -= advance_y / divisor;
    }
    if ((align & 1) && horizontal != 6) {
        INT64 end_x = horizontal == 2 ? start_x : start_x + width;
        INT64 end_y = horizontal == 2 ? start_y : start_y + advance_y;
        if (end_x >= -2147483648LL && end_x <= 2147483647LL &&
            end_y >= -2147483648LL && end_y <= 2147483647LL)
            dc_set_current_position(a[0], dc, (INT32)end_x, (INT32)end_y);
    }
    if ((align & 24) == 24)
        start_y -= face->Ascent;
    else if (align & 8)
        start_y -= face->LineHeight;

    if (opaque && rect) {
        INT64 w = (INT64)rect->Right - rect->Left;
        INT64 h = (INT64)rect->Bottom - rect->Top;
        if (w > 0 && h > 0 && w <= 2147483647LL && h <= 2147483647LL)
            dc_fill(dc, rect->Left, rect->Top, (INT32)w, (INT32)h, bg);
    } else if (opaque && width > 0 && width <= 2147483647LL &&
        start_x >= -2147483648LL && start_x <= 2147483647LL &&
        start_y >= -2147483648LL && start_y <= 2147483647LL)
        dc_fill(dc, (INT32)start_x, (INT32)start_y, (INT32)width, face->LineHeight, bg);

    for (INT32 i = 0; i < count; ++i) {
        if (start_x >= -2147483648LL && start_x <= 2147483647LL &&
            start_y >= -2147483648LL && start_y <= 2147483647LL)
            dc_glyph(dc, (INT32)start_x, (INT32)start_y, text[i], fg, bg, opaque && !rect);
        if (dx) {
            start_x += dx[i * stride];
            if (stride == 2) start_y += dx[i * stride + 1];
        } else {
            start_x += GfxUiCharWidthForFace(face, text[i]);
        }
    }
    dc_present(dc);
    return 1;
}

/* BOOL NtGdiGetTextMetricsW(HDC, TMW_INTERNAL *out, ULONG size)
 *
 * The UI face is a 12 pixel em (9pt) face: GDI reported the same numbers for
 * Segoe UI at this size, so layout that asks for the metrics gets the truth
 * instead of a placeholder. */
UINT64 NtGdiGetTextMetricsW(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc)
        return 0;
    UINT8 *out = (UINT8 *)a[1];
    UINT32 size = (UINT32)a[2];
    if (size > 0x100)
        size = 0x100;
    if (!out || size < 0x3C || !MmProbeForWrite((UINT64)out, size))
        return 0;
    memset(out, 0, size);

    const GFX_FONT_FACE *face = dc_font_face(dc);
    W32K_OBJECT *font = dc->SelectedFont ?
        gdi_object(dc->SelectedFont, GDI_TYPE_FONT) : NULL;
    INT32 ascent = face->Ascent, descent = face->Descent;
    INT32 *metrics = (INT32 *)out;
    metrics[0] = face->LineHeight;     /* tmHeight            */
    metrics[1] = ascent;               /* tmAscent            */
    metrics[2] = descent;              /* tmDescent           */
    metrics[3] = 0;                    /* tmInternalLeading   */
    metrics[4] = 0;                    /* tmExternalLeading   */
    metrics[5] = GfxUiCharWidthForFace(face, 'x'); /* tmAveCharWidth */
    metrics[6] = GfxUiCharWidthForFace(face, 'W'); /* tmMaxCharWidth */
    metrics[7] = font ? font->u.Font.Weight : 400;
    metrics[8] = 0;                    /* tmOverhang          */
    metrics[9] = 96;                   /* tmDigitizedAspectX  */
    metrics[10] = 96;                  /* tmDigitizedAspectY  */
    *(UINT16 *)(out + 0x2C) = 32;      /* tmFirstChar         */
    *(UINT16 *)(out + 0x2E) = 126;     /* tmLastChar          */
    *(UINT16 *)(out + 0x30) = '?';     /* tmDefaultChar       */
    *(UINT16 *)(out + 0x32) = ' ';     /* tmBreakChar         */
    /* Variable pitch (TMPF_FIXED_PITCH in Windows means "not fixed"), Swiss
     * family: what the atlas actually is. */
    out[0x37] = 0x21;                  /* tmPitchAndFamily    */
    out[0x38] = 0x01;                  /* tmCharSet: DEFAULT  */
    if (font) {
        out[0x34] = font->u.Font.Italic;
        out[0x35] = font->u.Font.Underline;
        out[0x36] = font->u.Font.StrikeOut;
        out[0x38] = font->u.Font.CharSet;
    }
    return 1;
}

static void gdi_text_size(const W32K_DC *dc, const UINT16 *text, INT32 count, INT32 *width,
                          INT32 *height)
{
    const GFX_FONT_FACE *face = dc_font_face(dc);
    *width = (INT32)GfxUiTextWidthCountForFace(face, text,
                                               (UINT32)(count < 0 ? 0 : count));
    *height = face->LineHeight;
}

/* BOOL NtGdiGetTextExtent(HDC, const WCHAR *, int count, SIZE *out, UINT) */
UINT64 NtGdiGetTextExtent(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc)
        return 0;
    const UINT16 *text = (const UINT16 *)a[1];
    INT32 count = (INT32)a[2];
    INT32 *out = (INT32 *)a[3];
    if (!out || !MmProbeForWrite((UINT64)out, 8))
        return 0;
    if (count < 0 || count > 4096)
        return 0;
    if (count && (!text || !MmProbeForRead((UINT64)text,
                                           (SIZE_T)count * sizeof(UINT16))))
        return 0;
    gdi_text_size(dc, text, count, &out[0], &out[1]);
    return 1;
}

/* BOOL NtGdiGetTextExtentExW(HDC, const WCHAR *, ULONG count, ULONG maxExtent,
 *                           ULONG *fit, ULONG *dx, SIZE *size, FLONG) */
UINT64 NtGdiGetTextExtentExW(UINT64 *a)
{
    W32K_DC *dc = dc_from_handle(a[0]);
    if (!dc)
        return 0;
    const UINT16 *text = (const UINT16 *)a[1];
    UINT32 count = (UINT32)a[2];
    if (count > 4096)
        return 0;
    if (count && (!text || !MmProbeForRead((UINT64)text,
                                           (SIZE_T)count * sizeof(UINT16))))
        return 0;
    UINT32 max_extent = (UINT32)a[3];
    UINT32 *fit = (UINT32 *)a[4];
    UINT32 *dx = (UINT32 *)a[5];
    INT32 *size = (INT32 *)a[6];

    const GFX_FONT_FACE *face = dc_font_face(dc);
    UINT32 partial = 0;
    UINT32 fitting = GfxUiTextFitCountForFace(face, text, count,
                                               max_extent, &partial);
    if (dx && MmProbeForWrite((UINT64)dx, (SIZE_T)count * sizeof(UINT32))) {
        UINT32 pen = 0;
        for (UINT32 i = 0; i < count; i++) {
            pen += GfxUiCharWidthForFace(face, text[i]);
            dx[i] = pen;
        }
    }
    if (fit && MmProbeForWrite((UINT64)fit, sizeof(UINT32)))
        *fit = fitting;
    if (size && MmProbeForWrite((UINT64)size, 8))
        gdi_text_size(dc, text, (INT32)count, &size[0], &size[1]);
    return 1;
}
