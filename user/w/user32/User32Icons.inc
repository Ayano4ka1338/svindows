#include "User32IconDib.inc"
typedef struct {
    HICON Handle;
    HINSTANCE Instance;
    HANDLE Group;
    UINT_PTR Resource;
    HBITMAP Color, Mask;
    DWORD HotX, HotY;
    BOOL Icon;
} SV_USER_ICON;
static SV_USER_ICON g_user_icons[256];
USER32_API HANDLE CopyImage(HANDLE, UINT, int, int, UINT);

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

static HICON copy_icon_handle(HICON icon)
{
    const SV_USER_ICON *source = NULL;
    SV_USER_ICON *free_slot = NULL;
    for (UINT i = 0; i < 256; ++i) {
        if (g_user_icons[i].Handle == icon) source = &g_user_icons[i];
        if (!g_user_icons[i].Handle && !free_slot) free_slot = &g_user_icons[i];
    }
    if (!source || !free_slot) return NULL;
    HBITMAP color = source->Color ? CopyImage(source->Color, 0, 0, 0, 0) : NULL;
    HBITMAP mask = source->Mask ? CopyImage(source->Mask, 0, 0, 0, 0) : NULL;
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
        free_slot->Color = color;
        free_slot->Mask = mask;
    } else {
        if (color) DeleteObject(color);
        if (mask) DeleteObject(mask);
    }
    return copy;
}

/* Internal bridge: image lists own a rendered bitmap, never the source icon. */
USER32_API HBITMAP SvUserIconToBitmap(HICON icon, int width, int height, COLORREF background)
{
    SV_USER_ICON *source = 0;
    for (unsigned i = 0; i < 256; ++i)
        if (g_user_icons[i].Handle == icon) source = &g_user_icons[i];
    if (!source || width <= 0 || width > 256 ||
        height <= 0 || height > 256) return 0;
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
    if (!width) width = sized ? original.bmWidth : 32;
    if (!height) height = sized ? original.bmHeight : 32;
    if (width > 256 || height > 256) return FALSE;

    const COLORREF key = 0x00ff00ff;
    HBITMAP bitmap = SvUserIconToBitmap(icon, width, height, key);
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
        if ((flags & 3) == 3)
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
