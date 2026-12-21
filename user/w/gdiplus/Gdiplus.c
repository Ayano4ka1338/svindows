#include <Gdi32.h>

typedef unsigned long long ULONG_PTR;
typedef unsigned long long SIZE_T;
typedef int GpStatus;
typedef struct { DWORD data1; WORD data2, data3; BYTE data4[8]; } GP_GUID;
typedef struct { ULONG Version; void *DebugEventCallback; BOOL SuppressBackgroundThread;
                 BOOL SuppressExternalCodecs; } GdiplusStartupInput;
typedef struct {
    int type;
    HBITMAP bitmap;
    int width, height, owns_bitmap;
    void *lock;
    const GP_GUID *file_format;
    BOOL alpha;
    float dpi_x,dpi_y;
    struct GP_TAG *tags;
} GP_IMAGE;
typedef struct GP_TAG { struct GP_TAG *next; UINT id,size; unsigned short type; BYTE data[]; } GP_TAG;
typedef struct { float m11, m12, m21, m22, dx, dy; } GP_MATRIX;
typedef struct { int x, y, width, height; } GP_RECT_I;
typedef struct {
    GP_MATRIX transform;
    int smoothing, interpolation, pixel_offset, compositing, quality, text_hint;
    UINT text_contrast;
} GP_DRAW_STATE;
typedef struct GP_SAVED_STATE GP_SAVED_STATE;
struct GP_SAVED_STATE {
    GP_SAVED_STATE *next;
    GP_DRAW_STATE state;
    UINT id;
    int dc_level;
};
typedef struct {
    HDC hdc;
    BOOL owns_dc, borrowed_dc;
    BOOL alpha_target;
    GP_DRAW_STATE state;
    GP_SAVED_STATE *saved;
    UINT next_state;
} GP_GRAPHICS;
typedef struct { HPEN pen; COLORREF color; int width,start_cap,end_cap,join; } GP_PEN;
typedef struct { HBRUSH brush; COLORREF color; HANDLE texture; int wrap; GP_MATRIX matrix; } GP_BRUSH;
typedef struct { LONG bmType, bmWidth, bmHeight; LONG bmWidthBytes;
                 WORD bmPlanes, bmBitsPixel; void *bmBits; } SV_BITMAP;

int _fltused = 0;

__declspec(dllimport) void *GlobalAlloc(unsigned int flags, SIZE_T bytes);
__declspec(dllimport) void *GlobalFree(void *memory);
__declspec(dllimport) int GetObjectW(HGDIOBJ object, int bytes, void *out);
__declspec(dllimport) double sin(double angle);
__declspec(dllimport) double cos(double angle);
__declspec(dllimport) int SaveDC(HDC);
__declspec(dllimport) BOOL RestoreDC(HDC, int);
__declspec(dllimport) COLORREF GetPixel(HDC, int, int);

__declspec(dllimport) HANDLE GetModuleHandleA(const char*);
__declspec(dllimport) void *GetProcAddress(HANDLE,const char*);
static void gp_trace(const char *text) {
    static int count;if(count++>=128)return;
    long (*print)(const char*)=(long(*)(const char*))GetProcAddress(GetModuleHandleA("ntdll.dll"),"NtDisplayString");
    if(print)print(text);
}

#define GP_OK 0
#define GP_GENERIC_ERROR 1
#define GP_INVALID_PARAMETER 2
#define GP_OUT_OF_MEMORY 3
#define GP_NOT_IMPLEMENTED 6
#define GP_OBJECT_BUSY 4
#define GMEM_ZEROINIT 0x0040
#define GP_IMAGE_BITMAP 1
#define GP_PS_SOLID 0

static void *gp_alloc(SIZE_T bytes)
{
    return GlobalAlloc(GMEM_ZEROINIT, bytes);
}

static COLORREF gp_color(unsigned int argb)
{
    return ((argb >> 16) & 0xff) | (argb & 0x00ff00) |
           ((argb & 0xff) << 16);
}

static GP_IMAGE *gp_image(HANDLE image)
{
    GP_IMAGE *p = (GP_IMAGE *)image;
    return p && p->type == GP_IMAGE_BITMAP ? p : 0;
}

static GP_GRAPHICS *gp_graphics(HANDLE graphics)
{
    GP_GRAPHICS *p = (GP_GRAPHICS *)graphics;
    return p && p->hdc ? p : 0;
}

static const GP_MATRIX gp_identity = {1, 0, 0, 1, 0, 0};
static const GP_GUID gp_memory_bitmap_format = {
    0x7462dc86, 0x6180, 0x4c7e, {0x8e, 0x3f, 0xee, 0x73, 0x33, 0xa7, 0xa4, 0x83}
};

static void gp_initialize_graphics(GP_GRAPHICS *graphics)
{
    graphics->state.transform = gp_identity;
    graphics->state.smoothing = 3; /* SmoothingModeNone */
    graphics->state.interpolation = 3; /* InterpolationModeBilinear */
    graphics->state.text_contrast = 4;
}

__declspec(dllexport) GpStatus GdiplusStartup(ULONG_PTR *token,
        const GdiplusStartupInput *input, void *output)
{
    (void)input; (void)output;
    if (token) *token = 1;
    return GP_OK;
}

__declspec(dllexport) void GdiplusShutdown(ULONG_PTR token) { (void)token; }

__declspec(dllexport) void *GdipAlloc(SIZE_T bytes) { return gp_alloc(bytes); }
__declspec(dllexport) void GdipFree(void *memory) { if (memory) (void)GlobalFree(memory); }

__declspec(dllexport) GpStatus GdipCreateFromHDC(HDC hdc, HANDLE *out)
{
    if (!hdc || !out) return GP_INVALID_PARAMETER;
    GP_GRAPHICS *g = (GP_GRAPHICS *)gp_alloc(sizeof(*g));
    if (!g) return GP_OUT_OF_MEMORY;
    g->hdc = hdc;
    g->owns_dc = 0;
    gp_initialize_graphics(g);
    *out = g;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetImageGraphicsContext(HANDLE image,
                                                           HANDLE *out)
{
    GP_IMAGE *im = gp_image(image);
    if (!im || !out) return GP_INVALID_PARAMETER;
    HDC dc = CreateCompatibleDC(0);
    if (!dc) return GP_OUT_OF_MEMORY;
    (void)SelectObject(dc, im->bitmap);
    GP_GRAPHICS *g = (GP_GRAPHICS *)gp_alloc(sizeof(*g));
    if (!g) { (void)DeleteDC(dc); return GP_OUT_OF_MEMORY; }
    g->hdc = dc;
    g->owns_dc = 1;
    g->alpha_target = im->alpha;
    gp_initialize_graphics(g);
    *out = g;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipDeleteGraphics(HANDLE graphics)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g) return GP_INVALID_PARAMETER;
    if (g->borrowed_dc) return GP_OBJECT_BUSY;
    while (g->saved) {
        GP_SAVED_STATE *saved = g->saved;
        g->saved = saved->next;
        (void)RestoreDC(g->hdc, saved->dc_level);
        (void)GlobalFree(saved);
    }
    if (g->owns_dc) (void)DeleteDC(g->hdc);
    (void)GlobalFree(g);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipSetPageUnit(HANDLE graphics, int unit)
{ return gp_graphics(graphics) ? GP_OK : GP_INVALID_PARAMETER; }
__declspec(dllexport) GpStatus GdipSetSmoothingMode(HANDLE graphics, int mode)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || mode < 0 || mode > 6) return GP_INVALID_PARAMETER;
    g->state.smoothing = mode;
    return GP_OK;
}
__declspec(dllexport) GpStatus GdipSetInterpolationMode(HANDLE graphics, int mode)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || mode < 0 || mode > 7) return GP_INVALID_PARAMETER;
    g->state.interpolation = mode;
    return GP_OK;
}

typedef struct {
    SV_BITMAP bitmap;
    DWORD header_size;
    LONG width, signed_height;
    WORD planes, bits;
    DWORD rest[6], masks[3];
    HANDLE section;
    DWORD offset;
} GP_DIB_SECTION;

static BOOL gp_get_dib32(const GP_IMAGE *image, GP_DIB_SECTION *dib)
{
    return GetObjectW(image->bitmap, sizeof(*dib), dib) == sizeof(*dib) &&
           dib->bits == 32 && dib->bitmap.bmBits && !dib->rest[0];
}

static DWORD *gp_dib32_row(const GP_DIB_SECTION *dib, int y)
{
    if (dib->signed_height > 0) y = dib->signed_height - 1 - y;
    return (DWORD *)((BYTE *)dib->bitmap.bmBits + (SIZE_T)y * dib->bitmap.bmWidthBytes);
}

static HBITMAP gp_create_dib(int width, int height, void **pixels);

__declspec(dllexport) GpStatus GdipCreateBitmapFromScan0(int width, int height,
        int stride, int pixel_format, const void *scan0, HANDLE *out)
{
    if (!out) return GP_INVALID_PARAMETER;
    *out = NULL;
    if (width <= 0 || height <= 0) return GP_INVALID_PARAMETER;

    const int rgb24 = 0x00021808, rgb32 = 0x00022009;
    const int argb32 = 0x0026200a, pargb32 = 0x000e200b;
    BOOL alpha = pixel_format == argb32 || pixel_format == pargb32;
    int bytes_per_pixel = pixel_format == rgb24 ? 3 : 4;
    if (scan0) {
        if (pixel_format != rgb24 && pixel_format != rgb32 && !alpha)
            return GP_NOT_IMPLEMENTED;
        /* As in Wine, stride is signed and scan0 points to the first row. */
        long long pitch = stride < 0 ? -(long long)stride : stride;
        if (stride % 4 || pitch < (long long)width * bytes_per_pixel)
            return GP_INVALID_PARAMETER;
    }

    void *bits = NULL;
    HBITMAP bitmap = scan0 || alpha ? gp_create_dib(width, height, &bits)
                                    : CreateCompatibleBitmap(NULL, width, height);
    if (!bitmap) return GP_OUT_OF_MEMORY;

    if (scan0) {
        DWORD *destination = bits;
        for (int y = 0; y < height; ++y) {
            const BYTE *source = (const BYTE *)scan0 + (long long)y * stride;
            for (int x = 0; x < width; ++x, source += bytes_per_pixel) {
                unsigned opacity = alpha ? source[3] : 255;
                DWORD pixel = opacity << 24;
                for (unsigned channel = 0; channel < 3; ++channel) {
                    unsigned value = source[channel];
                    if (pixel_format == pargb32) {
                        value = opacity ? (value * 255 + opacity / 2) / opacity : 0;
                        if (value > 255) value = 255;
                    }
                    pixel |= value << (channel * 8);
                }
                *destination++ = pixel;
            }
        }
    }

    GP_IMAGE *im = gp_alloc(sizeof(*im));
    if (!im) {
        DeleteObject(bitmap);
        return GP_OUT_OF_MEMORY;
    }
    *im = (GP_IMAGE){.type = GP_IMAGE_BITMAP, .bitmap = bitmap,
                    .width = width, .height = height, .owns_bitmap = 1,
                    .alpha = alpha};
    *out = im;
    return GP_OK;
}

static GP_IMAGE *gp_copy_image(const GP_IMAGE *source, int x, int y,
                               int width, int height);

__declspec(dllexport) GpStatus GdipCreateBitmapFromHBITMAP(HBITMAP bitmap,
        HANDLE palette, HANDLE *out)
{
    (void)palette;
    if (!out) return GP_INVALID_PARAMETER;
    *out = NULL;
    SV_BITMAP info;
    if (GetObjectW(bitmap, sizeof(info), &info) != sizeof(info))
        return GP_INVALID_PARAMETER;

    /* Wine imports HBITMAP pixels as RGB into storage owned by GDI+. */
    GP_IMAGE source = {.type = GP_IMAGE_BITMAP, .bitmap = bitmap,
                       .width = info.bmWidth, .height = info.bmHeight};
    *out = gp_copy_image(&source, 0, 0, source.width, source.height);
    return *out ? GP_OK : GP_OUT_OF_MEMORY;
}

static GP_IMAGE *gp_copy_image(const GP_IMAGE *source, int x, int y,
                               int width, int height)
{
    if (!source || width <= 0 || height <= 0) return 0;
    HBITMAP bitmap = CreateCompatibleBitmap(0, width, height);
    HDC src = CreateCompatibleDC(0), dst = CreateCompatibleDC(0);
    if (!bitmap || !src || !dst) {
        if (bitmap) (void)DeleteObject(bitmap);
        if (src) (void)DeleteDC(src);
        if (dst) (void)DeleteDC(dst);
        return 0;
    }
    (void)SelectObject(src, source->bitmap);
    (void)SelectObject(dst, bitmap);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    int copy_width = width;
    int copy_height = height;
    if (x + copy_width > source->width) copy_width = source->width - x;
    if (y + copy_height > source->height) copy_height = source->height - y;
    BOOL copied = copy_width <= 0 || copy_height <= 0 ||
                  BitBlt(dst, 0, 0, copy_width, copy_height, src, x, y, SRCCOPY);
    DeleteDC(src);
    DeleteDC(dst);
    if (!copied) {
        DeleteObject(bitmap);
        return NULL;
    }
    GP_IMAGE *copy = (GP_IMAGE *)gp_alloc(sizeof(*copy));
    if (!copy) { (void)DeleteObject(bitmap); return 0; }
    copy->type = GP_IMAGE_BITMAP; copy->bitmap = bitmap;
    copy->width = width; copy->height = height; copy->owns_bitmap = 1;
    copy->file_format = source->file_format;
    copy->alpha = source->alpha;
    return copy;
}

static HBITMAP gp_create_dib(int width, int height, void **pixels)
{
    const struct {
        DWORD size;
        LONG width, height;
        WORD planes, bits;
        DWORD rest[6];
    } info = {40, width, -height, 1, 32, {0}};
    return CreateDIBSection(NULL, &info, 0, pixels, NULL, 0);
}

__declspec(dllexport) GpStatus GdipCloneImage(HANDLE image, HANDLE *out)
{
    GP_IMAGE *im = gp_image(image);
    if (!im || !out) return GP_INVALID_PARAMETER;
    GP_IMAGE *copy = gp_copy_image(im, 0, 0, im->width, im->height);
    if (!copy) return GP_OUT_OF_MEMORY;
    *out = copy;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipCloneBitmapAreaI(int x, int y,
        int width, int height, int pixel_format, HANDLE image, HANDLE *out)
{
    (void)pixel_format;
    GP_IMAGE *im = gp_image(image);
    if (!im || !out) {gp_trace(!im?"[gp] clone source invalid":"[gp] clone output invalid");return GP_INVALID_PARAMETER;}
    GP_IMAGE *copy = gp_copy_image(im, x, y, width, height);
    if (!copy) {gp_trace("[gp] clone allocation failed");return GP_OUT_OF_MEMORY;}
    gp_trace("[gp] clone ready");
    *out = copy;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipCreateHBITMAPFromBitmap(HANDLE image,
        HBITMAP *out, unsigned int background)
{
    GP_IMAGE *im = gp_image(image);
    if (!im || !out) return GP_INVALID_PARAMETER;
    *out = NULL;
    void *bits;
    const struct {
        DWORD size;
        LONG width, height;
        WORD planes, bits;
        DWORD rest[6];
    } info = {40, im->width, im->height, 1, 32, {0}};
    HBITMAP bitmap = CreateDIBSection(NULL, &info, 0, &bits, NULL, 0);
    HDC src = bitmap ? CreateCompatibleDC(NULL) : NULL;
    HDC dst = src ? CreateCompatibleDC(NULL) : NULL;
    BOOL copied = FALSE;
    if (dst) {
        SelectObject(src, im->bitmap);
        SelectObject(dst, bitmap);
        copied = BitBlt(dst, 0, 0, im->width, im->height, src, 0, 0, SRCCOPY);
        if (copied) {
            DWORD *pixels = bits;
            SIZE_T count = (SIZE_T)im->width * im->height;
            for (SIZE_T i = 0; i < count; ++i) {
                DWORD rgb = pixels[i];
                UINT alpha = im->alpha ? rgb >> 24 : 255;
                DWORD result = alpha << 24;
                for (UINT shift = 0; shift < 24; shift += 8) {
                    UINT foreground = (rgb >> shift) & 255;
                    UINT behind = (background >> shift) & 255;
                    unsigned channel = (foreground * alpha + 127) / 255;
                    channel += (behind * (255 - alpha) + 127) / 255;
                    result |= channel << shift;
                }
                pixels[i] = result;
            }
        }
    }
    if (dst) DeleteDC(dst);
    if (src) DeleteDC(src);
    if (!copied) {
        if (bitmap) DeleteObject(bitmap);
        return dst ? GP_GENERIC_ERROR : GP_OUT_OF_MEMORY;
    }
    *out = bitmap;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipDisposeImage(HANDLE image)
{
    GP_IMAGE *im = gp_image(image);
    if (!im) return GP_INVALID_PARAMETER;
    if (im->lock) return GP_OBJECT_BUSY;
    while(im->tags){
        GP_TAG *tag=im->tags;
        im->tags=tag->next;
        GlobalFree(tag);
    }
    if (im->owns_bitmap) (void)DeleteObject(im->bitmap);
    (void)GlobalFree(im);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipCreatePen1(unsigned int color, float width,
        int unit, HANDLE *out)
{
    (void)unit;
    if (!out || !(width >= 0.0f && width < 2147483648.0f))
        return GP_INVALID_PARAMETER;
    GP_PEN *pen = (GP_PEN *)gp_alloc(sizeof(*pen));
    if (!pen) return GP_OUT_OF_MEMORY;
    pen->color = gp_color(color);
    pen->width = (int)width;
    pen->pen = CreatePen(GP_PS_SOLID, pen->width, pen->color);
    if (!pen->pen) { (void)GlobalFree(pen); return GP_OUT_OF_MEMORY; }
    *out = pen;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipDeletePen(HANDLE pen)
{
    GP_PEN *p = (GP_PEN *)pen;
    if (!p) return GP_INVALID_PARAMETER;
    if (p->pen) (void)DeleteObject(p->pen);
    (void)GlobalFree(p);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipCreateSolidFill(unsigned int color,
        HANDLE *out)
{
    if (!out) return GP_INVALID_PARAMETER;
    GP_BRUSH *brush = (GP_BRUSH *)gp_alloc(sizeof(*brush));
    if (!brush) return GP_OUT_OF_MEMORY;
    brush->color = gp_color(color);
    brush->brush = CreateSolidBrush(brush->color);
    if (!brush->brush) { (void)GlobalFree(brush); return GP_OUT_OF_MEMORY; }
    *out = brush;
    return GP_OK;
}

static GpStatus gp_update_pen(GP_PEN *pen, int width, COLORREF color)
{
    if (pen->width == width && pen->color == color) return GP_OK;
    HPEN replacement = CreatePen(GP_PS_SOLID, width, color);
    if (!replacement) return GP_OUT_OF_MEMORY;
    if (!DeleteObject(pen->pen)) {
        DeleteObject(replacement);
        return GP_OBJECT_BUSY;
    }
    pen->pen = replacement;
    pen->width = width;
    pen->color = color;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipSetPenWidth(HANDLE handle, float width)
{
    GP_PEN *pen = (GP_PEN *)handle;
    if (!pen || !(width >= 0.0f && width < 2147483648.0f))
        return GP_INVALID_PARAMETER;
    return gp_update_pen(pen, (int)width, pen->color);
}

__declspec(dllexport) GpStatus GdipSetPenBrushFill(HANDLE pen_handle, HANDLE brush_handle)
{
    GP_PEN *pen = (GP_PEN *)pen_handle;
    const GP_BRUSH *brush = (const GP_BRUSH *)brush_handle;
    if (!pen || !brush) return GP_INVALID_PARAMETER;
    return gp_update_pen(pen, pen->width, brush->color);
}

__declspec(dllexport) GpStatus GdipSetSolidFillColor(HANDLE handle, unsigned int argb)
{
    GP_BRUSH *brush = (GP_BRUSH *)handle;
    if (!brush) return GP_INVALID_PARAMETER;
    COLORREF color = gp_color(argb);
    if (brush->color == color) return GP_OK;
    HBRUSH replacement = CreateSolidBrush(color);
    if (!replacement) return GP_OUT_OF_MEMORY;
    if (!DeleteObject(brush->brush)) {
        DeleteObject(replacement);
        return GP_OBJECT_BUSY;
    }
    brush->brush = replacement;
    brush->color = color;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipDeleteBrush(HANDLE brush)
{
    GP_BRUSH *b = (GP_BRUSH *)brush;
    if (!b) return GP_INVALID_PARAMETER;
    if (b->brush) (void)DeleteObject(b->brush);
    if(b->texture) GdipDisposeImage(b->texture);
    (void)GlobalFree(b);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipFillRectangleI(HANDLE graphics,
        HANDLE brush, int x, int y, int width, int height)
{
    GP_GRAPHICS *g = gp_graphics(graphics); GP_BRUSH *b = (GP_BRUSH *)brush;
    if (!g || !b || !b->brush) return GP_INVALID_PARAMETER;
    HGDIOBJ old = SelectObject(g->hdc, b->brush);
    if (width < 0 || height < 0) {
        if (old) (void)SelectObject(g->hdc, old);
        return GP_INVALID_PARAMETER;
    }
    (void)PatBlt(g->hdc, x, y, width, height, 0x00F00021);
    if (old) (void)SelectObject(g->hdc, old);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGraphicsClear(HANDLE graphics, unsigned int argb)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g) return GP_INVALID_PARAMETER;
    RECT bounds;
    if (!GetClipBox(g->hdc, &bounds)) return GP_GENERIC_ERROR;
    if (bounds.left >= bounds.right || bounds.top >= bounds.bottom) return GP_OK;
    HBRUSH brush = CreateSolidBrush(gp_color(argb));
    if (!brush) return GP_OUT_OF_MEMORY;
    HGDIOBJ previous = SelectObject(g->hdc, brush);
    BOOL filled = PatBlt(g->hdc, bounds.left, bounds.top,
                        bounds.right - bounds.left, bounds.bottom - bounds.top,
                        PATCOPY);
    if (previous) SelectObject(g->hdc, previous);
    DeleteObject(brush);
    return filled ? GP_OK : GP_GENERIC_ERROR;
}

__declspec(dllexport) GpStatus GdipDrawRectangleI(HANDLE graphics, HANDLE pen,
        int x, int y, int width, int height)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    GP_PEN *p = (GP_PEN *)pen;
    if (!g || !p || !p->pen || width < 0 || height < 0 ||
        x > 2147483647 - width || y > 2147483647 - height)
        return GP_INVALID_PARAMETER;
    HGDIOBJ previous_pen = SelectObject(g->hdc, p->pen);
    HGDIOBJ previous_brush = SelectObject(g->hdc, GetStockObject(NULL_BRUSH));
    BOOL drawn = Rectangle(g->hdc, x, y, x + width, y + height);
    if (previous_brush) SelectObject(g->hdc, previous_brush);
    if (previous_pen) SelectObject(g->hdc, previous_pen);
    return drawn ? GP_OK : GP_GENERIC_ERROR;
}

__declspec(dllexport) GpStatus GdipDrawLineI(HANDLE graphics, HANDLE pen,
        int x1, int y1, int x2, int y2)
{
    GP_GRAPHICS *g = gp_graphics(graphics); GP_PEN *p = (GP_PEN *)pen;
    if (!g || !p || !p->pen) return GP_INVALID_PARAMETER;
    HGDIOBJ old = SelectObject(g->hdc, p->pen);
    (void)MoveToEx(g->hdc, x1, y1, 0); (void)LineTo(g->hdc, x2, y2);
    if (old) (void)SelectObject(g->hdc, old);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipDrawArcI(HANDLE graphics, HANDLE pen,
        int x, int y, int width, int height, float start, float sweep)
{
    GP_GRAPHICS *g = gp_graphics(graphics); GP_PEN *p = (GP_PEN *)pen;
    if (!g || !p || !p->pen || width <= 0 || height <= 0)
        return GP_INVALID_PARAMETER;
    if (sweep == 0.0f) return GP_OK;
    HGDIOBJ old = SelectObject(g->hdc, p->pen);
    /* GDI+ angles are measured clockwise from the positive x axis. Sample
     * the ellipse densely enough to keep the rasterized arc smooth at UI
     * sizes while bounding work for unusually large sweeps. */
    double radians = 3.14159265358979323846 / 180.0;
    int steps = (int)(sweep < 0.0f ? -sweep / 5.0f : sweep / 5.0f) + 1;
    if (steps > 720) steps = 720;
    double cx = x + width / 2.0, cy = y + height / 2.0;
    double rx = width / 2.0, ry = height / 2.0;
    double angle = (double)start * radians;
    int px = (int)(cx + cos(angle) * rx + 0.5);
    int py = (int)(cy + sin(angle) * ry + 0.5);
    (void)MoveToEx(g->hdc, px, py, 0);
    for (int i = 1; i <= steps; ++i) {
        angle = ((double)start + (double)sweep * i / steps) * radians;
        px = (int)(cx + cos(angle) * rx + 0.5);
        py = (int)(cy + sin(angle) * ry + 0.5);
        (void)LineTo(g->hdc, px, py);
    }
    if (old) (void)SelectObject(g->hdc, old);
    return GP_OK;
}

#define GP_DRAW_MODE(Name, field, limit) \
__declspec(dllexport) GpStatus GdipSet##Name(HANDLE graphics, int value) \
{ \
    GP_GRAPHICS *g = gp_graphics(graphics); \
    if (!g || value < 0 || value > limit) return GP_INVALID_PARAMETER; \
    g->state.field = value; \
    return GP_OK; \
}

#define GP_DRAW_GET(Name, field) \
__declspec(dllexport) GpStatus GdipGet##Name(HANDLE graphics, int *value) \
{ \
    GP_GRAPHICS *g = gp_graphics(graphics); \
    if (!g || !value) return GP_INVALID_PARAMETER; \
    *value = g->state.field; \
    return GP_OK; \
}

GP_DRAW_MODE(PixelOffsetMode, pixel_offset, 4)
GP_DRAW_MODE(CompositingMode, compositing, 1)
GP_DRAW_MODE(CompositingQuality, quality, 4)
GP_DRAW_MODE(TextRenderingHint, text_hint, 5)
GP_DRAW_MODE(TextContrast, text_contrast, 12)

GP_DRAW_GET(PixelOffsetMode, pixel_offset)
GP_DRAW_GET(CompositingMode, compositing)
GP_DRAW_GET(CompositingQuality, quality)
GP_DRAW_GET(TextRenderingHint, text_hint)
GP_DRAW_GET(TextContrast, text_contrast)
GP_DRAW_GET(SmoothingMode, smoothing)
GP_DRAW_GET(InterpolationMode, interpolation)

__declspec(dllexport) GpStatus GdipSaveGraphics(HANDLE graphics, UINT *state)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !state) return GP_INVALID_PARAMETER;
    if (g->borrowed_dc) return GP_OBJECT_BUSY;
    GP_SAVED_STATE *saved = gp_alloc(sizeof(*saved));
    if (!saved) return GP_OUT_OF_MEMORY;
    saved->dc_level = SaveDC(g->hdc);
    if (!saved->dc_level) {
        GlobalFree(saved);
        return GP_OUT_OF_MEMORY;
    }
    if (!++g->next_state) ++g->next_state;
    saved->id = g->next_state;
    saved->state = g->state;
    saved->next = g->saved;
    g->saved = saved;
    *state = saved->id;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipRestoreGraphics(HANDLE graphics, UINT state)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !state) return GP_INVALID_PARAMETER;
    if (g->borrowed_dc) return GP_OBJECT_BUSY;
    GP_SAVED_STATE *record = g->saved;
    while (record && record->id != state) record = record->next;
    if (!record || !RestoreDC(g->hdc, record->dc_level)) return GP_INVALID_PARAMETER;
    GP_SAVED_STATE *remainder = record->next;
    g->state = record->state;
    while (g->saved != remainder) {
        record = g->saved;
        g->saved = record->next;
        GlobalFree(record);
    }
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetDC(HANDLE graphics, HDC *dc)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !dc) return GP_INVALID_PARAMETER;
    if (g->borrowed_dc) return GP_OBJECT_BUSY;
    g->borrowed_dc = TRUE;
    *dc = g->hdc;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipReleaseDC(HANDLE graphics, HDC dc)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !g->borrowed_dc || dc != g->hdc) return GP_INVALID_PARAMETER;
    g->borrowed_dc = FALSE;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipCreateMatrix2(float m11, float m12,
                                               float m21, float m22,
                                               float dx, float dy, GP_MATRIX **out)
{
    if (!out) return GP_INVALID_PARAMETER;
    *out = gp_alloc(sizeof(**out));
    if (!*out) return GP_OUT_OF_MEMORY;
    **out = (GP_MATRIX){m11, m12, m21, m22, dx, dy};
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipCreateMatrix(GP_MATRIX **out)
{
    return GdipCreateMatrix2(1, 0, 0, 1, 0, 0, out);
}

__declspec(dllexport) GpStatus GdipDeleteMatrix(GP_MATRIX *matrix)
{
    if (!matrix) return GP_INVALID_PARAMETER;
    GlobalFree(matrix);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetWorldTransform(HANDLE graphics, GP_MATRIX *out)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !out) return GP_INVALID_PARAMETER;
    *out = g->state.transform;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipSetWorldTransform(HANDLE graphics, const GP_MATRIX *matrix)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !matrix) return GP_INVALID_PARAMETER;
    g->state.transform = *matrix;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipResetWorldTransform(HANDLE graphics)
{
    return GdipSetWorldTransform(graphics, &gp_identity);
}

__declspec(dllexport) GpStatus GdipGetImageWidth(HANDLE image, UINT *width)
{
    GP_IMAGE *im = gp_image(image);
    if (!im || !width) return GP_INVALID_PARAMETER;
    *width = im->width;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetImageHeight(HANDLE image, UINT *height)
{
    GP_IMAGE *im = gp_image(image);
    if (!im || !height) return GP_INVALID_PARAMETER;
    *height = im->height;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetImagePixelFormat(HANDLE image, int *format)
{
    GP_IMAGE *im = gp_image(image);
    if (!im || !format) return GP_INVALID_PARAMETER;
    *format = im->alpha ? 0x0026200a : 0x00022009; /* 32bpp ARGB or RGB */
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipBitmapGetPixel(HANDLE image, int x, int y, UINT *argb)
{
    GP_IMAGE *im = gp_image(image);
    if (!im || !argb || x < 0 || y < 0 || x >= im->width || y >= im->height)
        return GP_INVALID_PARAMETER;
    GP_DIB_SECTION dib;
    if (gp_get_dib32(im, &dib)) {
        DWORD pixel = gp_dib32_row(&dib, y)[x];
        *argb = im->alpha ? pixel : pixel | 0xff000000u;
        return GP_OK;
    }
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return GP_OUT_OF_MEMORY;
    SelectObject(dc, im->bitmap);
    COLORREF color = GetPixel(dc, x, y);
    DeleteDC(dc);
    if (color == CLR_INVALID) return GP_INVALID_PARAMETER;
    *argb = 0xff000000u | gp_color(color);
    return GP_OK;
}

__declspec(dllimport) HANDLE LoadLibraryA(const char *);
__declspec(dllimport) HANDLE CreateFileW(const WCHAR *, DWORD, DWORD, void *,
                                         DWORD, DWORD, HANDLE);
__declspec(dllimport) DWORD GetFileSize(HANDLE, DWORD *);
__declspec(dllimport) BOOL ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL CloseHandle(HANDLE);

typedef struct { void **methods; } GP_COM;
typedef struct {
    GP_GUID clsid, format;
    const WCHAR *codec_name, *dll_name, *description, *extensions, *mime_type;
    DWORD flags, version, signature_count, signature_size;
    const BYTE *signature, *signature_mask;
} GP_CODEC_INFO;

static const BYTE gp_png_signature[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
static const BYTE gp_png_signature_mask[] =
    {255, 255, 255, 255, 255, 255, 255, 255};
static const GP_CODEC_INFO gp_png_codec = {
    .clsid = {0x557cf406, 0x1a04, 0x11d3,
              {0x9a, 0x73, 0, 0, 0xf8, 0x1e, 0xf3, 0x2e}},
    .format = {0xb96b3caf, 0x0728, 0x11d3,
               {0x9d, 0x7b, 0, 0, 0xf8, 0x1e, 0xf3, 0x2e}},
    .codec_name = L"PNG codec",
    .description = L"PNG",
    .extensions = L"*.PNG",
    .mime_type = L"image/png",
    .flags = 0x00010007, /* built-in bitmap encoder and decoder */
    .version = 1,
    .signature_count = 1,
    .signature_size = sizeof(gp_png_signature),
    .signature = gp_png_signature,
    .signature_mask = gp_png_signature_mask,
};

static const BYTE gp_bmp_signature[] = {'B', 'M'};
static const BYTE gp_jpeg_signature[] = {0xff, 0xd8};
static const BYTE gp_gif_signature[12] = "GIF87aGIF89a";
static const BYTE gp_codec_mask[] = {255, 255, 255, 255, 255, 255,
                                    255, 255, 255, 255, 255, 255};
/* Codec metadata follows Wine dlls/gdiplus/image.c. */
static const GP_CODEC_INFO gp_bmp_codec = {
    .clsid = {0x557cf400, 0x1a04, 0x11d3, {0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}},
    .format = {0xb96b3cab, 0x0728, 0x11d3, {0x9d,0x7b,0,0,0xf8,0x1e,0xf3,0x2e}},
    .codec_name = L"Built-in BMP", .description = L"BMP", .extensions = L"*.BMP;*.DIB;*.RLE",
    .mime_type = L"image/bmp", .flags = 0x00010007, .version = 1,
    .signature_count = 1, .signature_size = sizeof(gp_bmp_signature),
    .signature = gp_bmp_signature, .signature_mask = gp_codec_mask,
};
static const GP_CODEC_INFO gp_jpeg_codec = {
    .clsid = {0x557cf401, 0x1a04, 0x11d3, {0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}},
    .format = {0xb96b3cae, 0x0728, 0x11d3, {0x9d,0x7b,0,0,0xf8,0x1e,0xf3,0x2e}},
    .codec_name = L"Built-in JPEG", .description = L"JPEG", .extensions = L"*.JPG;*.JPEG;*.JPE;*.JFIF",
    .mime_type = L"image/jpeg", .flags = 0x00010007, .version = 1,
    .signature_count = 1, .signature_size = sizeof(gp_jpeg_signature),
    .signature = gp_jpeg_signature, .signature_mask = gp_codec_mask,
};
static const GP_CODEC_INFO gp_gif_codec = {
    .clsid = {0x557cf402, 0x1a04, 0x11d3, {0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}},
    .format = {0xb96b3cb0, 0x0728, 0x11d3, {0x9d,0x7b,0,0,0xf8,0x1e,0xf3,0x2e}},
    .codec_name = L"Built-in GIF", .description = L"GIF", .extensions = L"*.GIF",
    .mime_type = L"image/gif", .flags = 0x00010006, .version = 1,
    .signature_count = 2, .signature_size = 6,
    .signature = gp_gif_signature, .signature_mask = gp_codec_mask,
};
static const GP_CODEC_INFO *const gp_codecs[] = {
    &gp_bmp_codec, &gp_jpeg_codec, &gp_gif_codec, &gp_png_codec
};

__declspec(dllexport) GpStatus GdipGetImageDecodersSize(UINT *count, UINT *size)
{
    if (!count || !size) return GP_INVALID_PARAMETER;
    *count = sizeof(gp_codecs) / sizeof(gp_codecs[0]);
    *size = *count * sizeof(GP_CODEC_INFO);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetImageDecoders(UINT count, UINT size,
                                                   GP_CODEC_INFO *out)
{
    UINT expected, required;
    GdipGetImageDecodersSize(&expected, &required);
    if (count != expected || size != required || !out) return GP_GENERIC_ERROR;
    for (UINT i = 0; i < expected; ++i) out[i] = *gp_codecs[i];
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetImageEncodersSize(UINT *count, UINT *size)
{
    if (!count || !size) return GP_INVALID_PARAMETER;
    *count = 3;
    *size = *count * sizeof(GP_CODEC_INFO);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetImageEncoders(UINT count, UINT size,
                                                   GP_CODEC_INFO *out)
{
    if (count != 3 || size != 3 * sizeof(GP_CODEC_INFO) || !out) return GP_GENERIC_ERROR;
    out[0] = gp_bmp_codec;
    out[1] = gp_jpeg_codec;
    out[2] = gp_png_codec;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetImageRawFormat(HANDLE image, GP_GUID *format)
{
    GP_IMAGE *bitmap = gp_image(image);
    if (!bitmap || !format) return GP_INVALID_PARAMETER;
    *format = bitmap->file_format ? *bitmap->file_format : gp_memory_bitmap_format;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetPropertySize(HANDLE image, UINT *size,
                                                   UINT *count)
{
    if (!gp_image(image) || !size || !count) return GP_INVALID_PARAMETER;
    *size = 0;
    *count = 0;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipGetAllPropertyItems(HANDLE image, UINT size,
                                                     UINT count, void *items)
{
    (void)items;
    return gp_image(image) && !size && !count ? GP_OK : GP_INVALID_PARAMETER;
}

typedef struct {
    GP_COM *factory, *stream, *decoder, *frame;
    void *pixels;
} GP_IMAGE_DECODE;

static void gp_release_com(GP_COM *object)
{
    if (object) ((UINT (*)(GP_COM *))object->methods[2])(object);
}

static GpStatus gp_decode_image(const BYTE *bytes, UINT size, HANDLE *out)
{
    const GP_CODEC_INFO *codec = NULL;
    for (UINT i = 0; i < sizeof(gp_codecs) / sizeof(gp_codecs[0]); ++i) {
        const GP_CODEC_INFO *candidate = gp_codecs[i];
        if (size < candidate->signature_size) continue;
        for (UINT j = 0; j < candidate->signature_count; ++j) {
            UINT offset = j * candidate->signature_size, n = 0;
            while (n < candidate->signature_size &&
                   (bytes[n] & candidate->signature_mask[offset + n]) ==
                    candidate->signature[offset + n]) ++n;
            if (n == candidate->signature_size) { codec = candidate; break; }
        }
        if (codec) break;
    }
    if (!codec) return 13;
    HANDLE module = LoadLibraryA("windowscodecs.dll");
    if (!module) return GP_NOT_IMPLEMENTED;
    LONG (*create_factory)(UINT, GP_COM **) =
        (LONG (*)(UINT, GP_COM **))GetProcAddress(module, "WICCreateImagingFactory_Proxy");
    if (!create_factory) return GP_NOT_IMPLEMENTED;
    GP_IMAGE_DECODE decode = {0};
    GpStatus status = 13; /* UnknownImageFormat */
    if (create_factory(0x236, &decode.factory) < 0 ||
        ((LONG (*)(GP_COM *, GP_COM **))decode.factory->methods[14])
            (decode.factory, &decode.stream) < 0 ||
        ((LONG (*)(GP_COM *, const BYTE *, UINT))decode.stream->methods[16])
            (decode.stream, bytes, size) < 0 ||
        ((LONG (*)(GP_COM *, GP_COM *, const void *, UINT, GP_COM **))
            decode.factory->methods[4])(decode.factory, decode.stream, NULL, 0,
                                       &decode.decoder) < 0 ||
        ((LONG (*)(GP_COM *, UINT, GP_COM **))decode.decoder->methods[13])
            (decode.decoder, 0, &decode.frame) < 0)
        goto cleanup;

    UINT width = 0, height = 0;
    if (((LONG (*)(GP_COM *, UINT *, UINT *))decode.frame->methods[3])
            (decode.frame, &width, &height) < 0 ||
        !width || !height || width > 4096 || height > 4096)
        goto cleanup;

    GP_IMAGE *image = gp_alloc(sizeof(*image));
    if (!image) {
        status = GP_OUT_OF_MEMORY;
        goto cleanup;
    }
    struct {
        DWORD size;
        LONG width, height;
        WORD planes, bits;
        DWORD rest[6];
    } info = {40, (LONG)width, -(LONG)height, 1, 32, {0}};
    HBITMAP bitmap = CreateDIBSection(NULL, &info, 0, &decode.pixels, NULL, 0);
    if (!bitmap) {
        GlobalFree(image);
        status = GP_OUT_OF_MEMORY;
        goto cleanup;
    }
    if (((LONG (*)(GP_COM *, const void *, UINT, UINT, void *))decode.frame->methods[7])
            (decode.frame, NULL, width * 4, width * height * 4, decode.pixels) < 0) {
        DeleteObject(bitmap);
        GlobalFree(image);
        goto cleanup;
    }
    *image = (GP_IMAGE){.type = GP_IMAGE_BITMAP, .bitmap = bitmap,
                        .width = (int)width, .height = (int)height,
                        .owns_bitmap = 1, .file_format = &codec->format,
                        .alpha = codec != &gp_jpeg_codec && codec != &gp_bmp_codec};
    *out = image;
    status = GP_OK;

cleanup:
    gp_release_com(decode.frame);
    gp_release_com(decode.decoder);
    gp_release_com(decode.stream);
    gp_release_com(decode.factory);
    return status;
}

__declspec(dllexport) GpStatus GdipCreateBitmapFromFile(const WCHAR *path, HANDLE *out)
{
    if (!path || !out) return GP_INVALID_PARAMETER;
    *out = NULL;
    HANDLE file = CreateFileW(path, 0x80000000u, 1, NULL, 3, 0, NULL);
    if (file == (HANDLE)(ULONG_PTR)-1) return 10; /* FileNotFound */
    DWORD high = 0, size = GetFileSize(file, &high);
    GpStatus result = 13;
    if (!high && size && size <= 32 * 1024 * 1024) {
        BYTE *data = gp_alloc(size);
        if (data) {
            DWORD read = 0;
            if (ReadFile(file, data, size, &read, NULL) && read == size)
                result = gp_decode_image(data, size, out);
            GlobalFree(data);
        } else result = GP_OUT_OF_MEMORY;
    }
    CloseHandle(file);
    return result;
}

typedef BOOL (*GP_WRITE_BYTES)(HANDLE, const void *, UINT);
__declspec(dllimport) int GetDIBits(HDC, HBITMAP, UINT, UINT, void *, void *, UINT);

static void gp_store_be32(BYTE *buffer, UINT value)
{
    for (UINT i = 0; i < 4; ++i)
        buffer[i] = (BYTE)(value >> (24 - 8 * i));
}

static UINT gp_png_crc(UINT crc, const BYTE *bytes, UINT size)
{
    while (size--) {
        crc ^= *bytes++;
        for (UINT bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return crc;
}

static BOOL gp_png_chunk(GP_WRITE_BYTES write, HANDLE target, const char type[4],
                         const BYTE *bytes, UINT size)
{
    BYTE header[8], check[4];
    gp_store_be32(header, size);
    for (UINT i = 0; i < 4; ++i) header[4 + i] = (BYTE)type[i];
    UINT crc = gp_png_crc(gp_png_crc(0xffffffffu, header + 4, 4), bytes, size);
    gp_store_be32(check, ~crc);
    return write(target, header, sizeof(header)) &&
           (!size || write(target, bytes, size)) &&
           write(target, check, sizeof(check));
}

static GpStatus gp_make_png_data(const GP_IMAGE *bitmap, BYTE **out, UINT *out_size)
{
    UINT w = bitmap->width, h = bitmap->height;
    if (!w || !h || w > 4096 || h > 4096) return GP_INVALID_PARAMETER;
    UINT channels = bitmap->alpha ? 4 : 3;
    UINT row_size = w * channels + 1;
    UINT raw_size = row_size * h;
    UINT compressed_size = raw_size + ((raw_size + 65534) / 65535) * 5 + 6;
    DWORD *pixels = gp_alloc((SIZE_T)w * h * sizeof(*pixels));
    BYTE *compressed = gp_alloc(compressed_size);
    if (!pixels || !compressed) {
        GdipFree(pixels);
        GdipFree(compressed);
        return GP_OUT_OF_MEMORY;
    }
    struct {
        DWORD size;
        LONG width, height;
        WORD planes, bits;
        DWORD rest[6];
    } info = {40, (LONG)w, -(LONG)h, 1, 32, {0}};
    HDC dc = CreateCompatibleDC(NULL);
    BOOL read = dc && GetDIBits(dc, bitmap->bitmap, 0, h, pixels, &info, 0) == (int)h;
    if (dc) DeleteDC(dc);
    if (!read) {
        GdipFree(compressed);
        GdipFree(pixels);
        return GP_GENERIC_ERROR;
    }

    BYTE *write = compressed;
    *write++ = 0x78;
    *write++ = 0x01; /* zlib with stored DEFLATE blocks */
    UINT adler_a = 1, adler_b = 0;
    UINT row = 0, column = 0;
    for (UINT remaining = raw_size; remaining; ) {
        UINT block = remaining > 65535 ? 65535 : remaining;
        remaining -= block;
        *write++ = !remaining;
        *write++ = (BYTE)block;
        *write++ = (BYTE)(block >> 8);
        *write++ = (BYTE)~block;
        *write++ = (BYTE)(~block >> 8);
        for (UINT i = 0; i < block; ++i) {
            BYTE value = 0;
            if (column) {
                UINT component = (column - 1) % channels;
                UINT shift = component == 3 ? 24 : 16 - component * 8;
                value = (BYTE)(pixels[row * w + (column - 1) / channels] >> shift);
            }
            *write++ = value;
            adler_a = (adler_a + value) % 65521;
            adler_b = (adler_b + adler_a) % 65521;
            if (++column == row_size) {
                ++row;
                column = 0;
            }
        }
    }
    gp_store_be32(write, (adler_b << 16) | adler_a);
    GdipFree(pixels);
    *out = compressed;
    *out_size = compressed_size;
    return GP_OK;
}

static GpStatus gp_write_png(const GP_IMAGE *bitmap, GP_WRITE_BYTES write,
                             HANDLE target)
{
    BYTE *compressed = NULL;
    UINT size = 0;
    GpStatus status = gp_make_png_data(bitmap, &compressed, &size);
    if (status != GP_OK) return status;
    BYTE header[13] = {0};
    gp_store_be32(header, bitmap->width);
    gp_store_be32(header + 4, bitmap->height);
    header[8] = 8;
    header[9] = bitmap->alpha ? 6 : 2;
    BOOL ok = write(target, gp_png_signature, sizeof(gp_png_signature)) &&
              gp_png_chunk(write, target, "IHDR", header, sizeof(header)) &&
              gp_png_chunk(write, target, "IDAT", compressed, size) &&
              gp_png_chunk(write, target, "IEND", NULL, 0);
    GdipFree(compressed);
    return ok ? GP_OK : GP_GENERIC_ERROR;
}

static BOOL gp_encoder_matches(const GP_GUID *encoder, const GP_CODEC_INFO *codec)
{
    const GP_GUID *id = &codec->clsid;
    if (!encoder || encoder->data1 != id->data1 ||
        encoder->data2 != id->data2 || encoder->data3 != id->data3) return FALSE;
    for (UINT i = 0; i < sizeof(id->data4); ++i)
        if (encoder->data4[i] != id->data4[i]) return FALSE;
    return TRUE;
}

static GpStatus gp_write_bmp(const GP_IMAGE *bitmap, GP_WRITE_BYTES write, HANDLE target)
{
    UINT w = bitmap->width, h = bitmap->height;
    if (!w || !h || w > 4096 || h > 4096) return GP_INVALID_PARAMETER;
    UINT stride = (w * 3 + 3) & ~3u;
    BYTE *pixels = gp_alloc((SIZE_T)stride * h);
    if (!pixels) return GP_OUT_OF_MEMORY;
    struct {
        DWORD size;
        LONG width, height;
        WORD planes, bits;
        DWORD rest[6];
    } info = {40, (LONG)w, (LONG)h, 1, 24, {0}};
    HDC dc = CreateCompatibleDC(NULL);
    BOOL read = dc && GetDIBits(dc, bitmap->bitmap, 0, h, pixels, &info, 0) == (int)h;
    if (dc) DeleteDC(dc);
    if (!read) { GdipFree(pixels); return GP_GENERIC_ERROR; }
    BYTE header[14] = {'B', 'M'};
    UINT size = 54 + stride * h;
    for (UINT i = 0; i < 4; ++i) header[2 + i] = (BYTE)(size >> (8 * i));
    header[10] = 54;
    BOOL ok = write(target, header, sizeof(header)) &&
              write(target, &info, 40) && write(target, pixels, stride * h);
    GdipFree(pixels);
    return ok ? GP_OK : GP_GENERIC_ERROR;
}

typedef struct {
    GP_WRITE_BYTES write;
    HANDLE target;
    BYTE buffer[4096];
    UINT used;
    BOOL failed;
} GP_JPEG_OUTPUT;

static void gp_jpeg_flush(GP_JPEG_OUTPUT *out)
{
    if (out->used && !out->failed)
        out->failed = !out->write(out->target, out->buffer, out->used);
    out->used = 0;
}

static void gp_jpeg_write(void *context, void *data, int size)
{
    GP_JPEG_OUTPUT *out = context;
    const BYTE *source = data;
    while (size > 0 && !out->failed) {
        UINT count = sizeof(out->buffer) - out->used;
        if (count > (UINT)size) count = (UINT)size;
        for (UINT i = 0; i < count; ++i) out->buffer[out->used + i] = source[i];
        out->used += count;
        source += count;
        size -= count;
        if (out->used == sizeof(out->buffer)) gp_jpeg_flush(out);
    }
}

typedef struct {
    GP_GUID guid;
    ULONG count, type;
    const void *value;
} GP_ENCODER_PARAMETER;

typedef struct {
    UINT count;
    GP_ENCODER_PARAMETER values[];
} GP_ENCODER_PARAMETERS;

static int gp_jpeg_quality(const GP_ENCODER_PARAMETERS *parameters)
{
    static const GP_GUID quality = {0x1d5be4b5, 0xfa4a, 0x452d,
                                    {0x9c,0xdd,0x5d,0xb3,0x51,0x05,0xe7,0xeb}};
    if (parameters) for (UINT i = 0; i < parameters->count; ++i) {
        const GP_ENCODER_PARAMETER *p = &parameters->values[i];
        if (p->guid.data1 != quality.data1 || p->guid.data2 != quality.data2 ||
            p->guid.data3 != quality.data3 || p->count != 1 || p->type != 4 || !p->value)
            continue;
        UINT n = 0;
        while (n < 8 && p->guid.data4[n] == quality.data4[n]) ++n;
        if (n != 8) continue;
        ULONG value = *(const ULONG *)p->value;
        return value > 100 ? 100 : value ? (int)value : 1;
    }
    return 75;
}

static GpStatus gp_write_jpeg(const GP_IMAGE *bitmap, GP_WRITE_BYTES write,
                              HANDLE target, const void *parameters)
{
    UINT w = bitmap->width, h = bitmap->height;
    if (!w || !h || w > 4096 || h > 4096) return GP_INVALID_PARAMETER;
    HANDLE module = LoadLibraryA("windowscodecs.dll");
    if (!module) return GP_NOT_IMPLEMENTED;
    int (*encode)(void (*)(void *, void *, int), void *, int, int, const void *, int) =
        (void *)GetProcAddress(module, "SvWicEncodeJpeg");
    if (!encode) return GP_NOT_IMPLEMENTED;
    DWORD *pixels = gp_alloc((SIZE_T)w * h * 4);
    if (!pixels) return GP_OUT_OF_MEMORY;
    struct {
        DWORD size;
        LONG width, height;
        WORD planes, bits;
        DWORD rest[6];
    } info = {40, (LONG)w, -(LONG)h, 1, 32, {0}};
    HDC dc = CreateCompatibleDC(NULL);
    BOOL read = dc && GetDIBits(dc, bitmap->bitmap, 0, h, pixels, &info, 0) == (int)h;
    if (dc) DeleteDC(dc);
    if (!read) { GdipFree(pixels); return GP_GENERIC_ERROR; }
    for (SIZE_T i = 0; i < (SIZE_T)w * h; ++i) {
        DWORD p = pixels[i];
        pixels[i] = (p & 0xff00ff00u) | ((p & 255) << 16) | ((p >> 16) & 255);
    }
    GP_JPEG_OUTPUT *output = gp_alloc(sizeof(*output));
    if (!output) { GdipFree(pixels); return GP_OUT_OF_MEMORY; }
    output->write = write;
    output->target = target;
    BOOL ok = encode(gp_jpeg_write, output, w, h, pixels, gp_jpeg_quality(parameters));
    gp_jpeg_flush(output);
    ok = ok && !output->failed;
    GdipFree(output);
    GdipFree(pixels);
    return ok ? GP_OK : GP_GENERIC_ERROR;
}

static BOOL gp_supported_encoder(const GP_GUID *encoder)
{
    return gp_encoder_matches(encoder, &gp_png_codec) ||
           gp_encoder_matches(encoder, &gp_bmp_codec) || gp_encoder_matches(encoder, &gp_jpeg_codec);
}

static GpStatus gp_encode_image(const GP_IMAGE *bitmap, const GP_GUID *encoder,
                               GP_WRITE_BYTES write, HANDLE target, const void *parameters)
{
    if (gp_encoder_matches(encoder, &gp_bmp_codec)) return gp_write_bmp(bitmap, write, target);
    if (gp_encoder_matches(encoder, &gp_jpeg_codec)) return gp_write_jpeg(bitmap, write, target, parameters);
    return gp_write_png(bitmap, write, target);
}

static BOOL gp_write_file(HANDLE file, const void *data, UINT size)
{
    DWORD written = 0;
    return WriteFile(file, data, size, &written, NULL) && written == size;
}

static BOOL gp_write_stream(HANDLE target, const void *data, UINT size)
{
    GP_COM *stream = target;
    ULONG written = 0;
    LONG (*write)(GP_COM *, const void *, ULONG, ULONG *) =
        (LONG (*)(GP_COM *, const void *, ULONG, ULONG *))stream->methods[4];
    return write(stream, data, size, &written) >= 0 && written == size;
}

__declspec(dllexport) GpStatus GdipSaveImageToStream(HANDLE image, GP_COM *stream,
                                       const GP_GUID *encoder, const void *parameters)
{
    GP_IMAGE *bitmap = gp_image(image);
    if (!bitmap || !stream || !gp_supported_encoder(encoder)) return GP_INVALID_PARAMETER;
    return gp_encode_image(bitmap, encoder, gp_write_stream, stream, parameters);
}

__declspec(dllexport) GpStatus GdipSaveImageToFile(HANDLE image, const WCHAR *path,
                                     const GP_GUID *encoder, const void *parameters)
{
    GP_IMAGE *bitmap = gp_image(image);
    if (!bitmap || !path || !gp_supported_encoder(encoder)) return GP_INVALID_PARAMETER;
    HANDLE file = CreateFileW(path, 0x40000000u, 0, NULL, 2, 0x80, NULL);
    if (file == (HANDLE)(ULONG_PTR)-1) return GP_GENERIC_ERROR;
    GpStatus result = gp_encode_image(bitmap, encoder, gp_write_file, file, parameters);
    CloseHandle(file);
    return result;
}

__declspec(dllexport) GpStatus GdipCreateBitmapFromStream(GP_COM *stream, HANDLE *out)
{
    if (!stream || !out) return GP_INVALID_PARAMETER;
    *out = NULL;
    LONG (*seek)(GP_COM *, long long, DWORD, ULONGLONG *) =
        (LONG (*)(GP_COM *, long long, DWORD, ULONGLONG *))stream->methods[5];
    LONG (*read)(GP_COM *, void *, ULONG, ULONG *) =
        (LONG (*)(GP_COM *, void *, ULONG, ULONG *))stream->methods[3];
    ULONGLONG start = 0, end = 0;
    if (seek(stream, 0, 1, &start) < 0 || seek(stream, 0, 2, &end) < 0 ||
        seek(stream, start, 0, NULL) < 0 || end <= start ||
        end - start > 32 * 1024 * 1024)
        return GP_INVALID_PARAMETER;
    ULONG size = (ULONG)(end - start), done = 0;
    BYTE *data = gp_alloc(size);
    if (!data) return GP_OUT_OF_MEMORY;
    GpStatus result = 13;
    if (read(stream, data, size, &done) >= 0 && done == size)
        result = gp_decode_image(data, size, out);
    GlobalFree(data);
    return result;
}

typedef struct {
    BOOL enabled[5];
    UINT low[5], high[5];
    BOOL use_matrix[5];
    float matrix[5][25];
} GP_IMAGE_ATTRIBUTES;

__declspec(dllimport) int SelectClipRgn(HDC, HRGN);
__declspec(dllimport) BOOL GdiTransparentBlt(HDC, int, int, int, int, HDC,
                                             int, int, int, int, COLORREF);

__declspec(dllexport) GpStatus GdipCreateImageAttributes(GP_IMAGE_ATTRIBUTES **out)
{
    if (!out) return GP_INVALID_PARAMETER;
    *out = gp_alloc(sizeof(**out));
    return *out ? GP_OK : GP_OUT_OF_MEMORY;
}

__declspec(dllexport) GpStatus GdipDisposeImageAttributes(GP_IMAGE_ATTRIBUTES *attribute)
{
    if (!attribute) return GP_INVALID_PARAMETER;
    GlobalFree(attribute);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipSetImageAttributesColorKeys(
    GP_IMAGE_ATTRIBUTES *attribute, int type, BOOL enable, UINT low, UINT high)
{
    if (!attribute || type < 0 || type >= 5) return GP_INVALID_PARAMETER;
    attribute->enabled[type] = enable;
    attribute->low[type] = low;
    attribute->high[type] = high;
    return GP_OK;
}

static BOOL gp_int_value(float input, int *out)
{
    if (!(input >= -2147483648.0 && input < 2147483648.0)) return FALSE;
    *out = (int)input;
    return TRUE;
}

static GpStatus gp_transform_rect(const GP_GRAPHICS *g, float x, float y,
                                  float width, float height, RECT *rect)
{
    const GP_MATRIX *m = &g->state.transform;
    if (m->m12 || m->m21 || m->m11 <= 0 || m->m22 <= 0)
        return GP_NOT_IMPLEMENTED;
    if (!gp_int_value(x * m->m11 + m->dx, &rect->left) ||
        !gp_int_value(y * m->m22 + m->dy, &rect->top) ||
        !gp_int_value((x + width) * m->m11 + m->dx, &rect->right) ||
        !gp_int_value((y + height) * m->m22 + m->dy, &rect->bottom) ||
        (long long)rect->right - rect->left > 2147483647 ||
        (long long)rect->bottom - rect->top > 2147483647)
        return GP_INVALID_PARAMETER;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipFillRectangle(HANDLE graphics, HANDLE brush,
                                                  float x, float y, float width,
                                                  float height)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || width < 0 || height < 0) return GP_INVALID_PARAMETER;
    RECT target;
    GpStatus status = gp_transform_rect(g, x, y, width, height, &target);
    if (status != GP_OK) return status;
    return GdipFillRectangleI(g, brush, target.left, target.top,
                             target.right - target.left, target.bottom - target.top);
}

static DWORD gp_argb_over(DWORD foreground, DWORD background)
{
    unsigned alpha = foreground >> 24;
    unsigned behind = ((background >> 24) * (255 - alpha) + 127) / 255;
    unsigned total = alpha + behind;
    if (!total) return 0;
    DWORD result = total << 24;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        unsigned src = (foreground >> shift) & 255, dst = (background >> shift) & 255;
        result |= ((src * alpha + dst * behind + total / 2) / total) << shift;
    }
    return result;
}

static GpStatus gp_draw_device_image(GP_GRAPHICS *g, GP_IMAGE *im, RECT target,
        int sx, int sy, int sw, int sh, const GP_IMAGE_ATTRIBUTES *attribute)
{
    int width = target.right - target.left;
    int height = target.bottom - target.top;
    if (!width || !height) return GP_OK;
    int key = attribute && attribute->enabled[1] ? 1 :
              attribute && attribute->enabled[0] ? 0 : -1;
    if (key >= 0 && attribute->low[key] != attribute->high[key])
        return GP_NOT_IMPLEMENTED;
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return GP_OUT_OF_MEMORY;
    SelectObject(dc, im->bitmap);
    int adjustment = attribute && attribute->use_matrix[1] ? 1 :
                     attribute && attribute->use_matrix[0] ? 0 : -1;
    BOOL ok;
    BOOL alpha_target = g->alpha_target;
    if (adjustment < 0 && !im->alpha && !alpha_target) {
        ok = key < 0
            ? StretchBlt(g->hdc, target.left, target.top, width, height,
                         dc, sx, sy, sw, sh, SRCCOPY)
            : GdiTransparentBlt(g->hdc, target.left, target.top, width, height,
                                dc, sx, sy, sw, sh, gp_color(attribute->low[key]));
    } else {
        /* Wine stages premultiplied pixels in a DIB and blends them in one
         * GDI operation. Clip before allocating and keep the original sampling origin. */
        RECT clip;
        if (!GetClipBox(g->hdc, &clip)) {
            DeleteDC(dc);
            return GP_GENERIC_ERROR;
        }
        int left = target.left > clip.left ? target.left : clip.left;
        int top = target.top > clip.top ? target.top : clip.top;
        int right = target.right < clip.right ? target.right : clip.right;
        int bottom = target.bottom < clip.bottom ? target.bottom : clip.bottom;
        if (left >= right || top >= bottom) {
            DeleteDC(dc);
            return GP_OK;
        }
        int draw_width = right - left, draw_height = bottom - top;
        DWORD *pixels = NULL;
        HBITMAP buffer = gp_create_dib(draw_width, draw_height, (void **)&pixels);
        HDC staging = buffer ? CreateCompatibleDC(NULL) : NULL;
        if (!staging) {
            if (buffer) DeleteObject(buffer);
            DeleteDC(dc);
            return GP_OUT_OF_MEMORY;
        }
        SelectObject(staging, buffer);
        BOOL copy = g->state.compositing == 1;
        if (alpha_target && !copy &&
            !BitBlt(staging, 0, 0, draw_width, draw_height, g->hdc, left, top, SRCCOPY)) {
            DeleteDC(staging);
            DeleteObject(buffer);
            DeleteDC(dc);
            return GP_GENERIC_ERROR;
        }
        GP_DIB_SECTION dib;
        BOOL direct = gp_get_dib32(im, &dib);
        const float *matrix = adjustment >= 0 ? attribute->matrix[adjustment] : NULL;
        DWORD color_key = key >= 0 ? attribute->low[key] & 0x00ffffffu : 0;
        for (int j = top; j < bottom; ++j) {
            long long py = sy + (long long)(j - target.top) * sh / height;
            if (py < 0 || py >= im->height) continue;
            const DWORD *row = direct ? gp_dib32_row(&dib, (int)py) : NULL;
            for (int i = left; i < right; ++i) {
                long long px = sx + (long long)(i - target.left) * sw / width;
                if (px < 0 || px >= im->width) continue;
                DWORD pixel = row ? row[px] : GetPixel(dc, (int)px, (int)py);
                if (!row) {
                    if (pixel == CLR_INVALID) continue;
                    pixel = gp_color(pixel) | 0xff000000u;
                }
                if (key >= 0 && (pixel & 0x00ffffffu) == color_key) continue;
                unsigned channels[] = {(pixel >> 16) & 255, (pixel >> 8) & 255,
                                       pixel & 255, im->alpha ? pixel >> 24 : 255};
                if (matrix) {
                    unsigned input[] = {channels[0], channels[1], channels[2], channels[3]};
                    for (int k = 0; k < 4; ++k) {
                        float c = input[0] * matrix[k] + input[1] * matrix[5 + k] +
                                  input[2] * matrix[10 + k] + input[3] * matrix[15 + k] +
                                  255 * matrix[20 + k];
                        channels[k] = !(c > 0) ? 0 : c >= 255 ? 255 : (unsigned)(c + 0.5f);
                    }
                }
                unsigned alpha = channels[3];
                DWORD result = alpha << 24;
                for (int k = 0; k < 3; ++k) {
                    unsigned channel = channels[k];
                    if (!copy && !alpha_target) channel = (channel * alpha + 127) / 255;
                    result |= channel << (16 - 8 * k);
                }
                DWORD *pixel_out = pixels + (SIZE_T)(j - top) * draw_width + (i - left);
                *pixel_out = alpha_target && !copy ? gp_argb_over(result, *pixel_out) : result;
            }
        }
        ok = copy || alpha_target
            ? BitBlt(g->hdc, left, top, draw_width, draw_height, staging, 0, 0, SRCCOPY)
            : GdiAlphaBlend(g->hdc, left, top, draw_width, draw_height, staging, 0, 0,
                            draw_width, draw_height, 0x01ff0000u);
        DeleteDC(staging);
        DeleteObject(buffer);
    }
    DeleteDC(dc);
    return ok ? GP_OK : 1; /* GenericError */
}

__declspec(dllexport) GpStatus GdipDrawImageRectRectI(HANDLE graphics, HANDLE image,
    int x, int y, int width, int height, int sx, int sy, int sw, int sh,
    int unit, const GP_IMAGE_ATTRIBUTES *attribute, void *abort, void *abort_data)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    GP_IMAGE *im = gp_image(image);
    if (!g || !im || width <= 0 || height <= 0 || sw <= 0 || sh <= 0)
        return GP_INVALID_PARAMETER;
    if (unit != 2 || abort || abort_data) return GP_NOT_IMPLEMENTED;
    if (g->borrowed_dc) return GP_OBJECT_BUSY;
    RECT target;
    GpStatus status = gp_transform_rect(g, (float)x, (float)y, (float)width,
                                        (float)height, &target);
    if (status != GP_OK) return status;
    return gp_draw_device_image(g, im, target, sx, sy, sw, sh, attribute);
}

__declspec(dllexport) GpStatus GdipDrawImageRectI(HANDLE graphics,
        HANDLE image, int x, int y, int width, int height)
{
    GP_IMAGE *im = gp_image(image);
    if (!im) return GP_INVALID_PARAMETER;
    return GdipDrawImageRectRectI(graphics, image, x, y, width, height,
                                 0, 0, im->width, im->height, 2, NULL, NULL, NULL);
}

__declspec(dllexport) GpStatus GdipDrawImagePointRectI(HANDLE graphics, HANDLE image,
    int x, int y, int sx, int sy, int sw, int sh, int unit)
{
    return GdipDrawImageRectRectI(graphics, image, x, y, sw, sh, sx, sy,
                                sw, sh, unit, NULL, NULL, NULL);
}

__declspec(dllexport) GpStatus GdipDrawImageI(HANDLE graphics, HANDLE image,
                                             int x, int y)
{
    GP_IMAGE *bitmap = gp_image(image);
    if (!bitmap) return GP_INVALID_PARAMETER;
    return GdipDrawImagePointRectI(graphics, bitmap, x, y, 0, 0,
                                  bitmap->width, bitmap->height, 2);
}

__declspec(dllexport) GpStatus GdipDrawImageRectRect(HANDLE graphics, HANDLE image,
    float x, float y, float width, float height, float sx, float sy,
    float sw, float sh, int unit, const GP_IMAGE_ATTRIBUTES *attribute,
    void *abort, void *abort_data)
{
    const float input[] = {x, y, width, height, sx, sy, sw, sh};
    int values[8];
    for (UINT i = 0; i < 8; ++i)
        if (!gp_int_value(input[i], &values[i])) return GP_INVALID_PARAMETER;
    return GdipDrawImageRectRectI(graphics, image, values[0], values[1],
        values[2], values[3], values[4], values[5], values[6], values[7],
        unit, attribute, abort, abort_data);
}

typedef struct { HRGN handle; BOOL infinite; } GP_REGION;

__declspec(dllexport) GpStatus GdipCreateRegion(GP_REGION **out)
{
    if (!out) return GP_INVALID_PARAMETER;
    *out = gp_alloc(sizeof(**out));
    if (!*out) return GP_OUT_OF_MEMORY;
    (*out)->handle = CreateRectRgn(0, 0, 0, 0);
    if (!(*out)->handle) {
        GlobalFree(*out);
        *out = NULL;
        return GP_OUT_OF_MEMORY;
    }
    (*out)->infinite = TRUE;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipDeleteRegion(GP_REGION *region)
{
    if (!region) return GP_INVALID_PARAMETER;
    DeleteObject(region->handle);
    GlobalFree(region);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipTranslateRegionI(GP_REGION *region, int x, int y)
{
    if (!region) return GP_INVALID_PARAMETER;
    return region->infinite || OffsetRgn(region->handle, x, y) ? GP_OK : 1;
}

__declspec(dllexport) GpStatus GdipGetClip(HANDLE graphics, GP_REGION *region)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !region) return GP_INVALID_PARAMETER;
    int result = GetClipRgn(g->hdc, region->handle);
    if (result < 0) return 1;
    region->infinite = !result;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipIsClipEmpty(HANDLE graphics, BOOL *empty)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !empty) return GP_INVALID_PARAMETER;
    RECT bounds;
    int result = GetClipBox(g->hdc, &bounds);
    if (!result) return 1;
    *empty = bounds.left >= bounds.right || bounds.top >= bounds.bottom;
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipSetClipRegion(HANDLE graphics, const GP_REGION *region,
                                                int mode)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !region) return GP_INVALID_PARAMETER;
    if (mode != 0) return GP_NOT_IMPLEMENTED;
    return SelectClipRgn(g->hdc, region->infinite ? NULL : region->handle) ? GP_OK : 1;
}

__declspec(dllexport) GpStatus GdipSetClipRect(HANDLE graphics, float x, float y,
                                              float width, float height, int mode)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || width < 0 || height < 0) return GP_INVALID_PARAMETER;
    RECT bounds;
    GpStatus status = gp_transform_rect(g, x, y, width, height, &bounds);
    if (status != GP_OK) return status;
    if (mode == 1)
        return IntersectClipRect(g->hdc, bounds.left, bounds.top,
                                 bounds.right, bounds.bottom) ? GP_OK : 1;
    if (mode != 0) return GP_NOT_IMPLEMENTED;
    HRGN clip = CreateRectRgnIndirect(&bounds);
    if (!clip) return GP_OUT_OF_MEMORY;
    BOOL success = SelectClipRgn(g->hdc, clip) != 0;
    DeleteObject(clip);
    return success ? GP_OK : 1;
}

__declspec(dllexport) GpStatus GdipGetClipBoundsI(HANDLE graphics, GP_RECT_I *out)
{
    GP_GRAPHICS *g = gp_graphics(graphics);
    if (!g || !out) return GP_INVALID_PARAMETER;
    if (g->borrowed_dc) return GP_OBJECT_BUSY;
    const GP_MATRIX *m = &g->state.transform;
    if (m->m12 || m->m21 || m->m11 <= 0 || m->m22 <= 0)
        return GP_NOT_IMPLEMENTED;
    RECT clip;
    if (!GetClipBox(g->hdc, &clip)) return GP_GENERIC_ERROR;
    int left, top, right, bottom;
    if (!gp_int_value((clip.left - m->dx) / m->m11, &left) ||
        !gp_int_value((clip.top - m->dy) / m->m22, &top) ||
        !gp_int_value((clip.right - m->dx) / m->m11, &right) ||
        !gp_int_value((clip.bottom - m->dy) / m->m22, &bottom) ||
        (long long)right - left > 2147483647 ||
        (long long)bottom - top > 2147483647)
        return GP_INVALID_PARAMETER;
    *out = (GP_RECT_I){left, top, right - left, bottom - top};
    return GP_OK;
}
typedef struct {
    UINT width, height;
    int stride, format;
    void *pixels;
    ULONG_PTR reserved;
} GP_BITMAP_DATA;
typedef struct {
    GP_BITMAP_DATA *output;
    GP_RECT_I rect;
    UINT flags;
    UINT pixels[1];
} GP_BITMAP_LOCK;

__declspec(dllexport) GpStatus GdipBitmapLockBits(HANDLE image, const GP_RECT_I *rect,
    UINT flags, int format, GP_BITMAP_DATA *data)
{
    GP_IMAGE *bitmap = gp_image(image);
    if (!bitmap || !data || !(flags & 3) || (flags & ~3u) ||
        (format != 0x00022009 && format != 0x0026200a))
        return GP_INVALID_PARAMETER;
    if (bitmap->lock) return GP_OBJECT_BUSY;
    GP_RECT_I area = rect ? *rect : (GP_RECT_I){0, 0, bitmap->width, bitmap->height};
    if (area.x < 0 || area.y < 0 || area.width <= 0 || area.height <= 0 ||
        area.width > bitmap->width - area.x || area.height > bitmap->height - area.y)
        return GP_INVALID_PARAMETER;
    GP_BITMAP_LOCK *lock = gp_alloc(sizeof(*lock) +
        (SIZE_T)area.width * area.height * sizeof(UINT));
    if (!lock) return GP_OUT_OF_MEMORY;
    GP_DIB_SECTION dib;
    if ((flags & 1) && gp_get_dib32(bitmap, &dib)) {
        for (int y = 0; y < area.height; ++y) {
            const DWORD *source = gp_dib32_row(&dib, area.y + y) + area.x;
            for (int x = 0; x < area.width; ++x)
                lock->pixels[(SIZE_T)y * area.width + x] =
                    bitmap->alpha ? source[x] : source[x] | 0xff000000u;
        }
    } else if (flags & 1) {
        HDC dc = CreateCompatibleDC(NULL);
        if (!dc) {
            GlobalFree(lock);
            return GP_OUT_OF_MEMORY;
        }
        SelectObject(dc, bitmap->bitmap);
        for (int y = 0; y < area.height; ++y)
            for (int x = 0; x < area.width; ++x)
                lock->pixels[(SIZE_T)y * area.width + x] = 0xff000000u |
                    gp_color(GetPixel(dc, area.x + x, area.y + y));
        DeleteDC(dc);
    }
    lock->output = data;
    lock->rect = area;
    lock->flags = flags;
    bitmap->lock = lock;
    *data = (GP_BITMAP_DATA){area.width, area.height, area.width * 4, format,
                            lock->pixels, (ULONG_PTR)lock};
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipBitmapUnlockBits(HANDLE image, GP_BITMAP_DATA *data)
{
    GP_IMAGE *bitmap = gp_image(image);
    if (!bitmap || !data || !bitmap->lock) return GP_INVALID_PARAMETER;
    GP_BITMAP_LOCK *lock = bitmap->lock;
    if (lock->output != data || data->reserved != (ULONG_PTR)lock)
        return GP_INVALID_PARAMETER;
    GP_DIB_SECTION dib;
    if ((lock->flags & 2) && gp_get_dib32(bitmap, &dib)) {
        for (int y = 0; y < lock->rect.height; ++y) {
            DWORD *destination = gp_dib32_row(&dib, lock->rect.y + y) + lock->rect.x;
            for (int x = 0; x < lock->rect.width; ++x) {
                DWORD pixel = lock->pixels[(SIZE_T)y * lock->rect.width + x];
                destination[x] = data->format == 0x0026200a ? pixel : pixel | 0xff000000u;
            }
        }
        if (data->format == 0x0026200a) bitmap->alpha = TRUE;
    } else if (lock->flags & 2) {
        HDC dc = CreateCompatibleDC(NULL);
        if (!dc) return GP_OUT_OF_MEMORY;
        SelectObject(dc, bitmap->bitmap);
        for (int y = 0; y < lock->rect.height; ++y)
            for (int x = 0; x < lock->rect.width; ++x)
                SetPixel(dc, lock->rect.x + x, lock->rect.y + y,
                         gp_color(lock->pixels[(SIZE_T)y * lock->rect.width + x]));
        DeleteDC(dc);
    }
    bitmap->lock = NULL;
    data->pixels = NULL;
    data->reserved = 0;
    GlobalFree(lock);
    return GP_OK;
}

__declspec(dllexport) GpStatus GdipImageRotateFlip(HANDLE image, int mode)
{
    GP_IMAGE *bitmap = gp_image(image);
    if (!bitmap || mode < 0 || mode > 7) return GP_INVALID_PARAMETER;
    if (bitmap->lock) return GP_OBJECT_BUSY;
    if (!mode) return GP_OK;
    UINT width = (mode & 1) ? bitmap->height : bitmap->width;
    UINT height = (mode & 1) ? bitmap->width : bitmap->height;
    HBITMAP rotated = CreateCompatibleBitmap(NULL, width, height);
    HDC src = CreateCompatibleDC(NULL), dst = CreateCompatibleDC(NULL);
    if (!rotated || !src || !dst) {
        if (rotated) DeleteObject(rotated);
        if (src) DeleteDC(src);
        if (dst) DeleteDC(dst);
        return GP_OUT_OF_MEMORY;
    }
    SelectObject(src, bitmap->bitmap);
    SelectObject(dst, rotated);
    for (int y = 0; y < bitmap->height; ++y) {
        for (int x = 0; x < bitmap->width; ++x) {
            int dx, dy;
            switch (mode & 3) {
            case 1: dx = bitmap->height - 1 - y; dy = x; break;
            case 2: dx = bitmap->width - 1 - x; dy = bitmap->height - 1 - y; break;
            case 3: dx = y; dy = bitmap->width - 1 - x; break;
            default: dx = x; dy = y; break;
            }
            if (mode & 4) dx = width - 1 - dx;
            SetPixel(dst, dx, dy, GetPixel(src, x, y));
        }
    }
    DeleteDC(src);
    DeleteDC(dst);
    if (bitmap->owns_bitmap && !DeleteObject(bitmap->bitmap)) {
        DeleteObject(rotated);
        return GP_OBJECT_BUSY;
    }
    bitmap->bitmap = rotated;
    bitmap->width = width;
    bitmap->height = height;
    bitmap->owns_bitmap = TRUE;
    return GP_OK;
}

#define GP_ENTRY __declspec(dllexport) GpStatus
GP_ENTRY GdipSetClipRectI(HANDLE g,int x,int y,int w,int h,int mode)
{
    return GdipSetClipRect(g,x,y,w,h,mode);
}

__declspec(dllimport) HBITMAP CreateDIBitmap(HDC dc, const void *header,
    DWORD flags, const void *bits, const void *info, UINT usage);

GP_ENTRY GdipCreateBitmapFromGdiDib(const void *info, const void *bits, HANDLE *out)
{
    if (!out) return GP_INVALID_PARAMETER;
    *out = NULL;
    const struct {
        DWORD size;
        LONG width, height;
        WORD planes, depth;
        DWORD compression;
    } *header = info;
    if (!header || !bits || header->size < 40 || header->width <= 0 ||
        !header->height || header->height == (-2147483647 - 1) ||
        header->planes != 1 || header->compression)
        return GP_INVALID_PARAMETER;
    int height = header->height < 0 ? -header->height : header->height;
    if (header->depth == 24 || header->depth == 32) {
        /* Wine passes a signed stride to Scan0 to normalize DIB orientation. */
        long long pitch = ((long long)header->width * (header->depth / 8) + 3) & ~3LL;
        if (pitch > 2147483647) return GP_INVALID_PARAMETER;
        int stride = (int)pitch;
        const BYTE *first = bits;
        if (header->height > 0) {
            first += (SIZE_T)(height - 1) * stride;
            stride = -stride;
        }
        int format = header->depth == 24 ? 0x00021808 : 0x00022009;
        return GdipCreateBitmapFromScan0(header->width, height, stride, format, first, out);
    }
    if (header->depth != 8) return GP_NOT_IMPLEMENTED;
    HBITMAP bitmap = CreateDIBitmap(NULL, info, 4 /* CBM_INIT */, bits, info, 0);
    if (!bitmap) return GP_GENERIC_ERROR;
    GP_IMAGE *image = gp_alloc(sizeof(*image));
    if (!image) {
        DeleteObject(bitmap);
        return GP_OUT_OF_MEMORY;
    }
    *image = (GP_IMAGE){.type = GP_IMAGE_BITMAP, .bitmap = bitmap, .owns_bitmap = TRUE,
                       .width = header->width, .height = height};
    *out = image;
    return GP_OK;
}

GP_ENTRY GdipBitmapSetPixel(HANDLE image,int x,int y,UINT argb)
{
    GP_IMAGE *im=gp_image(image);
    if(!im || (UINT)x>=(UINT)im->width || (UINT)y>=(UINT)im->height)
        return GP_INVALID_PARAMETER;
    GP_DIB_SECTION dib;
    if (gp_get_dib32(im, &dib)) {
        gp_dib32_row(&dib, y)[x] = im->alpha ? argb : argb | 0xff000000u;
        return GP_OK;
    }
    HDC dc=CreateCompatibleDC(NULL);
    if(!dc) return GP_OUT_OF_MEMORY;
    HGDIOBJ old=SelectObject(dc,im->bitmap);
    COLORREF result=SetPixel(dc,x,y,gp_color(argb));
    if(old) SelectObject(dc,old);
    DeleteDC(dc);
    return result==(COLORREF)-1 ? GP_GENERIC_ERROR : GP_OK;
}

GP_ENTRY GdipCloneMatrix(const GP_MATRIX *m,GP_MATRIX **out)
{
    if(!m) return GP_INVALID_PARAMETER;
    return GdipCreateMatrix2(m->m11,m->m12,m->m21,m->m22,m->dx,m->dy,out);
}

GP_ENTRY GdipSetMatrixElements(GP_MATRIX *m,float a,float b,float c,float d,float x,float y)
{
    if(!m) return GP_INVALID_PARAMETER;
    *m=(GP_MATRIX){a,b,c,d,x,y};
    return GP_OK;
}

GP_ENTRY GdipGetMatrixElements(const GP_MATRIX *m,float *v)
{
    if(!m || !v) return GP_INVALID_PARAMETER;
    v[0]=m->m11; v[1]=m->m12; v[2]=m->m21; v[3]=m->m22;
    v[4]=m->dx; v[5]=m->dy;
    return GP_OK;
}

GP_ENTRY GdipIsMatrixIdentity(const GP_MATRIX *m,BOOL *out)
{
    if(!m || !out) return GP_INVALID_PARAMETER;
    *out=m->m11==1 && m->m22==1 && !m->m12 && !m->m21 && !m->dx && !m->dy;
    return GP_OK;
}

GP_ENTRY GdipMultiplyMatrix(GP_MATRIX *m,const GP_MATRIX *other,int order)
{
    if(!m || !other || (UINT)order>1) return GP_INVALID_PARAMETER;
    GP_MATRIX a=order?*m:*other,b=order?*other:*m;
    return GdipSetMatrixElements(m,
        a.m11*b.m11+a.m12*b.m21,a.m11*b.m12+a.m12*b.m22,
        a.m21*b.m11+a.m22*b.m21,a.m21*b.m12+a.m22*b.m22,
        a.dx*b.m11+a.dy*b.m21+b.dx,a.dx*b.m12+a.dy*b.m22+b.dy);
}

GP_ENTRY GdipTranslateMatrix(GP_MATRIX *m,float x,float y,int order)
{ return GdipMultiplyMatrix(m,&(GP_MATRIX){1,0,0,1,x,y},order); }
GP_ENTRY GdipScaleMatrix(GP_MATRIX *m,float x,float y,int order)
{ return GdipMultiplyMatrix(m,&(GP_MATRIX){x,0,0,y,0,0},order); }
GP_ENTRY GdipRotateMatrix(GP_MATRIX *m,float degrees,int order)
{
    double angle=degrees*0.017453292519943295;
    float c=cos(angle),s=sin(angle);
    return GdipMultiplyMatrix(m,&(GP_MATRIX){c,s,-s,c,0,0},order);
}

typedef struct {float x,y;} GP_XY;
GP_ENTRY GdipTransformMatrixPoints(const GP_MATRIX *m,GP_XY *p,int n)
{
    if(!m || !p || n<=0) return GP_INVALID_PARAMETER;
    for(int i=0;i<n;i++){
        float x=p[i].x,y=p[i].y;
        p[i]=(GP_XY){x*m->m11+y*m->m21+m->dx,x*m->m12+y*m->m22+m->dy};
    }
    return GP_OK;
}

GP_ENTRY GdipVectorTransformMatrixPoints(const GP_MATRIX *m,GP_XY *p,int n)
{
    if(!m) return GP_INVALID_PARAMETER;
    GP_MATRIX linear=*m;
    linear.dx=linear.dy=0;
    return GdipTransformMatrixPoints(&linear,p,n);
}

GP_ENTRY GdipTransformMatrixPointsI(const GP_MATRIX *m,POINT *p,int n)
{
    if(!m || !p || n<=0) return GP_INVALID_PARAMETER;
    for(int i=0;i<n;i++){
        GP_XY v={p[i].x,p[i].y};
        GdipTransformMatrixPoints(m,&v,1);
        if(!gp_int_value(v.x+(v.x<0?-0.5f:0.5f),&p[i].x) ||
           !gp_int_value(v.y+(v.y<0?-0.5f:0.5f),&p[i].y)) return GP_INVALID_PARAMETER;
    }
    return GP_OK;
}

GP_ENTRY GdipCreatePen2(GP_BRUSH *brush,float width,int unit,HANDLE *out)
{
    if(!brush) return GP_INVALID_PARAMETER;
    return GdipCreatePen1(0xff000000u|gp_color(brush->color),width,unit,out);
}

GP_ENTRY GdipCreateTexture(HANDLE image,int wrap,HANDLE *out);
GP_ENTRY GdipCloneBrush(GP_BRUSH *brush,HANDLE *out)
{
    if(!brush) return GP_INVALID_PARAMETER;
    if(brush->texture){
        int status=GdipCreateTexture(brush->texture,brush->wrap,out);
        if(!status) ((GP_BRUSH *)*out)->matrix=brush->matrix;
        return status;
    }
    return GdipCreateSolidFill(0xff000000u|gp_color(brush->color),out);
}

__declspec(dllimport) HRGN CreatePolygonRgn(const POINT *,int,int);
__declspec(dllimport) BOOL FillRgn(HDC,HRGN,HBRUSH);

typedef struct { POINT *points; int count,capacity,fill; } GP_POLY_PATH;

GP_ENTRY GdipCreatePath(int fill,GP_POLY_PATH **out)
{
    if(!out || (UINT)fill>1) return GP_INVALID_PARAMETER;
    *out=gp_alloc(sizeof(**out));
    if(!*out) return GP_OUT_OF_MEMORY;
    (*out)->fill=fill;
    return GP_OK;
}
GP_ENTRY GdipDeletePath(GP_POLY_PATH *p)
{
    if(!p) return GP_INVALID_PARAMETER;
    GdipFree(p->points);
    GdipFree(p);
    return GP_OK;
}
GP_ENTRY GdipAddPathLine2I(GP_POLY_PATH *p,const POINT *v,int n)
{
    if(!p || !v || n<1 || n>0x3fffffff-p->count) return GP_INVALID_PARAMETER;
    if(p->count && p->points[p->count-1].x==v->x && p->points[p->count-1].y==v->y){
        ++v; --n;
    }
    if(p->count+n>p->capacity){
        int cap=p->count+n+(p->count+n)/2;
        POINT *next=gp_alloc(sizeof(POINT)*cap);
        if(!next) return GP_OUT_OF_MEMORY;
        for(int i=0;i<p->count;i++) next[i]=p->points[i];
        GdipFree(p->points);
        p->points=next; p->capacity=cap;
    }
    for(int i=0;i<n;i++) p->points[p->count++]=v[i];
    return GP_OK;
}
GP_ENTRY GdipAddPathLineI(GP_POLY_PATH *p,int a,int b,int c,int d)
{ return GdipAddPathLine2I(p,(POINT[]){{a,b},{c,d}},2); }

GP_ENTRY GdipClonePath(const GP_POLY_PATH *p,GP_POLY_PATH **out)
{
    if(!p) return GP_INVALID_PARAMETER;
    int status=GdipCreatePath(p->fill,out);
    if(status || !p->count) return status;
    status=GdipAddPathLine2I(*out,p->points,p->count);
    if(status){ GdipDeletePath(*out); *out=NULL; }
    return status;
}
GP_ENTRY GdipGetPointCount(const GP_POLY_PATH *p,int *out)
{
    if(!p || !out) return GP_INVALID_PARAMETER;
    *out=p->count;
    return GP_OK;
}
GP_ENTRY GdipGetPathPointsI(const GP_POLY_PATH *p,POINT *out,int n)
{
    if(!p || !out || n<p->count) return GP_INVALID_PARAMETER;
    for(int i=0;i<p->count;i++) out[i]=p->points[i];
    return GP_OK;
}

/* Store flattened curves so GDI can use the same vertices for strokes and fills. */
GP_ENTRY GdipAddPathBezierI(GP_POLY_PATH *p,int x,int y,int a,int b,int c,int d,int u,int v)
{
    POINT pts[33];
    for(int i=0;i<=32;i++){
        double t=i/32.0,s=1-t;
        pts[i]=(POINT){s*s*s*x+3*s*s*t*a+3*s*t*t*c+t*t*t*u,
                       s*s*s*y+3*s*s*t*b+3*s*t*t*d+t*t*t*v};
    }
    return GdipAddPathLine2I(p,pts,33);
}
GP_ENTRY GdipAddPathArcI(GP_POLY_PATH *p,int x,int y,int w,int h,float start,float sweep)
{
    if(w<=0 || h<=0 || !(start>=-1e9 && start<=1e9) || sweep!=sweep)
        return GP_INVALID_PARAMETER;
    if(sweep>360) sweep=360;
    if(sweep< -360) sweep=-360;
    POINT pts[73];
    int n=1+(int)((sweep<0?-sweep:sweep)/5);
    if(n>72) n=72;
    for(int i=0;i<=n;i++){
        double t=(start+sweep*i/n)*0.017453292519943295;
        if(!gp_int_value(x+w*(1+cos(t))*0.5,&pts[i].x) ||
           !gp_int_value(y+h*(1+sin(t))*0.5,&pts[i].y)) return GP_INVALID_PARAMETER;
    }
    if(sweep==360 || sweep==-360) pts[n]=pts[0];
    return GdipAddPathLine2I(p,pts,n+1);
}
GP_ENTRY GdipAddPathEllipseI(GP_POLY_PATH *p,int x,int y,int w,int h)
{ return GdipAddPathArcI(p,x,y,w,h,0,360); }

GP_ENTRY GdipFlattenPath(GP_POLY_PATH *p,const GP_MATRIX *m,float flatness)
{
    if(!p || flatness<0) return GP_INVALID_PARAMETER;
    return m && p->count ? GdipTransformMatrixPointsI(m,p->points,p->count) : GP_OK;
}

static int gp_poly(HANDLE graphics,GP_PEN *pen,GP_BRUSH *brush,const POINT *v,int n,BOOL close,int fill)
{
    GP_GRAPHICS *g=gp_graphics(graphics);
    if(!g || !v || (!pen && !brush) || n<(close?3:2) || n>0x3fffffff)
        return GP_INVALID_PARAMETER;
    POINT *pts=gp_alloc(sizeof(POINT)*(n+1));
    if(!pts) return GP_OUT_OF_MEMORY;
    for(int i=0;i<n;i++) pts[i]=v[i];
    int status=GdipTransformMatrixPointsI(&g->state.transform,pts,n);
    if(!status && brush){
        HRGN r=CreatePolygonRgn(pts,n,fill+1);
        if(!r || !FillRgn(g->hdc,r,brush->brush)) status=GP_GENERIC_ERROR;
        if(r) DeleteObject(r);
    }else if(!status){
        pts[n]=pts[0];
        HGDIOBJ old=SelectObject(g->hdc,pen->pen);
        if(!Polyline(g->hdc,pts,n+!!close)) status=GP_GENERIC_ERROR;
        if(old) SelectObject(g->hdc,old);
    }
    GdipFree(pts);
    return status;
}
GP_ENTRY GdipDrawLinesI(HANDLE g,GP_PEN *pen,const POINT *v,int n)
{ return gp_poly(g,pen,NULL,v,n,FALSE,0); }
GP_ENTRY GdipDrawPolygonI(HANDLE g,GP_PEN *pen,const POINT *v,int n)
{ return gp_poly(g,pen,NULL,v,n,TRUE,0); }
GP_ENTRY GdipFillPolygonI(HANDLE g,GP_BRUSH *b,const POINT *v,int n,int fill)
{ return gp_poly(g,NULL,b,v,n,TRUE,fill); }
GP_ENTRY GdipDrawPath(HANDLE g,GP_PEN *pen,const GP_POLY_PATH *p)
{ return p ? GdipDrawLinesI(g,pen,p->points,p->count) : GP_INVALID_PARAMETER; }

static int gp_wrap_region(HRGN r,GP_REGION **out)
{
    if(!r) return GP_OUT_OF_MEMORY;
    *out=gp_alloc(sizeof(**out));
    if(!*out){ DeleteObject(r); return GP_OUT_OF_MEMORY; }
    (*out)->handle=r;
    return GP_OK;
}
GP_ENTRY GdipCreateRegionPath(const GP_POLY_PATH *p,GP_REGION **out)
{
    if(!p || !out || p->count<3) return GP_INVALID_PARAMETER;
    return gp_wrap_region(CreatePolygonRgn(p->points,p->count,p->fill+1),out);
}
GP_ENTRY GdipCreateRegionRectI(const GP_RECT_I *r,GP_REGION **out)
{
    if(!r || !out || r->width<0 || r->height<0 ||
       r->x>2147483647-r->width || r->y>2147483647-r->height) return GP_INVALID_PARAMETER;
    return gp_wrap_region(CreateRectRgn(r->x,r->y,r->x+r->width,r->y+r->height),out);
}
GP_ENTRY GdipGetRegionBoundsI(const GP_REGION *r,HANDLE graphics,GP_RECT_I *out)
{
    if(!r || !out || !gp_graphics(graphics)) return GP_INVALID_PARAMETER;
    RECT b;
    if(r->infinite) b=(RECT){-4194304,-4194304,4194304,4194304};
    else if(!GetRgnBox(r->handle,&b)) return GP_GENERIC_ERROR;
    *out=(GP_RECT_I){b.left,b.top,b.right-b.left,b.bottom-b.top};
    return GP_OK;
}
GP_ENTRY GdipFillRegion(HANDLE graphics,GP_BRUSH *b,const GP_REGION *r)
{
    GP_GRAPHICS *g=gp_graphics(graphics);
    if(!g || !b || !r) return GP_INVALID_PARAMETER;
    if(r->infinite) return GdipGraphicsClear(graphics,0xff000000u|gp_color(b->color));
    return FillRgn(g->hdc,r->handle,b->brush)?GP_OK:GP_GENERIC_ERROR;
}

GP_ENTRY GdipCreateTexture(HANDLE image,int wrap,HANDLE *out)
{
    if(!out || (UINT)wrap>4 || !gp_image(image)) return GP_INVALID_PARAMETER;
    GP_BRUSH *b=gp_alloc(sizeof(*b));
    if(!b) return GP_OUT_OF_MEMORY;
    int status=GdipCloneImage(image,&b->texture);
    if(status){ GdipFree(b); return status; }
    b->brush=CreatePatternBrush(gp_image(b->texture)->bitmap);
    if(!b->brush){ GdipDeleteBrush(b); return GP_OUT_OF_MEMORY; }
    UINT color;
    if(!GdipBitmapGetPixel(image,0,0,&color)) b->color=gp_color(color);
    b->matrix=gp_identity;
    b->wrap=wrap;
    *out=b;
    return GP_OK;
}
GP_ENTRY GdipGetTextureImage(GP_BRUSH *b,HANDLE *out)
{ return b && b->texture ? GdipCloneImage(b->texture,out) : GP_INVALID_PARAMETER; }
GP_ENTRY GdipSetTextureWrapMode(GP_BRUSH *b,int mode)
{
    if(!b || !b->texture || (UINT)mode>4) return GP_INVALID_PARAMETER;
    b->wrap=mode;
    return GP_OK;
}
GP_ENTRY GdipGetTextureWrapMode(GP_BRUSH *b,int *mode)
{
    if(!b || !b->texture || !mode) return GP_INVALID_PARAMETER;
    *mode=b->wrap;
    return GP_OK;
}
GP_ENTRY GdipSetTextureTransform(GP_BRUSH *b,const GP_MATRIX *m)
{
    if(!b || !b->texture || !m) return GP_INVALID_PARAMETER;
    b->matrix=*m;
    return GP_OK;
}
GP_ENTRY GdipTranslateTextureTransform(GP_BRUSH *b,float x,float y,int order)
{ return b && b->texture ? GdipTranslateMatrix(&b->matrix,x,y,order) : GP_INVALID_PARAMETER; }

GP_ENTRY GdipSetPenStartCap(GP_PEN *p,int cap)
{
    if(!p) return GP_INVALID_PARAMETER;
    p->start_cap=cap;
    return GP_OK;
}
GP_ENTRY GdipSetPenEndCap(GP_PEN *p,int cap)
{
    if(!p) return GP_INVALID_PARAMETER;
    p->end_cap=cap;
    return GP_OK;
}
GP_ENTRY GdipSetPenLineJoin(GP_PEN *p,int join)
{
    if(!p || (UINT)join>3) return GP_INVALID_PARAMETER;
    p->join=join;
    return GP_OK;
}
GP_ENTRY GdipBitmapSetResolution(HANDLE image,float x,float y)
{
    GP_IMAGE *im=gp_image(image);
    if(!im || !(x>0 && y>0)) return GP_INVALID_PARAMETER;
    im->dpi_x=x; im->dpi_y=y;
    return GP_OK;
}
typedef struct { UINT id,size; unsigned short type; const BYTE *value; } GP_PROPERTY;
GP_ENTRY GdipSetPropertyItem(HANDLE image,const GP_PROPERTY *item)
{
    GP_IMAGE *im=gp_image(image);
    if(!im || !item || !item->value || !item->size) return GP_INVALID_PARAMETER;
    GP_TAG *tag=gp_alloc(sizeof(*tag)+item->size);
    if(!tag) return GP_OUT_OF_MEMORY;
    tag->id=item->id; tag->size=item->size; tag->type=item->type;
    for(UINT i=0;i<item->size;i++) tag->data[i]=item->value[i];
    GP_TAG **link=&im->tags;
    while(*link && (*link)->id!=tag->id) link=&(*link)->next;
    if(*link){ tag->next=(*link)->next; GdipFree(*link); }
    *link=tag;
    return GP_OK;
}

GP_ENTRY GdipDrawImagePointsI(HANDLE graphics,HANDLE image,const POINT *points,int n)
{
    GP_GRAPHICS *g=gp_graphics(graphics);
    GP_IMAGE *im = gp_image(image);
    if (!g || !im || !points || n != 3) return GP_INVALID_PARAMETER;
    if (g->borrowed_dc) return GP_OBJECT_BUSY;
    POINT v[3]={points[0],points[1],points[2]};
    int status=GdipTransformMatrixPointsI(&g->state.transform,v,3);
    if(status) return status;
    if(v[0].y!=v[1].y || v[0].x!=v[2].x) return GP_NOT_IMPLEMENTED;
    long long w=(long long)v[1].x-v[0].x,h=(long long)v[2].y-v[0].y;
    if(w<=0 || h<=0 || w>4096 || h>4096) return GP_INVALID_PARAMETER;
    RECT target = {v[0].x, v[0].y, v[1].x, v[2].y};
    return gp_draw_device_image(g, im, target, 0, 0, im->width, im->height, NULL);
}

GP_ENTRY GdipSetImageAttributesColorMatrix(GP_IMAGE_ATTRIBUTES *a,int type,BOOL enable,
                                          const float *matrix,const float *gray,int flags)
{
    if(!a || (UINT)type>=5 || (enable && !matrix)) return GP_INVALID_PARAMETER;
    if(enable && flags) return GP_NOT_IMPLEMENTED;
    a->use_matrix[type]=enable;
    if(enable) for(int i=0;i<25;i++) a->matrix[type][i]=matrix[i];
    return GP_OK;
}
