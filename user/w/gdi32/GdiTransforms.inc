/* Per-DC world mapping. win32k preserves this DC_ATTR range in SaveDC.
 * Win32 uses row vectors, as in Wine win32u/mapping.c. */
typedef struct { float a, b, c, d, x, y; } SV_XFORM;
typedef struct { int mode, initialized; SV_XFORM world; } SV_WORLD;
static const SV_XFORM identity_world = {1,0,0,1,0,0};

static SV_WORLD *world_state(HDC dc)
{
    ULONG *attrs = dc_attr(dc);
    if (!attrs) return NULL;
    SV_WORLD *s = (SV_WORLD *)((BYTE *)attrs + 0x60);
    if (!s->initialized) *s = (SV_WORLD){1, 1, {1,0,0,1,0,0}};
    return s;
}

GDI32_API int GetGraphicsMode(HDC dc)
{
    SV_WORLD *s = world_state(dc);
    return s ? s->mode : 0;
}

GDI32_API int SetGraphicsMode(HDC dc, int mode)
{
    SV_WORLD *s = world_state(dc);
    if (!s || (mode != 1 && mode != 2)) return 0;
    int previous = s->mode;
    s->mode = mode;
    return previous;
}

GDI32_API BOOL GetWorldTransform(HDC dc, SV_XFORM *out)
{
    SV_WORLD *s = world_state(dc);
    if (!s || !out) return FALSE;
    *out = s->world;
    return TRUE;
}

static SV_XFORM multiply_world(SV_XFORM u, SV_XFORM v)
{
    return (SV_XFORM){
        u.a*v.a + u.b*v.c, u.a*v.b + u.b*v.d,
        u.c*v.a + u.d*v.c, u.c*v.b + u.d*v.d,
        u.x*v.a + u.y*v.c + v.x, u.x*v.b + u.y*v.d + v.y
    };
}

GDI32_API BOOL ModifyWorldTransform(HDC dc, const SV_XFORM *m, DWORD mode)
{
    SV_WORLD *s = world_state(dc);
    if (!s || s->mode != 2 || (!m && mode != 1)) return FALSE;
    SV_XFORM result;
    switch (mode) {
    case 1: result = identity_world; break;
    case 2: result = multiply_world(*m, s->world); break;
    case 3: result = multiply_world(s->world, *m); break;
    case 4: result = *m; break;
    default: return FALSE;
    }
    if (!__builtin_isfinite(result.a) || !__builtin_isfinite(result.b) ||
        !__builtin_isfinite(result.c) || !__builtin_isfinite(result.d) ||
        !__builtin_isfinite(result.x) || !__builtin_isfinite(result.y) ||
        (double)result.a*result.d == (double)result.b*result.c) return FALSE;
    s->world = result;
    return TRUE;
}

GDI32_API BOOL SetWorldTransform(HDC dc, const SV_XFORM *m)
{ return ModifyWorldTransform(dc, m, 4); }

static BOOL map_world_points(HDC dc, POINT *points, int count, BOOL inverse)
{
    SV_XFORM m;
    POINT origin;
    if (count < 0 || (count && !points) || !GetWorldTransform(dc, &m) ||
        !SvNtGdiViewportOrigin(dc, 0, &origin, 2)) return FALSE;
    double det = (double)m.a*m.d - (double)m.b*m.c;
    if (!det) return FALSE;
    for (int i = 0; i < count; ++i) {
        double x = points[i].x, y = points[i].y;
        double u, v;
        if (inverse) {
            x -= (double)m.x + origin.x;
            y -= (double)m.y + origin.y;
            u = (x*m.d - y*m.c) / det;
            v = (y*m.a - x*m.b) / det;
        } else {
            u = x*m.a + y*m.c + m.x + origin.x;
            v = x*m.b + y*m.d + m.y + origin.y;
        }
        if (!(u >= -67108864 && u <= 67108863 && v >= -67108864 && v <= 67108863))
            return FALSE;
        points[i].x = (LONG)(u < 0 ? u - 0.5 : u + 0.5);
        points[i].y = (LONG)(v < 0 ? v - 0.5 : v + 0.5);
    }
    return TRUE;
}

GDI32_API BOOL LPtoDP(HDC dc, POINT *points, int count)
{ return map_world_points(dc, points, count, FALSE); }
GDI32_API BOOL DPtoLP(HDC dc, POINT *points, int count)
{ return map_world_points(dc, points, count, TRUE); }

GDI32_API int GetRandomRgn(HDC dc, HRGN region, int kind)
{
    SV_REGION *target = sv_region(region);
    if (!target || !dc_attr(dc)) return -1;
    if (kind == 1 || kind == 3) return GetClipRgn(dc, region);
    if (kind != 4) return 0;
    RECT rect;
    if (!SvNtGdiClipRect(dc, 3, &rect)) return -1;
    release_region_spans(target);
    target->Bounds = rect;
    return 1;
}
