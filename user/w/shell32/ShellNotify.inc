/* Process-local Shell notifications. Never hold the list lock while calling
 * a window procedure, which can deregister itself or emit another event. */
typedef struct { const FS_ITEM_ID *root; BOOL recursive; } SHELL_WATCH;
typedef struct {
    DWORD cookie, sources, events, message;
    HWND window;
    FS_ITEM_ID *root;
    BOOL recursive;
} SHELL_SUBSCRIPTION;
typedef struct SHELL_EVENT {
    struct SHELL_EVENT *next;
    DWORD references;
    LONG event;
    FS_ITEM_ID *items[2];
} SHELL_EVENT;

static SHELL_SUBSCRIPTION subscriptions[128];
static SHELL_EVENT *pending_events;
static DWORD next_subscription;
static BYTE notify_busy;

static void notify_enter(void)
{
    while (__atomic_test_and_set(&notify_busy, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
}

static void notify_leave(void)
{
    __atomic_clear(&notify_busy, __ATOMIC_RELEASE);
}

DWORD SHChangeNotifyRegister(HWND window, int sources, LONG events, UINT message,
                             int count, const SHELL_WATCH *watch)
{
    DWORD pid;
    if (count != 1 || !watch || !events || !message ||
        !GetWindowThreadProcessId(window, &pid) || pid != GetCurrentProcessId()) {
        SetLastError(87);
        return 0;
    }
    FS_ITEM_ID *root = ILClone(watch->root);
    if (watch->root && !root) return 0;
    DWORD cookie = 0;
    notify_enter();
    for (unsigned i = 0; i < 128; ++i) {
        if (subscriptions[i].cookie) continue;
        do cookie = ++next_subscription; while (!cookie);
        subscriptions[i] = (SHELL_SUBSCRIPTION){cookie, sources, events, message,
                                                window, root, watch->recursive};
        break;
    }
    notify_leave();
    if (!cookie) { ILFree(root); SetLastError(8); }
    return cookie;
}

BOOL SHChangeNotifyDeregister(DWORD cookie)
{
    if (!cookie) return FALSE;
    notify_enter();
    for (unsigned i = 0; i < 128; ++i) {
        if (subscriptions[i].cookie != cookie) continue;
        FS_ITEM_ID *root = subscriptions[i].root;
        subscriptions[i].cookie = 0;
        notify_leave();
        ILFree(root);
        return TRUE;
    }
    notify_leave();
    return FALSE;
}

HANDLE SHChangeNotification_Lock(HANDLE handle, DWORD pid, FS_ITEM_ID ***out, LONG *event)
{
    if (out) *out = NULL;
    if (event) *event = 0;
    if (pid != GetCurrentProcessId()) return NULL;
    notify_enter();
    SHELL_EVENT *p = pending_events;
    while (p && p != handle) p = p->next;
    if (p) {
        ++p->references;
        if (out) *out = p->items;
        if (event) *event = p->event;
    }
    notify_leave();
    return p;
}

BOOL SHChangeNotification_Unlock(HANDLE handle)
{
    notify_enter();
    SHELL_EVENT **link = &pending_events;
    while (*link && *link != handle) link = &(*link)->next;
    SHELL_EVENT *p = *link;
    if (!p) { notify_leave(); return FALSE; }
    if (--p->references) { notify_leave(); return TRUE; }
    *link = p->next;
    notify_leave();
    ILFree(p->items[0]);
    ILFree(p->items[1]);
    CoTaskMemFree(p);
    return TRUE;
}

static BOOL watched_item(const SHELL_SUBSCRIPTION *sub, const FS_ITEM_ID *id)
{
    return !sub->root || (id && (ILIsEqual(sub->root, id) ||
           ILIsParent(sub->root, id, !sub->recursive)));
}

static BOOL send_shell_change(LONG event, UINT flags, const void *first, const void *second)
{
    UINT type = flags & 0xff;
    if (!event || (type != 0 && type != 5)) return FALSE; /* IDLIST or PATHW */
    SHELL_EVENT *p = CoTaskMemAlloc(sizeof(*p));
    if (!p) return FALSE;
    p->event = event;
    p->references = 1;
    p->items[0] = type == 5 ? SHSimpleIDListFromPath(first) : ILClone(first);
    p->items[1] = type == 5 ? SHSimpleIDListFromPath(second) : ILClone(second);
    if ((first && !p->items[0]) || (second && !p->items[1])) {
        ILFree(p->items[0]);
        ILFree(p->items[1]);
        CoTaskMemFree(p);
        return FALSE;
    }
    notify_enter();
    p->next = pending_events;
    pending_events = p;
    DWORD last = next_subscription;
    for (unsigned i = 0; i < 128; ++i) {
        SHELL_SUBSCRIPTION sub = subscriptions[i];
        if (!sub.cookie || sub.cookie > last || !(sub.sources & 2) ||
            !(sub.events & event)) continue;
        if ((first || second) && !watched_item(&sub, p->items[0]) &&
            !watched_item(&sub, p->items[1])) continue;
        notify_leave();
        if (!IsWindow(sub.window)) SHChangeNotifyDeregister(sub.cookie);
        else if (sub.sources & 0x8000)
            SendMessageW(sub.window, sub.message, (WPARAM)p, GetCurrentProcessId());
        else
            SendMessageW(sub.window, sub.message, (WPARAM)p->items, event);
        notify_enter();
    }
    notify_leave();
    SHChangeNotification_Unlock(p);
    return TRUE;
}

void SHChangeNotify(LONG event, UINT flags, const void *first, const void *second)
{
    send_shell_change(event, flags, first, second);
}

BOOL SignalFileOpen(const FS_ITEM_ID *item)
{
    if (!item || !item->Size || !ILGetSize(item)) { SetLastError(87); return FALSE; }
    /* Notify views which may display the last access time. Opening an item
     * need not add it to the user's recent documents. */
    return send_shell_change(0x2000 /* SHCNE_UPDATEITEM */, 0, item, NULL);
}

__declspec(dllexport) void SHChangeNotifyRegisterThread(UINT status)
{
    /* Registration only updates the local table, so neither mode needs a
     * request to a remote notification server or a wait for its reply. */
    if (status > 1) SetLastError(87);
}
