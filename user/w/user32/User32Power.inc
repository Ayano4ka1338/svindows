/* The guest's power profile is static (AC supply, balanced scheme). Deliver
 * the initial value on the recipient's thread. The payload is valid only
 * during WM_POWERBROADCAST, never a pointer in a posted message. */
typedef struct {
    DWORD Setting[4], Length, Data[4];
} SV_POWER_CHANGE;

typedef struct SV_POWER_SUBSCRIPTION {
    struct SV_POWER_SUBSCRIPTION *Next;
    HWND Window;
    HANDLE Cookie;
    DWORD Setting[4];
} SV_POWER_SUBSCRIPTION;

static SV_POWER_SUBSCRIPTION *power_subscriptions;
static UINT_PTR power_sequence;
static volatile LONG power_lock;

static void power_enter(void)
{
    while (__sync_lock_test_and_set(&power_lock, 1)) __builtin_ia32_pause();
}

/* Remove one registration by cookie, or all registrations for a dead HWND. */
static BOOL power_remove(HWND window, HANDLE cookie)
{
    SV_POWER_SUBSCRIPTION *removed = NULL;
    power_enter();
    SV_POWER_SUBSCRIPTION **link = &power_subscriptions;
    while (*link) {
        SV_POWER_SUBSCRIPTION *item = *link;
        if (window ? item->Window == window : item->Cookie == cookie) {
            *link = item->Next;
            item->Next = removed;
            removed = item;
            if (!window) break;
        } else link = &item->Next;
    }
    __sync_lock_release(&power_lock);
    BOOL found = removed != NULL;
    while (removed) {
        SV_POWER_SUBSCRIPTION *next = removed->Next;
        HeapFree(GetProcessHeap(), 0, removed);
        removed = next;
    }
    return found;
}

USER32_API HANDLE RegisterPowerSettingNotification(HWND window, const DWORD *setting, DWORD flags)
{
    static const DWORD source[4] = {0x5d3e9a59,0x4b00e9d5,0x34ffbda6,0x486551ff};
    static const DWORD personality[4] = {0x245d8541,0x44223943,0xa71325b0,0xb779f684};
    static const DWORD balanced[4] = {0x381b4222,0x41f0f694,0x5bff8596,0x2edf60b2};
    if (!setting || flags > 1) { SetLastError(87); return NULL; }
    if (flags) { SetLastError(50); return NULL; } /* service handles */
    DWORD thread = GetWindowThreadProcessId(window, NULL);
    if (!thread) return NULL;
    if (thread != GetCurrentThreadId()) { SetLastError(50); return NULL; }
    SV_POWER_CHANGE change = {0};
    BOOL on_ac = TRUE, scheme = TRUE;
    for (UINT i = 0; i < 4; ++i) {
        change.Setting[i] = setting[i];
        if (setting[i] != source[i]) on_ac = FALSE;
        if (setting[i] != personality[i]) scheme = FALSE;
    }
    if (on_ac) change.Length = sizeof(DWORD); /* PoAc == 0 */
    else if (scheme) {
        change.Length = sizeof(balanced);
        for (UINT i = 0; i < 4; ++i) change.Data[i] = balanced[i];
    } else { SetLastError(50); return NULL; }

    SV_POWER_SUBSCRIPTION *item = HeapAlloc(GetProcessHeap(), 0, sizeof(*item));
    if (!item) { SetLastError(8); return NULL; }
    item->Window = window;
    for (UINT i = 0; i < 4; ++i) item->Setting[i] = change.Setting[i];
    power_enter();
    HANDLE cookie = (HANDLE)(++power_sequence);
    item->Cookie = cookie;
    item->Next = power_subscriptions;
    power_subscriptions = item;
    __sync_lock_release(&power_lock);
    SendMessageW(window, 0x218 /* WM_POWERBROADCAST */, 0x8013 /* PBT_POWERSETTINGCHANGE */,
                 (LPARAM)&change);
    return cookie;
}

USER32_API BOOL UnregisterPowerSettingNotification(HANDLE cookie)
{
    if (cookie && power_remove(NULL, cookie)) return TRUE;
    SetLastError(6);
    return FALSE;
}
