/* Private Windows 7 tray interface. The tray forwards WM_INPUT_DEVICE_CHANGE,
 * WM_INPUT and the low 12 bits of GET_APPCOMMAND_LPARAM separately. */
typedef unsigned long DWORD;
typedef DWORD (*WaveVolume)(void *, DWORD *);
typedef DWORD (*SetVolume)(void *, DWORD);
__declspec(dllimport) int IsWindow(void *);
__declspec(dllimport) void *LoadLibraryA(const char *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) int FreeLibrary(void *);
static void *tray, *winmm;
static WaveVolume read_volume;
static SetVolume write_volume;
static DWORD unmuted;

void VolumeDetach(void)
{
    tray = 0;
    read_volume = 0;
    write_volume = 0;
    unmuted = 0;
    if (winmm) FreeLibrary(winmm);
    winmm = 0;
}

int VolumeAttach(void *window)
{
    if (!IsWindow(window)) return 0;
    VolumeDetach();
    tray = window;
    winmm = LoadLibraryA("winmm.dll");
    if (winmm) {
        read_volume = GetProcAddress(winmm, "waveOutGetVolume");
        write_volume = GetProcAddress(winmm, "waveOutSetVolume");
    }
    return read_volume && write_volume;
}

static DWORD adjust_channel(DWORD level, int up)
{
    if (up) return level >= 65535 - 1311 ? 65535 : level + 1311;
    return level <= 1311 ? 0 : level - 1311;
}

int VolumeCommand(unsigned command)
{
    DWORD current, next;
    if (command < 8 || command > 10 || !tray || !read_volume || !write_volume)
        return 0;
    if (read_volume(0, &current)) return 0;
    if (command == 8) {
        next = current ? 0 : unmuted;
        if (!current && !unmuted) return 0;
    } else {
        next = adjust_channel(current & 0xffff, command == 10) |
               (adjust_channel(current >> 16, command == 10) << 16);
    }
    if (write_volume(0, next)) return 0;
    unmuted = next ? 0 : current;
    return 1;
}

int VolumeInput(unsigned message, unsigned long long key, long long input)
{
    (void)key;
    (void)input;
    /* No raw HID consumer-control decoder yet. Leave input unhandled. */
    if (message == 0xfe && tray) return VolumeAttach(tray);
    return 0;
}
