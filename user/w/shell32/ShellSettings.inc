__declspec(dllimport) LONG RegOpenKeyExW(HANDLE, const WCHAR *, DWORD, DWORD, HANDLE *);
__declspec(dllimport) LONG RegQueryValueExW(HANDLE, const WCHAR *, DWORD *, DWORD *, BYTE *, DWORD *);
__declspec(dllimport) LONG RegSetValueExW(HANDLE, const WCHAR *, DWORD, DWORD, const BYTE *, DWORD);
__declspec(dllimport) LONG RegCloseKey(HANDLE);

/* SSF selection masks differ from the bit positions in SHELLSTATE.
 * The first thirteen fields are shared with Wine's SHELLFLAGSTATE. */
void SHGetSetSettings(DWORD *state, DWORD mask, BOOL write)
{
    static const WCHAR advanced[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    static const struct {
        DWORD mask, bit, on, off, fallback;
        const WCHAR *name;
    } settings[] = {
        {0x0001, 0, 1, 2, 2, L"Hidden"},
        {0x0002, 1, 0, 1, 1, L"HideFileExt"},
        {0x0020, 3, 1, 0, 0, L"ShowSysFiles"},
        {0x0008, 4, 1, 0, 1, L"ShowCompColor"},
        {0x0100, 9, 1, 0, 0, L"ShowAttribCol"},
        {0x1000, 10, 1, 0, 0, L"MapNetDrvBtn"},
        {0x2000, 11, 1, 0, 1, L"ShowInfoTip"},
        {0x4000, 12, 1, 0, 0, L"HideIcons"},
        {0x40000, 15, 1, 0, 0, L"ShowSuperHidden"},
        {0x100000, 16, 1, 0, 0, L"NoNetCrawling"}
    };
    if (!state || !mask) return;
    HANDLE user = (HANDLE)(UINT_PTR)0x80000001u, key = NULL;
    if (write) {
        if (RegCreateKeyExW(user, advanced, 0, NULL, 0, 2, NULL, &key, NULL)) return;
    } else if (RegOpenKeyExW(user, advanced, 0, 1, &key)) key = NULL;

    for (unsigned i = 0; i < sizeof(settings) / sizeof(*settings); ++i) {
        if (!(mask & settings[i].mask)) continue;
        DWORD bit = 1u << settings[i].bit;
        DWORD value, type, size = sizeof(value);
        if (write) {
            value = (*state & bit) ? settings[i].on : settings[i].off;
            RegSetValueExW(key, settings[i].name, 0, 4, (const BYTE *)&value, size);
        } else {
            if (!key || RegQueryValueExW(key, settings[i].name, NULL, &type,
                                         (BYTE *)&value, &size) || type != 4 || size != sizeof(value))
                value = settings[i].fallback;
            if (value == settings[i].on) *state |= bit;
            else *state &= ~bit;
        }
    }
    if (key) RegCloseKey(key);
}

__declspec(dllexport) void SHGetSettings(DWORD *state, DWORD mask)
{
    SHGetSetSettings(state, mask & 0xffff, FALSE);
}

typedef struct {
    WORD length, version;
    DWORD flags, menuFilter;
} CABINET_STATE;

static const WCHAR cabinetKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\CabinetState";

BOOL ReadCabinetState(CABINET_STATE *state, int size)
{
    if (!state || size < (int)sizeof(*state)) return FALSE;
    /* Save local view, non-shell, simple view, common groups. Enumerate
     * both folders and files in the menu. */
    *state = (CABINET_STATE){sizeof(*state), 2, 0x10e, 0x60};
    HANDLE key;
    if (!RegOpenKeyExW((HANDLE)(UINT_PTR)0x80000001u, cabinetKey, 0, 1, &key)) {
        CABINET_STATE stored;
        DWORD type, bytes = sizeof(stored);
        if (!RegQueryValueExW(key, L"Settings", NULL, &type, (BYTE *)&stored, &bytes)
            && type == 3 && bytes == sizeof(stored) && stored.length == bytes
            && stored.version == 2)
            *state = stored;
        RegCloseKey(key);
    }
    return TRUE;
}

BOOL WriteCabinetState(const CABINET_STATE *state)
{
    if (!state || state->length != sizeof(*state) || state->version != 2) return FALSE;
    HANDLE key;
    if (RegCreateKeyExW((HANDLE)(UINT_PTR)0x80000001u, cabinetKey, 0, NULL,
                        0, 2, NULL, &key, NULL)) return FALSE;
    LONG status = RegSetValueExW(key, L"Settings", 0, 3, (const BYTE *)state, sizeof(*state));
    RegCloseKey(key);
    return status == 0;
}
