typedef struct { BYTE Red, Green, Blue, Flags; } SV_PALETTE_ENTRY;
typedef struct {
    WORD Version, Count;
    SV_PALETTE_ENTRY Entries[1];
} SV_LOGPALETTE;

typedef struct {
    HANDLE Handle;
    UINT Count;
    SV_PALETTE_ENTRY *Entries;
} SV_PALETTE;

#define SV_DEFAULT_PALETTE ((HANDLE)(ULONG_PTR)0x100000000ULL)
#define DCATTR_SELECTED_PALETTE 0x50
static SV_PALETTE g_palettes[64];
static ULONG_PTR g_next_palette = 0x100000001ULL;
static SV_PALETTE_ENTRY g_default_palette_entries[] = {
    {0,0,0,0}, {128,0,0,0}, {0,128,0,0}, {128,128,0,0}, {0,0,128,0},
    {128,0,128,0}, {0,128,128,0}, {192,192,192,0}, {192,220,192,0},
    {166,202,240,0}, {255,251,240,0}, {160,160,164,0}, {128,128,128,0},
    {255,0,0,0}, {0,255,0,0}, {255,255,0,0}, {0,0,255,0},
    {255,0,255,0}, {0,255,255,0}, {255,255,255,0},
};
static SV_PALETTE g_default_palette = {
    SV_DEFAULT_PALETTE, sizeof(g_default_palette_entries) / sizeof(SV_PALETTE_ENTRY),
    g_default_palette_entries
};

static SV_PALETTE *lookup_palette(HANDLE handle)
{
    if (handle == SV_DEFAULT_PALETTE) return &g_default_palette;
    if (handle)
        for (UINT i = 0; i < sizeof(g_palettes) / sizeof(g_palettes[0]); ++i)
            if (g_palettes[i].Handle == handle) return &g_palettes[i];
    return NULL;
}

static BOOL resize_palette(SV_PALETTE *palette, UINT count)
{
    if (!count || count > 65535) return FALSE;
    ULONGLONG bytes = (ULONGLONG)count * sizeof(SV_PALETTE_ENTRY);
    void *base = NULL;
    if (NtAllocateVirtualMemory((HANDLE)(ULONG_PTR)-1, &base, 0,
                                &bytes, 0x3000, 4) < 0)
        return FALSE;
    if (palette->Entries) {
        UINT common = count < palette->Count ? count : palette->Count;
        memcpy(base, palette->Entries, common * sizeof(SV_PALETTE_ENTRY));
        void *old = palette->Entries;
        bytes = 0;
        (void)NtFreeVirtualMemory((HANDLE)(ULONG_PTR)-1, &old, &bytes, 0x8000);
    }
    palette->Entries = base;
    palette->Count = count;
    return TRUE;
}

static SV_PALETTE *allocate_palette(UINT count)
{
    for (UINT i = 0; i < sizeof(g_palettes) / sizeof(g_palettes[0]); ++i) {
        SV_PALETTE *palette = &g_palettes[i];
        if (palette->Handle) continue;
        if (!resize_palette(palette, count)) return NULL;
        palette->Handle = (HANDLE)g_next_palette++;
        return palette;
    }
    return NULL;
}

GDI32_API HANDLE CreatePalette(const SV_LOGPALETTE *source)
{
    if (!source || source->Version != 0x300) return NULL;
    SV_PALETTE *palette = allocate_palette(source->Count);
    if (!palette) return NULL;
    memcpy(palette->Entries, source->Entries,
           palette->Count * sizeof(SV_PALETTE_ENTRY));
    return palette->Handle;
}

GDI32_API HANDLE CreateHalftonePalette(HDC dc)
{
    if (!dc_attr(dc)) return NULL;
    SV_PALETTE *palette = allocate_palette(256);
    if (!palette) return NULL;
    memcpy(palette->Entries, g_default_palette.Entries, 10 * sizeof(SV_PALETTE_ENTRY));
    for (UINT i = 0; i < 216; ++i)
        palette->Entries[i + 10] = (SV_PALETTE_ENTRY){
            (i / 36) * 51, ((i / 6) % 6) * 51, (i % 6) * 51, 0
        };
    for (UINT i = 0; i < 20; ++i) {
        BYTE gray = (BYTE)((i + 1) * 255 / 21);
        palette->Entries[i + 226] = (SV_PALETTE_ENTRY){gray, gray, gray, 0};
    }
    memcpy(palette->Entries + 246, g_default_palette.Entries + 10,
           10 * sizeof(SV_PALETTE_ENTRY));
    return palette->Handle;
}

static HANDLE selected_palette(ULONG *attr)
{
    HANDLE handle = *(HANDLE *)((BYTE *)attr + DCATTR_SELECTED_PALETTE);
    return lookup_palette(handle) ? handle : SV_DEFAULT_PALETTE;
}

GDI32_API HANDLE SelectPalette(HDC dc, HANDLE palette, BOOL background)
{
    (void)background; /* There is no foreground system palette in true color. */
    ULONG *attr = dc_attr(dc);
    if (!attr || !lookup_palette(palette)) return NULL;
    HANDLE old = selected_palette(attr);
    *(HANDLE *)((BYTE *)attr + DCATTR_SELECTED_PALETTE) = palette;
    return old;
}

GDI32_API UINT RealizePalette(HDC dc)
{
    /* No hardware palette entries change on a true-color surface. */
    return dc_attr(dc) ? 0 : (UINT)-1;
}

GDI32_API UINT GetPaletteEntries(HANDLE handle, UINT start, UINT count,
                                 SV_PALETTE_ENTRY *entries)
{
    SV_PALETTE *palette = lookup_palette(handle);
    if (!palette) return 0;
    if (!entries) return palette->Count;
    if (start >= palette->Count) return 0;
    if (count > palette->Count - start) count = palette->Count - start;
    memcpy(entries, palette->Entries + start, count * sizeof(*entries));
    return count;
}

GDI32_API UINT SetPaletteEntries(HANDLE handle, UINT start, UINT count,
                                 const SV_PALETTE_ENTRY *entries)
{
    SV_PALETTE *palette = lookup_palette(handle);
    if (!palette || palette == &g_default_palette || !entries ||
        start >= palette->Count)
        return 0;
    if (count > palette->Count - start) count = palette->Count - start;
    memcpy(palette->Entries + start, entries, count * sizeof(*entries));
    return count;
}

GDI32_API BOOL ResizePalette(HANDLE handle, UINT count)
{
    SV_PALETTE *palette = lookup_palette(handle);
    return palette && palette != &g_default_palette && resize_palette(palette, count);
}

GDI32_API UINT GetNearestPaletteIndex(HANDLE handle, COLORREF color)
{
    SV_PALETTE *palette = lookup_palette(handle);
    if (!palette) return (UINT)-1;
    UINT best = 0, distance = (UINT)-1;
    for (UINT i = 0; i < palette->Count; ++i) {
        const SV_PALETTE_ENTRY *entry = &palette->Entries[i];
        if (entry->Flags & 2 /* PC_EXPLICIT */) continue;
        int r = (int)(color & 255) - entry->Red;
        int g = (int)((color >> 8) & 255) - entry->Green;
        int b = (int)((color >> 16) & 255) - entry->Blue;
        UINT candidate = r * r + g * g + b * b;
        if (candidate < distance) {
            distance = candidate;
            best = i;
        }
    }
    return distance == (UINT)-1 ? (UINT)-1 : best;
}
