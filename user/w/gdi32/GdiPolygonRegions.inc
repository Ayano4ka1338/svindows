typedef struct {
    double X;
    int Direction;
} SV_REGION_CROSSING;

/* Quantize to the first pixel whose center lies on or after the edge. */
static LONG span_boundary(double edge)
{
    double shifted = edge - 0.5;
    LONG pixel = (LONG)shifted;
    return pixel + (pixel < shifted);
}

GDI32_API HRGN CreatePolygonRgn(const POINT *points, int count, int mode)
{
    SV_REGION_CROSSING crossings[128];
    if (!points || count < 0 || count > 128 || (mode != 1 && mode != 2)) {
        RtlSetLastWin32Error(87);
        return NULL;
    }
    if (!count) return CreateRectRgn(0, 0, 0, 0);

    LONG top = points[0].y, bottom = top;
    for (int i = 0; i < count; ++i) {
        if (points[i].x < -67108864 || points[i].x > 67108863 ||
            points[i].y < -67108864 || points[i].y > 67108863) {
            RtlSetLastWin32Error(87);
            return NULL;
        }
        if (points[i].y < top) top = points[i].y;
        if (points[i].y > bottom) bottom = points[i].y;
    }
    if (count < 3 || top == bottom) return CreateRectRgn(0, 0, 0, 0);

    ULONG capacity = (ULONG)(bottom - top);
    if (capacity > 65536) return NULL;
    capacity *= count / 2;
    if (capacity > 65536) capacity = 65536;
    HRGN handle = CreateRectRgn(0, 0, 0, 0);
    if (!handle) return NULL;
    SV_REGION *region = sv_region(handle);
    void *base = NULL;
    ULONGLONG bytes = (ULONGLONG)capacity * sizeof(RECT);
    if (NtAllocateVirtualMemory((HANDLE)(ULONGLONG)-1, &base, 0, &bytes,
                                0x3000, 4) < 0) {
        DeleteObject(handle);
        RtlSetLastWin32Error(8);
        return NULL;
    }
    region->Spans = base;

    for (LONG y = top; y < bottom; ++y) {
        int used = 0;
        for (int i = 0, previous = count - 1; i < count; previous = i++) {
            const POINT *a = &points[previous], *b = &points[i];
            int direction = a->y <= y && b->y > y ? 1 :
                            b->y <= y && a->y > y ? -1 : 0;
            if (!direction) continue;
            double x = a->x + ((double)y + 0.5 - a->y) *
                       (b->x - a->x) / (b->y - a->y);
            int slot = used++;
            while (slot && crossings[slot - 1].X > x) {
                crossings[slot] = crossings[slot - 1];
                --slot;
            }
            crossings[slot] = (SV_REGION_CROSSING){x, direction};
        }

        int winding = 0;
        LONG left = 0;
        for (int i = 0; i < used; ++i) {
            BOOL inside = winding != 0;
            winding = mode == 1 ? winding ^ 1 : winding + crossings[i].Direction;
            if (inside == (winding != 0)) continue;
            LONG edge = span_boundary(crossings[i].X);
            if (!inside) {
                left = edge;
                continue;
            }
            if (left >= edge) continue;
            if (region->SpanCount == capacity) {
                DeleteObject(handle);
                RtlSetLastWin32Error(8);
                return NULL;
            }
            RECT span = {left, y, edge, y + 1};
            if (!region->SpanCount) region->Bounds = span;
            if (left < region->Bounds.left) region->Bounds.left = left;
            if (edge > region->Bounds.right) region->Bounds.right = edge;
            region->Bounds.bottom = y + 1;
            region->Spans[region->SpanCount++] = span;
        }
    }

    BOOL rectangle = region->SpanCount ==
                     (DWORD)(region->Bounds.bottom - region->Bounds.top);
    for (DWORD i = 0; rectangle && i < region->SpanCount; ++i) {
        const RECT *span = &region->Spans[i];
        rectangle = span->top == region->Bounds.top + (LONG)i &&
                    span->left == region->Bounds.left &&
                    span->right == region->Bounds.right;
    }
    if (rectangle)
        release_region_spans(region);
    return handle;
}

GDI32_API HRGN CreateRoundRectRgn(int left, int top, int right, int bottom,
                                  int ellipse_width, int ellipse_height)
{
    if (left > right) { int swap = left; left = right; right = swap; }
    if (top > bottom) { int swap = top; top = bottom; bottom = swap; }
    INT64 width = (INT64)right - left;
    INT64 height = (INT64)bottom - top;
    INT64 diameter_x = ellipse_width, diameter_y = ellipse_height;
    if (diameter_x < 0) diameter_x = -diameter_x;
    if (diameter_y < 0) diameter_y = -diameter_y;
    if (diameter_x > width) diameter_x = width;
    if (diameter_y > height) diameter_y = height;
    if (!diameter_x || !diameter_y)
        return CreateRectRgn(left, top, right, bottom);
    if (height > 65536) {
        RtlSetLastWin32Error(8);
        return NULL;
    }

    HRGN handle = CreateRectRgn(0, 0, 0, 0);
    if (!handle) return NULL;
    SV_REGION *region = sv_region(handle);
    ULONGLONG size = height * sizeof(RECT);
    void *memory = NULL;
    if (NtAllocateVirtualMemory((HANDLE)(ULONG_PTR)-1, &memory, 0, &size,
                                0x3000, 4) < 0) {
        DeleteObject(handle);
        RtlSetLastWin32Error(8);
        return NULL;
    }
    region->Spans = memory;
    double radius_x = diameter_x / 2.0, radius_y = diameter_y / 2.0;
    for (LONG y = top; y < bottom; ++y) {
        double distance = (double)y - top + 0.5;
        double from_bottom = (double)bottom - y - 0.5;
        if (from_bottom < distance) distance = from_bottom;
        LONG first = left, last = right;
        if (distance < radius_y) {
            double dy = 1.0 - distance / radius_y;
            double squared = 1.0 - dy * dy, fraction;
            __asm__("sqrtsd %1, %0" : "=x"(fraction) : "x"(squared));
            double inset = radius_x * (1.0 - fraction);
            first = span_boundary(left + inset);
            last = span_boundary(right - inset);
        }
        if (first >= last) continue;
        RECT span = {first, y, last, y + 1};
        if (!region->SpanCount) region->Bounds = span;
        if (first < region->Bounds.left) region->Bounds.left = first;
        if (last > region->Bounds.right) region->Bounds.right = last;
        region->Bounds.bottom = y + 1;
        if (region->SpanCount) {
            RECT *previous = &region->Spans[region->SpanCount - 1];
            if (previous->left == first && previous->right == last &&
                previous->bottom == y) {
                previous->bottom = y + 1;
                continue;
            }
        }
        region->Spans[region->SpanCount++] = span;
    }
    if (region->SpanCount <= 1) release_region_spans(region);
    return handle;
}
