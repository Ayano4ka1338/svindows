#include "User32IconDib.inc"
typedef struct {
    HICON Handle;
    HINSTANCE Instance;
    HANDLE Group;
    UINT_PTR Resource;
    HBITMAP Color, Mask;
    DWORD HotX, HotY;
    BOOL Icon;
    int Width, Height; /* Default draw size for resource-backed copies. */
} SV_USER_ICON;
static SV_USER_ICON g_user_icons[256];
USER32_API HANDLE CopyImage(HANDLE, UINT, int, int, UINT);

USER32_API HICON CopyIcon(HICON source)
{
    return (HICON)CopyImage(source, 1 /* IMAGE_ICON */, 0, 0, 0);
}

static HICON load_icon_resource(HINSTANCE instance, const WCHAR *name, BOOL shared)
{
    if (!name) return NULL;
    UINT_PTR key = (UINT_PTR)name;
    HANDLE group = 0;
    if (!instance) {
        if (key < 32512 || key > 32518) return NULL;
    } else {
        group = FindResourceW(instance, name, MAKEINTRESOURCEW(14));
        if (!group || SizeofResource(instance, group) < 6) return NULL;
        key = (UINT_PTR)group;
    }
    HICON icon = (HICON)(UINT_PTR)SvNtUserCreateIconHandle(instance, key, shared);
    if (!icon) return NULL;
    SV_USER_ICON *free_slot = 0;
    for (unsigned i = 0; i < 256; ++i) {
        if (g_user_icons[i].Handle == icon) return icon;
        if (!g_user_icons[i].Handle && !free_slot) free_slot = &g_user_icons[i];
    }
    if (free_slot) *free_slot = (SV_USER_ICON){
        .Handle = icon, .Instance = instance, .Group = group,
        .Resource = key, .Icon = TRUE
    };
    return icon;
}

USER32_API HICON LoadIconW(HINSTANCE instance, const WCHAR *name)
{ return load_icon_resource(instance, name, TRUE); }

USER32_API BOOL DestroyIcon(HICON icon)
{
    if (icon && SvNtUserDestroyIcon(icon)) {
        for (unsigned i = 0; i < 256; ++i)
            if (g_user_icons[i].Handle == icon) {
                if (g_user_icons[i].Color) DeleteObject(g_user_icons[i].Color);
                if (g_user_icons[i].Mask) DeleteObject(g_user_icons[i].Mask);
                g_user_icons[i] = (SV_USER_ICON){0};
            }
        return TRUE;
    }
    SetLastError(1402);
    return FALSE;
}

__declspec(dllimport) UINT64 SvNtUserIconPixels(HICON, void *, BOOL);
USER32_API HBITMAP SvUserIconToBitmap(HICON, int, int, COLORREF);

static void publish_class_icon(HICON icon)
{
    if (!icon) return;
    HBITMAP image = SvUserIconToBitmap(icon,32,32,GetSysColor(5));
    BITMAP bm;
    if (image && GetObjectW(image,sizeof(bm),&bm)==sizeof(bm) &&
        bm.bmBits && bm.bmBitsPixel==32 && bm.bmWidthBytes==128 && bm.bmHeight==32)
        SvNtUserIconPixels(icon,bm.bmBits,TRUE);
    if (image) DeleteObject(image);
}

static HBITMAP read_icon_pixels(HICON icon, int width, int height)
{
    struct { DWORD Size; LONG Width, Height; WORD Planes, Bits;
        DWORD Compression, Bytes; LONG X, Y; DWORD Used, Important;
    } info = {40,32,-32,1,32,0,0,0,0,0,0};
    void *bits = NULL;
    HBITMAP bitmap = CreateDIBSection(NULL,&info,0,&bits,NULL,0);
    if (!bitmap) return NULL;
    if (bits && SvNtUserIconPixels(icon,bits,FALSE)) {
        if (width==32 && height==32) return bitmap;
        HBITMAP scaled = CopyImage(bitmap,0,width,height,0);
        DeleteObject(bitmap);
        return scaled;
    }
    DeleteObject(bitmap);
    return NULL;
}

static HICON copy_icon_handle(HICON icon, int width, int height, BOOL reuse)
{
    const SV_USER_ICON *source = NULL;
    SV_USER_ICON *free_slot = NULL;
    for (UINT i = 0; i < 256; ++i) {
        if (g_user_icons[i].Handle == icon) source = &g_user_icons[i];
        if (!g_user_icons[i].Handle && !free_slot) free_slot = &g_user_icons[i];
    }
    if (!source) {
        if (!free_slot) return NULL;
        HBITMAP image = read_icon_pixels(icon,width ? width : 32,height ? height : 32);
        if (!image) return NULL;
        HICON copy = (HICON)(UINT_PTR)SvNtUserCreateIconHandle(NULL,(UINT_PTR)image,FALSE);
        if (!copy) { DeleteObject(image); return NULL; }
        *free_slot = (SV_USER_ICON){.Handle=copy, .Color=image, .Icon=TRUE};
        return copy;
    }
    BITMAP bm;
    BOOL bitmap = source->Color && GetObjectW(source->Color,sizeof(bm),&bm)==sizeof(bm);
    int old_w = bitmap ? bm.bmWidth : source->Width ? source->Width : 32;
    int old_h = bitmap ? bm.bmHeight : source->Height ? source->Height : 32;
    if (!width) width = old_w;
    if (!height) height = old_h;
    if (reuse && width == old_w && height == old_h) return icon;
    if (!free_slot) return NULL;
    HBITMAP color = source->Color ? CopyImage(source->Color, 0, width, height, 0) : NULL;
    HBITMAP mask = source->Mask ? CopyImage(source->Mask, 0, width, height, 0) : NULL;
    if ((source->Color && !color) || (source->Mask && !mask)) {
        if (color) DeleteObject(color);
        if (mask) DeleteObject(mask);
        return NULL;
    }
    HICON copy = (HICON)(UINT_PTR)SvNtUserCreateIconHandle(source->Instance,
                                                          source->Resource, FALSE);
    if (copy) {
        *free_slot = *source;
        free_slot->Handle = copy;
        free_slot->Width = width;
        free_slot->Height = height;
        free_slot->Color = color;
        free_slot->Mask = mask;
    } else {
        if (color) DeleteObject(color);
        if (mask) DeleteObject(mask);
    }
    return copy;
}

USER32_API BOOL SvUserIconHasAlpha(HICON icon)
{
    for (unsigned i=0; icon && i<256; ++i)
        if (g_user_icons[i].Handle==icon) return g_user_icons[i].Group != NULL;
    return FALSE;
}

/* Internal bridge: image lists own a rendered bitmap, never the source icon. */
USER32_API HBITMAP SvUserIconToBitmap(HICON icon, int width, int height, COLORREF background)
{
    SV_USER_ICON *source = 0;
    for (unsigned i = 0; i < 256; ++i)
        if (g_user_icons[i].Handle == icon) source = &g_user_icons[i];
    if (!icon || width <= 0 || width > 256 || height <= 0 || height > 256) return 0;
    if (!source) return read_icon_pixels(icon,width,height);
    if (source->Color)
        return CopyImage(source->Color, 0, width, height, 0);
    if (!source->Group) return 0;
    const unsigned char *group = LockResource(LoadResource(source->Instance, source->Group));
    DWORD size = SizeofResource(source->Instance, source->Group);
    if (!group || size < 6 || icon_u16(group) || icon_u16(group + 2) != 1) return 0;
    unsigned count = icon_u16(group + 4);
    if (!count || count > (size - 6) / 14) return 0;
    const unsigned char *best = 0;
    DWORD best_size = 0;
    unsigned best_score = ~0u;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned char *entry = group + 6 + i * 14;
        unsigned w = entry[0] ? entry[0] : 256, h = entry[1] ? entry[1] : 256;
        unsigned score = (w > (unsigned)width ? w - width : width - w) +
                         (h > (unsigned)height ? h - height : height - h);
        HANDLE resource = FindResourceW(source->Instance,
            MAKEINTRESOURCEW(icon_u16(entry + 12)), MAKEINTRESOURCEW(3));
        if (!resource) continue;
        DWORD bytes = SizeofResource(source->Instance, resource);
        const unsigned char *data = LockResource(LoadResource(source->Instance, resource));
        if (!data || bytes < 40 || icon_u32(data) < 40 || icon_u32(data) > bytes) continue;
        if (score < best_score || (score == best_score && best &&
            icon_u16(data + 14) > icon_u16(best + 14))) {
            best = data; best_size = bytes; best_score = score;
        }
    }
    if (!best) return 0;
    struct { DWORD Size; LONG Width, Height; WORD Planes, Bits;
        DWORD Compression, Bytes; LONG X, Y; DWORD Used, Important;
    } info = {40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0};
    void *pixels = 0;
    HBITMAP bitmap = CreateDIBSection(0, &info, 0, &pixels, 0, 0);
    if (!bitmap) return 0;
    if (!sv_icon_dib(best, best_size, width, height, background, pixels)) {
        DeleteObject(bitmap); return 0;
    }
    return bitmap;
}

typedef struct {
    BOOL Icon;
    DWORD HotX, HotY;
    HBITMAP Mask, Color;
} SV_ICON_INFO;

USER32_API HICON CreateIconIndirect(const SV_ICON_INFO *info)
{
    if (!info || !info->Mask) { SetLastError(87); return NULL; }
    if (!info->Color) { SetLastError(50); return NULL; }
    SV_USER_ICON *slot = NULL;
    for (UINT i = 0; i < 256; ++i)
        if (!g_user_icons[i].Handle) { slot = &g_user_icons[i]; break; }
    if (!slot) return NULL;
    HBITMAP color = CopyImage(info->Color, 0, 0, 0, 0);
    HBITMAP mask = CopyImage(info->Mask, 0, 0, 0, 0);
    HICON icon = NULL;
    if (color && mask)
        icon = (HICON)(UINT_PTR)SvNtUserCreateIconHandle(NULL, (UINT_PTR)color, FALSE);
    if (!icon) {
        if (color) DeleteObject(color);
        if (mask) DeleteObject(mask);
        return NULL;
    }
    *slot = (SV_USER_ICON){.Handle = icon, .Resource = (UINT_PTR)color,
                           .Color = color, .Mask = mask, .HotX = info->HotX,
                           .HotY = info->HotY, .Icon = info->Icon};
    return icon;
}

USER32_API BOOL GetIconInfo(HICON icon, SV_ICON_INFO *info)
{
    if (!icon || !info) { SetLastError(87); return FALSE; }
    for (UINT i = 0; i < 256; ++i) {
        const SV_USER_ICON *source = &g_user_icons[i];
        if (source->Handle != icon) continue;
        if (!source->Color || !source->Mask) { SetLastError(50); return FALSE; }
        HBITMAP color = CopyImage(source->Color, 0, 0, 0, 0);
        HBITMAP mask = CopyImage(source->Mask, 0, 0, 0, 0);
        if (color && mask) {
            *info = (SV_ICON_INFO){source->Icon, source->HotX, source->HotY,
                                   mask, color};
            return TRUE;
        }
        if (color) DeleteObject(color);
        if (mask) DeleteObject(mask);
        return FALSE;
    }
    SetLastError(1402);
    return FALSE;
}

static BOOL sv_icon_bitmap_equal(HBITMAP left, HBITMAP right)
{
    if (left == right) return TRUE;
    BITMAP a, b;
    if (GetObjectW(left, sizeof(a), &a) != sizeof(a) ||
        GetObjectW(right, sizeof(b), &b) != sizeof(b) ||
        !a.bmBits || !b.bmBits || a.bmWidth != b.bmWidth ||
        a.bmHeight <= 0 || a.bmHeight != b.bmHeight ||
        a.bmWidthBytes <= 0 || a.bmWidthBytes != b.bmWidthBytes ||
        a.bmBitsPixel != b.bmBitsPixel)
        return FALSE;
    UINT_PTR size = (UINT_PTR)a.bmWidthBytes * a.bmHeight;
    const BYTE *first = a.bmBits, *second = b.bmBits;
    for (UINT_PTR i = 0; i < size; ++i)
        if (first[i] != second[i]) return FALSE;
    return TRUE;
}

USER32_API BOOL SvUserIconsEqual(HICON left, HICON right)
{
    if (left == right) return TRUE;
    if (!left || !right) return FALSE;
    const SV_USER_ICON *first = NULL, *second = NULL;
    for (UINT i = 0; i < 256; ++i) {
        if (g_user_icons[i].Handle == left) first = &g_user_icons[i];
        if (g_user_icons[i].Handle == right) second = &g_user_icons[i];
    }
    if (!first || !second || first->Icon != second->Icon ||
        first->HotX != second->HotX || first->HotY != second->HotY)
        return FALSE;
    if (!first->Color && !second->Color)
        return first->Instance == second->Instance && first->Resource == second->Resource;
    return sv_icon_bitmap_equal(first->Color, second->Color) &&
           sv_icon_bitmap_equal(first->Mask, second->Mask);
}

__declspec(dllimport) BOOL GdiTransparentBlt(HDC, int, int, int, int, HDC,
                                             int, int, int, int, COLORREF);
__declspec(dllimport) COLORREF GetPixel(HDC, int, int);

USER32_API BOOL DrawIconEx(HDC dc, int x, int y, HICON icon, int width, int height,
                           UINT step, HBRUSH background, UINT flags)
{
    if (!dc || !icon || width < 0 || height < 0 || step || background ||
        !(flags & 3u) || (flags & ~0x1bu)) return FALSE;
    const SV_USER_ICON *source = NULL;
    for (UINT i = 0; i < 256; ++i)
        if (g_user_icons[i].Handle == icon) { source = &g_user_icons[i]; break; }
    if (!source) return FALSE;
    BITMAP original;
    BOOL sized = source->Color &&
        GetObjectW(source->Color, sizeof(original), &original) == sizeof(original);
    if (!width) width = sized ? original.bmWidth : source->Width ? source->Width : 32;
    if (!height) height = sized ? original.bmHeight : source->Height ? source->Height : 32;
    if (width > 256 || height > 256) return FALSE;

    const COLORREF key = 0x00ff00ff;
    BOOL blend = (flags & 3)==3 && source->Group;
    HBITMAP bitmap = SvUserIconToBitmap(icon,width,height,blend ? 0xffffffffu : key);
    HDC input = CreateCompatibleDC(NULL), mask_dc = NULL;
    HBITMAP mask = NULL;
    BOOL result = FALSE;
    if (bitmap && input) {
        SelectObject(input, bitmap);
        if ((flags & 1) && source->Mask) {
            mask = CopyImage(source->Mask, 0, width, height, 0);
            mask_dc = CreateCompatibleDC(NULL);
            if (!mask || !mask_dc) goto cleanup;
            SelectObject(mask_dc, mask);
            if (flags & 2) {
                for (int row = 0; row < height; ++row)
                    for (int col = 0; col < width; ++col)
                        if (GetPixel(mask_dc, col, row) == 0x00ffffff)
                            SetPixel(input, col, row, key);
            }
        }
        if (blend)
            result = GdiAlphaBlend(dc,x,y,width,height,input,0,0,width,height,0x01ff0000);
        else if ((flags & 3) == 3)
            result = GdiTransparentBlt(dc, x, y, width, height, input,
                                       0, 0, width, height, key);
        else if (flags & 2)
            result = BitBlt(dc, x, y, width, height, input, 0, 0, SRCCOPY);
        else if (mask_dc)
            result = BitBlt(dc, x, y, width, height, mask_dc, 0, 0, SRCCOPY);
    }
cleanup:
    if (input) DeleteDC(input);
    if (mask_dc) DeleteDC(mask_dc);
    if (bitmap) DeleteObject(bitmap);
    if (mask) DeleteObject(mask);
    return result;
}

USER32_API BOOL DestroyCursor(HCURSOR cursor)
{
    for (unsigned i = 0; cursor && i < 256; ++i) {
        if (g_user_icons[i].Handle == cursor)
            return !g_user_icons[i].Icon && DestroyIcon(cursor);
    }
    return cursor && NtUserDestroyCursor(cursor) != 0;
}

__declspec(dllimport) HANDLE CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) DWORD GetFileSize(HANDLE, DWORD *);
__declspec(dllimport) BOOL ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL CloseHandle(HANDLE);

static HCURSOR cursor_file_image(const BYTE *file, DWORD size)
{
    if (size < 22 || icon_u16(file) || icon_u16(file + 2) != 2) return NULL;
    unsigned count = icon_u16(file + 4);
    if (count > (size - 6) / 16) return NULL;
    const BYTE *best = NULL;
    unsigned distance = ~0u;
    for (unsigned i = 0; i < count; ++i) {
        const BYTE *e = file + 6 + i * 16;
        unsigned offset = icon_u32(e + 12), length = icon_u32(e + 8);
        if (offset < 6 + 16 * count || offset > size || length > size - offset || length < 40)
            continue;
        unsigned w = e[0] ? e[0] : 256, h = e[1] ? e[1] : 256;
        if (icon_u16(e + 4) >= w || icon_u16(e + 6) >= h) continue;
        unsigned difference = (w > 32 ? w - 32 : 32 - w) + (h > 32 ? h - 32 : 32 - h);
        if (difference < distance) { best = e; distance = difference; }
    }
    if (!best) return NULL;
    int w = best[0] ? best[0] : 256, h = best[1] ? best[1] : 256;
    struct {
        DWORD Size; LONG Width, Height; WORD Planes, Bits;
        DWORD Compression, Bytes; LONG X, Y; DWORD Used, Important;
    } header = {40, w, -h, 1, 32};
    void *black = NULL, *white = NULL;
    HBITMAP color = CreateDIBSection(0, &header, 0, &black, 0, 0);
    HBITMAP mask = CreateDIBSection(0, &header, 0, &white, 0, 0);
    const BYTE *dib = file + icon_u32(best + 12);
    unsigned length = icon_u32(best + 8);
    HCURSOR result = NULL;
    if (color && mask && sv_icon_dib(dib, length, w, h, 0, black) &&
        sv_icon_dib(dib, length, w, h, 0xffffff, white)) {
        for (int i = 0; i < w*h; ++i)
            ((DWORD *)white)[i] = ((DWORD *)white)[i] != ((DWORD *)black)[i] ? ~0u : 0;
        SV_ICON_INFO info = {FALSE, icon_u16(best + 4), icon_u16(best + 6), mask, color};
        result = CreateIconIndirect(&info);
    }
    if (mask) DeleteObject(mask);
    if (color) DeleteObject(color);
    return result;
}

USER32_API HCURSOR LoadCursorFromFileW(const WCHAR *path)
{
    if (!path || IS_INTRESOURCE(path)) { SetLastError(87); return NULL; }
    HANDLE f = CreateFileW(path, 0x80000000u, 1, NULL, 3, 0, NULL);
    if (f == (HANDLE)(UINT_PTR)-1) return NULL;
    DWORD high = 0, size = GetFileSize(f, &high), read = 0;
    HCURSOR result = NULL;
    if (!high && size >= 22 && size != 0xffffffffu) {
        BYTE *file = HeapAlloc(GetProcessHeap(), 0, size);
        if (file) {
            if (ReadFile(f, file, size, &read, NULL) && read == size)
                result = cursor_file_image(file, size);
            HeapFree(GetProcessHeap(), 0, file);
        }
    }
    CloseHandle(f);
    if (!result) SetLastError(13);
    return result;
}
