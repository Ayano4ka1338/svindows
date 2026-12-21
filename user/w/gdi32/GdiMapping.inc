/* The current raster operates in device pixels, with an optional offset. */
__declspec(dllimport) UINT64 SvNtGdiViewportOrigin(HDC dc, const POINT *origin,
                                                  POINT *previous, UINT kind);
#define SV_MM_TEXT 1

GDI32_API BOOL GdiFlush(void)
{
    return TRUE;
}

GDI32_API DWORD GetLayout(HDC dc)
{
    if (object_type(dc) != SV_GDI_TYPE_DC)
        return 0xffffffffu;
    return 0;
}

GDI32_API int SetMapMode(HDC dc, int mode)
{
    if (object_type(dc) != SV_GDI_TYPE_DC || mode != SV_MM_TEXT)
        return 0;
    return SV_MM_TEXT;
}

GDI32_API BOOL SetViewportOrgEx(HDC dc, int x, int y, POINT *previous)
{
    const POINT origin = {x, y};
    return SvNtGdiViewportOrigin(dc, &origin, previous, 0) != 0;
}

GDI32_API BOOL SetWindowOrgEx(HDC dc, int x, int y, POINT *previous)
{
    const POINT origin = {x, y};
    return SvNtGdiViewportOrigin(dc, &origin, previous, 1) != 0;
}

GDI32_API BOOL GetViewportOrgEx(HDC dc, POINT *origin)
{
    return origin && SvNtGdiViewportOrigin(dc, 0, origin, 0) != 0;
}

GDI32_API BOOL GetWindowOrgEx(HDC dc, POINT *origin)
{
    return origin && SvNtGdiViewportOrigin(dc, 0, origin, 1) != 0;
}

static BOOL offset_origin(HDC dc, int dx, int dy, POINT *previous, UINT kind)
{
    POINT current;
    if (!SvNtGdiViewportOrigin(dc, 0, &current, kind))
        return FALSE;
    INT64 x = (INT64)current.x + dx, y = (INT64)current.y + dy;
    if (x < -2147483648LL || x > 2147483647LL ||
        y < -2147483648LL || y > 2147483647LL)
        return FALSE;
    const POINT updated = {(LONG)x, (LONG)y};
    return SvNtGdiViewportOrigin(dc, &updated, previous, kind) != 0;
}

GDI32_API BOOL OffsetWindowOrgEx(HDC dc, int dx, int dy, POINT *previous)
{
    return offset_origin(dc, dx, dy, previous, 1);
}

GDI32_API BOOL OffsetViewportOrgEx(HDC dc, int dx, int dy, POINT *previous)
{
    return offset_origin(dc, dx, dy, previous, 0);
}

GDI32_API BOOL LPtoDP(HDC dc, POINT *points, int count)
{
    POINT origin;
    if (count < 0 || (count && !points) || !SvNtGdiViewportOrigin(dc, 0, &origin, 2))
        return FALSE;
    const LONG min = -(1L << 26);
    const LONG max = (1L << 26) - 1;
    for (int i = 0; i < count; i++) {
        INT64 x = (INT64)points[i].x + origin.x;
        INT64 y = (INT64)points[i].y + origin.y;
        if (x < min || x > max || y < min || y > max) return FALSE;
        points[i] = (POINT){(LONG)x, (LONG)y};
    }
    return TRUE;
}

static BOOL fixed_dc_extents(HDC dc, SIZE *previous)
{
    if (object_type(dc) != SV_GDI_TYPE_DC)
        return FALSE;
    if (previous)
        *previous = (SIZE){1, 1};
    return TRUE;
}

GDI32_API BOOL SetWindowExtEx(HDC dc, int x, int y, SIZE *previous)
{
    (void)x;
    (void)y;
    return fixed_dc_extents(dc, previous);
}

GDI32_API BOOL SetViewportExtEx(HDC dc, int x, int y, SIZE *previous)
{
    (void)x;
    (void)y;
    return fixed_dc_extents(dc, previous);
}
