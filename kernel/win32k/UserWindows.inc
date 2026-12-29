/* Window classes, properties, window state and framebuffer painting.
 * Included by the owning translation unit. */
/* ------------------------------------------------------------------ */
/* Window classes and the USER atom table                              */
/* ------------------------------------------------------------------ */


static BOOLEAN W32kMessageOnly(UINT16 slot);

static BOOLEAN W32kWindowLocalRect(UINT16 slot, INT32 *x, INT32 *y,
                                    UINT32 *width, UINT32 *height);

typedef struct _USER_CLASS_LOCAL {
    WCHAR Name[32];
    UINT64 WndProc;
    UINT64 Instance;
    UINT64 BackgroundBrush;
    UINT32 Style;
    UINT32 WndExtra, ClassExtra;
    UINT64 Icon, Cursor, SmallIcon, MenuName, ClassName;
    UINT16 Atom;
    struct _USER_CLASS_LOCAL *Next;
    PKPROCESS Process;
} USER_CLASS_LOCAL;

/* Windows retain a direct class pointer until destruction. Allocate each
 * registration separately so adding classes cannot move existing entries. */
static USER_CLASS_LOCAL *g_user_classes;
static USER_CLASS_LOCAL *KiFindUserClass(PKPROCESS process, UINT16 atom, const WCHAR *name)
{
    for (USER_CLASS_LOCAL *cls = g_user_classes; cls; cls = cls->Next)
        if (cls->Process == process && (atom ? cls->Atom == atom : KiWideEqual(cls->Name, name)))
            return cls;
    return NULL;
}

static USER_CLASS_LOCAL *g_window_classes[W32K_WINDOW_SLOTS];

/* WNDCLASSEXW x64 offsets. */
#define WNDCLASSEX_CBSIZE      0x00
#define WNDCLASSEX_STYLE       0x04
#define WNDCLASSEX_WNDPROC     0x08
#define WNDCLASSEX_HINSTANCE   0x18
#define WNDCLASSEX_BACKGROUND  0x30
#define WNDCLASSEX_CLASSNAME   0x40

static UINT64 NtUserRegisterClassExWOW(UINT64 *a)
{
    /* Win10 signature: (WNDCLASSEXW *lpwcx, PUNICODE_STRING ClassName,
     * PCLSMENUNAME MenuName, DWORD FnId, DWORD Flags, WORD Wow). The client
     * name arrives as a captured UNICODE_STRING in a[1]; the WNDCLASSEX copy
     * in a[0] is the fallback source. */
    const UINT8 *wcex = (const UINT8 *)a[0];
    const UNICODE_STRING *ustr = (const UNICODE_STRING *)a[1];
    WCHAR local[32];
    UINT32 n = 0;
    PKTHREAD caller = KeGetCurrentThread();
    if (!caller || !caller->Process || !wcex ||
        !MmProbeForRead((UINT64)wcex, 80)) return 0;
    KeTrace("[user] RegisterClassExWOW(wcex=%p, name_ustr=%p, fnid=%lu, "
          "flags=%lx)\n", (void *)wcex, (void *)ustr,
          (unsigned long)(UINT32)a[3], (unsigned long)(UINT32)a[4]);

    if (ustr && MmProbeForRead((UINT64)ustr, sizeof(*ustr))) {
        UINT32 chars = ustr->Length / 2;
        if (chars > 31)
            chars = 31;
        if (chars && ustr->Buffer &&
            MmProbeForRead((UINT64)ustr->Buffer,
                           (UINT64)chars * sizeof(WCHAR))) {
            memcpy(local, ustr->Buffer, (UINT64)chars * sizeof(WCHAR));
            local[chars] = 0;
            n = chars;
        }
    }
    if (!n && wcex && MmProbeForRead((UINT64)wcex, 80))
        n = KiCopyWideFromUser(*(const WCHAR **)(wcex + WNDCLASSEX_CLASSNAME),
                               local, 32);
    if (!n) {
        KeLog("[user] RegisterClassExWOW: no usable class name\n");
        return 0;
    }
    USER_CLASS_LOCAL *cls = KiFindUserClass(caller->Process, 0, local);
    if (cls) return cls->Atom;
    cls = ExAllocatePoolWithTag(NonPagedPool, sizeof(*cls), 'slCU');
    if (!cls) return 0;
    memset(cls, 0, sizeof(*cls));
    memcpy(cls->Name, local, (n + 1) * sizeof(WCHAR));
    cls->Style = *(const UINT32 *)(wcex + WNDCLASSEX_STYLE);
    if (MmProbeForRead((UINT64)(wcex + 0x14), sizeof(UINT32)))
        cls->WndExtra =
            *(const UINT32 *)(wcex + 0x14);
    cls->WndProc =
        *(const UINT64 *)(wcex + WNDCLASSEX_WNDPROC);
    cls->Instance =
        *(const UINT64 *)(wcex + WNDCLASSEX_HINSTANCE);
    cls->ClassExtra=*(const UINT32 *)(wcex+16);
    cls->Icon=*(const UINT64 *)(wcex+32);
    cls->Cursor=*(const UINT64 *)(wcex+40);
    cls->MenuName=*(const UINT64 *)(wcex+56);
    cls->ClassName=*(const UINT64 *)(wcex+64);
    cls->SmallIcon=*(const UINT64 *)(wcex+72);
    cls->BackgroundBrush =
        *(const UINT64 *)(wcex + WNDCLASSEX_BACKGROUND);
    /* The class name is interned in the station atom table, so
     * GetAtomName/FindAtom answer for it and no registered window message
     * can be handed the same number. */
    cls->Atom = KiUserAddAtom(local);
    if (!cls->Atom) { ExFreePool(cls); return 0; }
    cls->Process = caller->Process;
    cls->Next = g_user_classes;
    g_user_classes = cls;
    char ascii[33];
    UINT32 j = 0;
    for (; j < n; j++)
        ascii[j] = (char)local[j];
    ascii[j] = 0;
    KeTrace("[user] RegisterClass('%s') -> atom 0x%x\n", ascii,
          cls->Atom);
    return cls->Atom;

}

static UINT64 NtUserUnregisterClass(UINT64 *a)
{
    PKTHREAD caller = KeGetCurrentThread();
    if (!caller || !MmProbeForRead(a[1], sizeof(UINT64))) return 0;
    const WCHAR *name = *(const WCHAR **)a[1];
    WCHAR local[32];
    UINT16 atom = (UINT64)name <= 0xffff ? (UINT16)(UINT64)name : 0;
    if (!atom && !KiCopyWideFromUser(name, local, 32)) return 0;
    USER_CLASS_LOCAL *cls = KiFindUserClass(caller->Process, atom, local);
    if (!cls) return 0;
    for (UINT16 i = 1; i < W32K_WINDOW_SLOTS; ++i)
        if (g_window_classes[i] == cls) {
            if (caller->UserGsBase && MmProbeForWrite(caller->UserGsBase + 0x68, 4))
                *(UINT32 *)(caller->UserGsBase + 0x68) = 1412; /* ERROR_CLASS_HAS_WINDOWS */
            return 0;
        }
    USER_CLASS_LOCAL **link = &g_user_classes;
    while (*link && *link != cls) link = &(*link)->Next;
    if (!*link) return 0;
    *link = cls->Next;
    ExFreePool(cls);
    return 1;
}

static UINT64 NtUserGetClassInfoEx(UINT64 *a)
{
    PKTHREAD caller = KeGetCurrentThread();
    if (!caller) return 0;
    /* (HInstance, PUNICODE_STRING name, WNDCLASSEXW *out, ..., BOOL ansi) */
    const UNICODE_STRING *ustr = (const UNICODE_STRING *)a[1];
    UINT8 *out = (UINT8 *)a[2];
    if (!ustr || !MmProbeForRead((UINT64)ustr, sizeof(*ustr)) ||
        !out || !MmProbeForWrite((UINT64)out, 80))
        return 0;

    WCHAR stackname[32];
    UINT16 atom=(!ustr->Length && (UINT64)ustr->Buffer<=0xffff) ? (UINT16)(UINT64)ustr->Buffer : 0;
    UINT32 chars=ustr->Length/2;
    if (chars>31 || (ustr->Length&1)) return 0;
    for (UINT32 i=0;i<chars;i++) {
        if (!MmProbeForRead((UINT64)(ustr->Buffer+i),sizeof(WCHAR))) return 0;
        stackname[i]=ustr->Buffer[i];
    }
    stackname[chars]=0;
    for (USER_CLASS_LOCAL *cls=g_user_classes;cls;cls=cls->Next) {
        if (cls->Process!=caller->Process ||
            (a[0] && cls->Instance && a[0]!=cls->Instance) ||
            (atom ? cls->Atom!=atom : !KiWideEqual(cls->Name,stackname))) continue;
        memset(out,0,80);
        *(UINT32 *)(out+0)=80;
        *(UINT32 *)(out+4)=cls->Style;
        *(UINT64 *)(out+8)=cls->WndProc;
        *(UINT32 *)(out+16)=cls->ClassExtra;
        *(UINT32 *)(out+20)=cls->WndExtra;
        *(UINT64 *)(out+24)=cls->Instance;
        *(UINT64 *)(out+32)=cls->Icon;
        *(UINT64 *)(out+40)=cls->Cursor;
        *(UINT64 *)(out+48)=cls->BackgroundBrush;
        *(UINT64 *)(out+56)=cls->MenuName;
        *(UINT64 *)(out+64)=atom ? cls->ClassName : (UINT64)ustr->Buffer;
        *(UINT64 *)(out+72)=cls->SmallIcon;
        return cls->Atom;
    }
    return 0;
}

/* Window properties: a small fixed table keyed by (hwnd, name pointer). */
#define USER_MAX_PROPS 128
typedef struct _USER_PROP_LOCAL {
    UINT64 Hwnd;
    UINT64 Name;   /* MAKEINTATOM or string pointer as passed */
    UINT64 Value;
    BOOLEAN Used;
} USER_PROP_LOCAL;

static USER_PROP_LOCAL g_user_props[USER_MAX_PROPS];

static UINT64 NtUserSetProp(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    UINT64 hwnd = a[0];
    UINT64 name = a[1];
    UINT64 value = a[2];
    for (int i = 0; i < USER_MAX_PROPS; i++) {
        if (g_user_props[i].Used && g_user_props[i].Hwnd == hwnd &&
            g_user_props[i].Name == name) {
            g_user_props[i].Value = value;
            return 1;
        }
    }
    for (int i = 0; i < USER_MAX_PROPS; i++) {
        if (g_user_props[i].Used)
            continue;
        g_user_props[i].Used = TRUE;
        g_user_props[i].Hwnd = hwnd;
        g_user_props[i].Name = name;
        g_user_props[i].Value = value;
        return 1;
    }
    return 0;
}

static UINT64 NtUserGetProp(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    UINT64 hwnd = a[0];
    UINT64 name = a[1];
    for (int i = 0; i < USER_MAX_PROPS; i++)
        if (g_user_props[i].Used && g_user_props[i].Hwnd == hwnd &&
            g_user_props[i].Name == name)
            return g_user_props[i].Value;
    return 0;
}

static UINT64 NtUserRemoveProp(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    UINT64 hwnd = a[0];
    UINT64 name = a[1];
    for (int i = 0; i < USER_MAX_PROPS; i++)
        if (g_user_props[i].Used && g_user_props[i].Hwnd == hwnd &&
            g_user_props[i].Name == name) {
            memset(&g_user_props[i], 0, sizeof(g_user_props[i]));
            return 1;
        }
    return 0;
}

/* Per-window longs live behind the window head inside its arena slot. */
#define WINDOW_LONG_BASE 0x60
#define WINDOW_LONG_COUNT 16

/* Offsets inside the client-visible window head that the genuine user32
 * dereferences directly (decoded from its GWL getter and IsWindowVisible):
 * style/+0x30, exStyle/+0x34, fnid-state/+0x42, cbWndExtra/+0xE8,
 * hWndParent/+0x100, WndProc/+0x148, and the window bytes at +0x168. */
#define WND_STYLE_OFF     0x30
#define WND_EXSTYLE_OFF   0x34
static UINT64 g_window_menus[W32K_WINDOW_SLOTS];
#define WND_FNID_OFF      0x42
#define WND_WND_EXTRA_OFF 0xE8
#define WND_PARENT_OFF    0x100
#define WND_WNDPROC_OFF   0x148
#define WND_WINBYTES_OFF  0x168
#define WS_VISIBLE_       0x10000000u

/*
 * NtUserCreateWindowEx receives the class name as a LARGE_STRING (not a
 * UNICODE_STRING): { ULONG Length; ULONG MaximumLength:31, bAnsi:1;
 * PVOID Buffer; }. When the caller passed an atom rather than a string,
 * user32 sets Length = 0 and stuffs the atom into Buffer, which is exactly
 * what win32k tests. Resolve either form against the class registry.
 */
static USER_CLASS_LOCAL *KiClassForCreate(UINT64 class_arg)
{
    PKTHREAD caller = KeGetCurrentThread();
    if (!caller) return NULL;
    if (!class_arg)
        return NULL;

    /* An atom may also arrive directly in the argument slot. */
    UINT16 atom = 0;
    if ((class_arg & ~0xFFFFULL) == 0) {
        atom = (UINT16)class_arg;
    } else {
        if (!MmProbeForRead(class_arg, 16))
            return NULL;
        UINT32 length = *(const UINT32 *)class_arg;
        UINT64 buffer = *(const UINT64 *)(class_arg + 8);
        UINT32 ansi = (*(const UINT32 *)(class_arg + 4)) >> 31;

        if (buffer && (buffer & ~0xFFFFULL) == 0) {
            atom = (UINT16)buffer; /* atom form: Buffer holds the atom */
        } else if (length && buffer) {
            /* String form: match the registered class by name. */
            WCHAR local[32];
            UINT32 chars = 0;
            if (ansi) {
                UINT32 n = length > 31 ? 31 : length;
                if (!MmProbeForRead(buffer, n))
                    return NULL;
                for (UINT32 i = 0; i < n; i++)
                    local[i] = (WCHAR)(UINT8)((const char *)buffer)[i];
                chars = n;
            } else {
                UINT32 n = length / 2;
                if (n > 31)
                    n = 31;
                if (!MmProbeForRead(buffer, (UINT64)n * sizeof(WCHAR)))
                    return NULL;
                memcpy(local, (const void *)buffer, (UINT64)n * sizeof(WCHAR));
                chars = n;
            }
            local[chars] = 0;
            return KiFindUserClass(caller->Process, 0, local);
        }
    }
    return atom ? KiFindUserClass(caller->Process, atom, NULL) : NULL;
}

/* Publish the fields client-side user32 reads without a syscall. */
static void KiPublishWindowState(UINT64 window, UINT32 style, UINT32 exstyle,
                                 UINT64 parent, USER_CLASS_LOCAL *cls)
{
    *(UINT32 *)(window + WND_STYLE_OFF) = style;
    *(UINT32 *)(window + WND_EXSTYLE_OFF) = exstyle;
    *(UINT16 *)(window + WND_FNID_OFF) = 0;
    if (cls) {
        *(UINT32 *)(window + WND_WND_EXTRA_OFF) = cls->WndExtra;
        *(UINT64 *)(window + WND_WNDPROC_OFF) = cls->WndProc;
    } else {
        *(UINT32 *)(window + WND_WND_EXTRA_OFF) = 0x40;
    }
    *(UINT64 *)(window + WND_PARENT_OFF) = parent;
}

/* Private client contract: hwnd, class index, value, write flag. */
static UINT64 NtUserClassLong(UINT64 *a)
{
    BOOLEAN icon_read = !a[3] && ((INT32)a[1] == -14 || (INT32)a[1] == -34);
    if (!KiUserWindowValid(a[0], !icon_read)) return 0;
    USER_CLASS_LOCAL *cls=g_window_classes[(UINT16)a[0]];
    if (!cls) return 0;
    INT32 index=(INT32)a[1]; UINT64 old=0;
    switch(index) {
    case -14: old=cls->Icon; if(a[3])cls->Icon=a[2]; break;
    case -34: old=cls->SmallIcon; if(a[3])cls->SmallIcon=a[2]; break;
    case -32: if (!a[3]) old=cls->Atom; break; /* GCW_ATOM is read-only. */
    case -24: old=cls->WndProc; if(a[3])cls->WndProc=a[2]; break;
    case -10: old=cls->BackgroundBrush; if(a[3])cls->BackgroundBrush=a[2]; break;
    case -26: old=cls->Style; if(a[3])cls->Style=(UINT32)a[2]; break;
    case -16: old=cls->WndExtra; if(a[3])cls->WndExtra=(UINT32)a[2]; break;
    case -8: old=cls->Instance; if(a[3])cls->Instance=a[2]; break;
    default: break;
    }
    if (a[3] && (index == -14 || index == -34) && old != a[2]) {
        for (UINT16 i = 1; i < W32K_WINDOW_SLOTS; ++i)
            if (g_window_classes[i] == cls && (W32kWindowStyle(i) & 0xc00000u) == 0xc00000u)
                W32kInvalidateFrame(i);
    }
    return old;
}

static void W32kSetStyle(UINT16 slot, UINT32 style);
static UINT32 W32kWindowExStyle(UINT16 slot);
static void W32kSetExStyle(UINT16 slot, UINT32 style);
static BOOLEAN KiSetWindowLong(UINT64 hwnd, INT32 index, INT64 value,
                               INT64 *old)
{
    UINT16 slot = (UINT16)(hwnd & 0xFFFF);
    if (!KiUserWindowValid(hwnd, TRUE)) return FALSE;
    if (index == -16) {
        UINT32 *style=(UINT32*)(PROCESS_USER_OBJECT_ARENA_VA+(UINT64)slot*0x200+WND_STYLE_OFF);
        *old=W32kWindowStyle(slot);*style=(UINT32)value;W32kSetStyle(slot,(UINT32)value);return TRUE;
    }
    if (index == -20) { /* GWL_EXSTYLE */
        UINT64 address = PROCESS_USER_OBJECT_ARENA_VA + (UINT64)slot * 0x200 + WND_EXSTYLE_OFF;
        if (!MmProbeForWrite(address, sizeof(UINT32))) return FALSE;
        *old = W32kWindowExStyle(slot);
        *(UINT32 *)address = (UINT32)value;
        W32kSetExStyle(slot, (UINT32)value);
        return TRUE;
    }
    if (index == -4) { /* GWLP_WNDPROC: message dispatch must see subclassing. */
        UINT64 *proc = (UINT64 *)(PROCESS_USER_OBJECT_ARENA_VA +
                                  (UINT64)slot * 0x200 + WND_WNDPROC_OFF);
        if (!MmProbeForWrite((UINT64)proc, 8)) return FALSE;
        *old = (INT64)*proc;
        *proc = (UINT64)value;
        return TRUE;
    }
    if (index >= 0 || index < -WINDOW_LONG_COUNT) return FALSE;
    INT64 *longs = (INT64 *)(PROCESS_USER_OBJECT_ARENA_VA +
                             (UINT64)slot * 0x200 + WINDOW_LONG_BASE +
                             (UINT64)(-index - 1) * 8);
    if (!MmProbeForWrite((UINT64)longs, 8))
        return FALSE;
    *old = *longs;
    *longs = value;
    return TRUE;
}

static UINT64 NtUserSetWindowLong(UINT64 *a)
{
    INT64 old = 0;
    if (KiSetWindowLong(a[0], (INT32)a[1], (INT64)a[2], &old))
        return (UINT64)old;
    return 0;
}
static UINT64 KiWindowProcOf(UINT64 hwnd);
static UINT64 NtUserGetWindowLong(UINT64 *a)
{
    UINT16 slot = (UINT16)(a[0] & 0xffff);
    if (!KiUserWindowValid(a[0], (INT32)a[1] == -4)) return 0;
    if ((INT32)a[1] == -4) return KiWindowProcOf(a[0]);
    if ((INT32)a[1] == -16) return W32kWindowStyle(slot);
    if ((INT32)a[1] == -20) return W32kWindowExStyle(slot);
    return 0;
}
/* ------------------------------------------------------------------ */
/* Screen composition lives in UserScreen.inc: z-order, frames, pointer */
/* ------------------------------------------------------------------ */
/* This part owns the window records and the services that change them; the
 * screen itself - the desktop backdrop, the Windows 10 frame, the z-order and
 * input routing - is the window manager in UserScreen.inc. Window geometry is
 * kept there as the single source of truth, which is why the calls below
 * forward geometry changes instead of storing a second copy. */

#define WINPAINT_SLOTS    W32K_WINDOW_SLOTS


static UINT64 NtUserShowWindow(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    if (W32kMessageOnly((UINT16)a[0])) return 0;
    UINT16 slot = (UINT16)(a[0] & 0xFFFF);
    UINT32 cmd = (UINT32)a[1] & 0xF;
    BOOLEAN was_visible = (W32kWindowStyle(slot) & WS_VISIBLE_) != 0;
    if (slot && slot < WINPAINT_SLOTS) {
        UINT64 window = PROCESS_USER_OBJECT_ARENA_VA + (UINT64)slot * 0x200;
        if (MmProbeForWrite(window + WND_STYLE_OFF, sizeof(UINT32))) {
            UINT32 *style = (UINT32 *)(window + WND_STYLE_OFF);
            if (cmd == 0) /* SW_HIDE */
                *style &= ~WS_VISIBLE_;
            else
                *style |= WS_VISIBLE_;
        }
    }
    /* Becoming visible makes the whole window invalid, which is what turns
     * into the window's first WM_PAINT. */
    if (cmd == 0)
        KiUserValidateWindow(slot);
    else
        KiUserInvalidateWindow(slot);
    W32kShowWindow(a[0], cmd);
    KeTrace("[user] ShowWindow(HWND %p, cmd %lu)\n", (void *)a[0],
          (unsigned long)cmd);
    return was_visible;
}

static BOOLEAN W32kApplyWindowGeometry(UINT64 hwnd, INT32 x, INT32 y,
                                       UINT32 width, UINT32 height);
static void W32kSendWindowMessage(UINT16 slot, UINT32 message, UINT64 wparam,
                                  INT64 lparam);
static BOOLEAN KiSendResizeToWindowProc(UINT64 hwnd, INT64 size);
typedef struct {
    UINT64 Window, InsertAfter;
    INT32 X, Y, Width, Height;
    UINT32 Flags;
} USER_WINDOW_POS;
static BOOLEAN KiSendWindowPosition(const USER_WINDOW_POS *position, BOOLEAN resized);

static INT64 KiWindowSizeParam(UINT16 slot)
{
    INT32 x, y, width, height;
    W32kClientOrigin(slot, &x, &y, &width, &height);
    return (UINT32)(((UINT32)(UINT16)height << 16) | (UINT16)width);
}

static UINT64 NtUserSetWindowPos(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    /* Genuine win32k argument order: (hwnd, hWndInsertAfter, x, y,
     * cx, cy, flags). SWP_NOSIZE=0x1, SWP_NOMOVE=0x2, SWP_NOZORDER=0x4,
     * SWP_NOREDRAW=0x8, SWP_SHOWWINDOW=0x40, SWP_HIDEWINDOW=0x80. */
    UINT32 flags = (UINT32)a[6];
    if (W32kMessageOnly((UINT16)a[0]))
        flags &= ~0xc0u; /* Message-only windows have no visibility state. */
    UINT16 slot = (UINT16)(a[0] & 0xFFFF);

    /* Repeated SWP_SHOWWINDOW must not restore a minimized window or
     * schedule another paint while the application is laying out controls. */
    if (W32kWindowStyle(slot)&WS_VISIBLE_) flags &= ~0x40u;
    else flags &= ~0x80u;
    /* Visibility lives in the shared window record, which is what
     * IsWindowVisible reads without a syscall. */
    if (flags & 0xC0) {
        UINT64 window = PROCESS_USER_OBJECT_ARENA_VA + (UINT64)slot * 0x200;
        if (MmProbeForWrite(window + WND_STYLE_OFF, sizeof(UINT32))) {
            UINT32 *style = (UINT32 *)(window + WND_STYLE_OFF);
            if (flags & 0x40)
                *style |= WS_VISIBLE_;
            if (flags & 0x80)
                *style &= ~WS_VISIBLE_;
        }
        if (flags & 0x80)
            KiUserValidateWindow(slot);
    }

    /* Geometry belongs to the window manager; a SWP_NOMOVE or SWP_NOSIZE
     * request only changes what it names, so the rest is read back first. */
    INT32 x = 0, y = 0;
    UINT32 w = 0, h = 0;
    BOOLEAN notify_resize = FALSE, notify_position = FALSE;
    if (W32kWindowLocalRect(slot, &x, &y, &w, &h)) {
        /* W32kWindowRect is in screen coordinates for GetWindowRect. The
         * stored coordinates passed to W32kMoveWindow are parent-client
         * coordinates for child windows, so SWP_NOMOVE must preserve the
         * window record's local position instead of round-tripping screen
         * coordinates through it. */
        if (!(flags & 0x2)) {
            notify_position |= x != (INT32)a[2] || y != (INT32)a[3];
            x = (INT32)a[2];
            y = (INT32)a[3];
        }
        if (!(flags & 0x1)) {
            notify_position |= w != (UINT32)a[4] || h != (UINT32)a[5];
            w = (UINT32)a[4];
            h = (UINT32)a[5];
        }
        notify_resize = W32kApplyWindowGeometry(a[0], x, y, w, h);
    }
    if (notify_resize && !(flags & 0x8) && (W32kWindowStyle(slot) & WS_VISIBLE_))
        KiUserInvalidateWindow(slot);
    /* Keep compositor visibility in step with the shared style bits. */
    if (flags & 0x80) W32kShowWindow(a[0], 0);
    else if (flags & 0x40) W32kShowWindow(a[0], (flags & 0x10) ? 8 : 5);
    if (!(flags & 0x4)) W32kSetZOrder(slot, a[1]);

    /* Moving a retained surface needs no client repaint. A frame change
     * can alter the client origin even when the outer dimensions match. */
    if ((flags & 0x20) && !(flags & 0x8)) {
        W32kInvalidateFrame(slot);
        KiUserInvalidateWindow(slot);
    }
    KeTrace("[wpos] hwnd=%p after=%p rect=%ld,%ld %lux%lu flags=0x%lx\n",
          (void *)a[0], (void *)a[1], (long)(INT32)a[2], (long)(INT32)a[3],
          (unsigned long)(UINT32)a[4], (unsigned long)(UINT32)a[5],
          (unsigned long)flags);
    if (notify_position || (flags & 0xe0) || !(flags & 0x4)) {
        USER_WINDOW_POS position = {a[0], a[1], x, y, (INT32)w, (INT32)h, flags};
        /* Window procedures use the position notification to update cached
         * layout before they handle the corresponding WM_SIZE. */
        if (KiSendWindowPosition(&position, notify_resize))
            return 1;
    }
    if (notify_resize) {
        INT64 size = KiWindowSizeParam(slot);
        /* A same-thread resize must be delivered before the caller can lay
         * out the same child again. Queuing it exposes stale dimensions. */
        if (KiSendResizeToWindowProc(a[0], size))
            return 1;
        W32kSendWindowMessage(slot, 0x0005, 0, size);
    }
    return 1;
}


static UINT64 NtUserMoveWindow(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE))
        return 0;
    UINT64 position[7] = {
        a[0], 0, a[1], a[2], a[3], a[4], 0x14u | (a[5] ? 0 : 0x8u)
    };
    return NtUserSetWindowPos(position);
}

/* (hwnd, const RECT *rect, BOOL erase). The update region is whole-window, so
 * a partial rectangle just marks the window dirty. */
static UINT64 NtUserInvalidateRect(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    KiUserInvalidateWindow((UINT16)(a[0] & 0xFFFF));
    return 1;
}

/* (hwnd, const RECT *rect) */
static UINT64 NtUserValidateRect(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    KiUserValidateWindow((UINT16)(a[0] & 0xFFFF));
    return 1;
}

/* (hwnd, const RECT *rect, HRGN rgn, UINT flags): RDW_INVALIDATE=0x1,
 * RDW_VALIDATE=0x8. */
static UINT64 NtUserRedrawWindow(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    UINT32 flags = (UINT32)a[3];
    if (flags & 0x8)
        KiUserValidateWindow((UINT16)(a[0] & 0xFFFF));
    else if (flags & 0x1)
        KiUserInvalidateWindow((UINT16)(a[0] & 0xFFFF));
    return 1;
}

/* (hwnd, RECT *out, BOOL erase): the update rectangle in client coordinates,
 * empty when the window is clean. */
static UINT64 NtUserGetUpdateRect(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE)) return 0;
    UINT16 slot = (UINT16)(a[0] & 0xFFFF);
    BOOLEAN dirty = slot && slot < USER_PAINT_SLOTS && g_window_update[slot];
    INT32 *rect = (INT32 *)a[1];
    if (rect && MmProbeForWrite((UINT64)rect, 16)) {
        INT32 x = 0, y = 0, w = 0, h = 0;
        if (dirty && W32kWindowExists(slot))
            W32kClientOrigin(slot, &x, &y, &w, &h);
        rect[0] = 0;
        rect[1] = 0;
        rect[2] = w;
        rect[3] = h;
    }
    return dirty ? 1 : 0;
}

static BOOLEAN KiSendToWindowProc(UINT64 hwnd, UINT32 message, UINT64 wparam,
                                  INT64 lparam);

static UINT64 NtUserUpdateWindow(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], TRUE))
        return 0;
    UINT16 slot = (UINT16)(a[0] & 0xFFFF);
    if (slot < USER_PAINT_SLOTS && g_window_update[slot] &&
        !KiSendToWindowProc(a[0], 0x000F, 0, 0))
        return 0;
    return 1;
}
static UINT64 NtUserPostMessage(UINT64 *a)
{
    if ((UINT32)a[1] == 0x0012) {
        const char *mod = 0;
        UINT64 base = 0, ret = 0;
        if (MmProbeForRead(g_service_user_rsp, sizeof(UINT64)))
            ret = *(volatile UINT64 *)g_service_user_rsp;
        if (ret && LdrDescribeUserAddress(ret, &mod, &base))
            KeLog("[user] PostQuitMessage exit_code=%lu tid=%lu from %s+0x%lx\n",
                  (unsigned long)a[2],
                  (unsigned long)(KeGetCurrentThread() ? KeGetCurrentThread()->ThreadId : 0),
                  mod, (unsigned long)(ret - base));
        else
            KeLog("[user] PostQuitMessage exit_code=%lu tid=%lu caller=%p\n",
                  (unsigned long)a[2],
                  (unsigned long)(KeGetCurrentThread() ? KeGetCurrentThread()->ThreadId : 0),
                  (void *)(ULONG_PTR)ret);
    }
    return KiUserEnqueueMessage(a[0], (UINT32)a[1], a[2], (INT64)a[3],
                                0, 0);
}

/* Continuation codes carried in KTHREAD.CallbackContinue. */
#define CB_CONT_CREATE_NCCREATE 1 /* next: WM_NCCREATE result handling   */
#define CB_CONT_CREATE_WMCREATE 2 /* next: WM_CREATE result handling     */
#define CB_CONT_DESTROY_CHILDREN 4
#define CB_CONT_DESTROY_FINAL    5
#define CB_CONT_SIMPLE          3 /* hand the WndProc result to the caller */
#define CB_CONT_RESIZE          6 /* return success to SetWindowPos */
#define CB_CONT_WINDOWPOS_SIZE  7 /* WM_WINDOWPOSCHANGED followed by WM_SIZE */
#define CB_CONT_CAPTURE         8 /* return capture API result after notification */

/* The kernel->user callback machinery is defined further down (it needs the
 * loader's stub arena); the message services here are its first users. */
static BOOLEAN KiStartUserCallback(UINT64 target, UINT64 a1, UINT64 a2,
                                   UINT64 a3, UINT64 a4, UINT64 continuation,
                                   UINT64 window, UINT64 msg, UINT64 lparam);

/*
 * Synchronous message delivery: SendMessage (NtUserMessageCall) and the message
 * pump's DispatchMessage both have to run the target window's procedure and
 * hand its LRESULT back to the caller. Both used to return 0 without calling
 * anything, which silently voided every SendMessage the shell makes -- and a
 * message pump whose DispatchMessage does nothing can never advance a window's
 * state machine. Both now go through the kernel->user callback path that
 * window creation already uses.
 */
static UINT64 KiWindowProcOf(UINT64 hwnd)
{
    UINT16 slot = (UINT16)(hwnd & 0xFFFF);
    if (!KiUserWindowValid(hwnd, TRUE))
        return 0;
    UINT64 window = PROCESS_USER_OBJECT_ARENA_VA + (UINT64)slot * 0x200;
    if (!MmProbeForRead(window + WND_WNDPROC_OFF, sizeof(UINT64)))
        return 0;
    return *(volatile UINT64 *)(window + WND_WNDPROC_OFF);
}

/* Returns TRUE when the callback was armed; the result then reaches the caller
 * through NtCallbackReturn, so the service's own return value is unused. */
static BOOLEAN KiStartUserCallback(UINT64 target, UINT64 a1, UINT64 a2,
                                   UINT64 a3, UINT64 a4, UINT64 continuation,
                                   UINT64 window, UINT64 msg, UINT64 lparam);
static BOOLEAN KiSendToWindowProc(UINT64 hwnd, UINT32 message, UINT64 wparam,
                                  INT64 lparam)
{
    UINT64 proc = KiWindowProcOf(hwnd);
    PKTHREAD caller = KeGetCurrentThread();
    /* Receiver-thread scheduling for cross-thread SendMessage is not present.
     * Never execute another GUI thread's window procedure on the caller. */
    if (!proc || !caller || g_window_owner[(UINT16)hwnd] != caller->ThreadId)
        return FALSE;
    return KiStartUserCallback(proc, hwnd, message, wparam, (UINT64)lparam,
                               CB_CONT_SIMPLE, hwnd, message, (UINT64)lparam);
}

static BOOLEAN KiSendResizeToWindowProc(UINT64 hwnd, INT64 size)
{
    PKTHREAD caller = KeGetCurrentThread();
    if (!caller || g_window_owner[(UINT16)hwnd] != caller->ThreadId)
        return FALSE;
    UINT64 proc = KiWindowProcOf(hwnd);
    return proc && KiStartUserCallback(proc, hwnd, 0x0005, 0, (UINT64)size,
                                        CB_CONT_RESIZE, hwnd, 0x0005,
                                        (UINT64)size);
}

static UINT64 NtUserMessageCall(UINT64 *a)
{
    UINT64 hwnd = a[0];
    UINT32 message = (UINT32)a[1];
    UINT32 type = (UINT32)a[5];

    static UINT8 logged;
    if (logged < 32 || message == 0x111) {
        logged++;
        KeTrace("[user] MessageCall(hwnd=%p, msg=0x%x, wp=%p, lp=%p, "
              "type=0x%lx)\n", (void *)hwnd, (unsigned)message, (void *)a[2],
              (void *)a[3], (unsigned long)type);
    }
    if (message == 0x10) KiDumpUserStack(g_service_user_rsp);
    if (KiSendToWindowProc(hwnd, message, a[2], (INT64)a[3]))
        return 0; /* the WndProc's result is returned by NtCallbackReturn */
    return 0;
}

static UINT64 NtUserDispatchMessage(UINT64 *a)
{
    const USER_MSG_LOCAL *msg = (const USER_MSG_LOCAL *)a[0];
    if (!msg || !MmProbeForRead((UINT64)msg, sizeof(*msg)))
        return 0;
    if (msg->Message == WM_TIMER_ && msg->LParam) {
        PKTHREAD thread = KeGetCurrentThread();
        USER_MSG_QUEUE *queue = KiUserQueueForThread(thread ? thread->ThreadId : 0);
        if (!queue) return 0;
        for (UINT32 i = 0; i < USER_MAX_QUEUE_TIMERS; ++i) {
            const USER_WINDOW_TIMER *timer = &queue->Timers[i];
            if (timer->Period && timer->Id == msg->WParam && timer->Window == msg->Hwnd &&
                timer->Callback == (UINT64)msg->LParam) {
                KiStartUserCallback(timer->Callback, msg->Hwnd, WM_TIMER_, msg->WParam,
                    msg->Time, CB_CONT_SIMPLE, msg->Hwnd, WM_TIMER_, msg->Time);
                break;
            }
        }
        return 0;
    }
    /* A thread message (hwnd == 0) has no window procedure to run. */
    if (!msg->Hwnd)
        return 0;
    if (KiSendToWindowProc(msg->Hwnd, msg->Message, msg->WParam, msg->LParam))
        return 0;
    return 0;
}
static UINT64 NtUserTranslateMessage(UINT64 *a)
{
    const USER_MSG_LOCAL *msg = (const USER_MSG_LOCAL *)a[0];
    if (!msg || !MmProbeForRead(a[0], sizeof(*msg))) return 0;
    if (msg->Message != 0x100 && msg->Message != 0x104) return 0;
    if (!(msg->Private & 0x10000)) return 0;
    /* Deliver a translated character before the next raw key transition;
     * otherwise an already queued Enter could run before pending digits. */
    return KiUserEnqueueMessagePrivate(msg->Hwnd,
        msg->Message == 0x104 ? 0x106 : WM_CHAR,
        msg->Private & 0xffff, msg->LParam, msg->PtX, msg->PtY, 0, TRUE);
}
static UINT64 NtUserTranslateAccelerator(UINT64 *a) { return 0; }
static USER_MSG_QUEUE *KiUserTimerQueue(UINT64 hwnd)
{
    PKTHREAD thread = KeGetCurrentThread();
    if (!thread || (hwnd && (!KiUserWindowValid(hwnd, TRUE) ||
                             KiUserWindowOwner(hwnd) != thread->ThreadId)))
        return NULL;
    return KiUserQueueForThread(thread->ThreadId);
}

static UINT64 NtUserSetTimer(UINT64 *a)
{
    UINT64 hwnd = a[0], id = a[1], callback = a[3];
    if (callback && !MmProbeForRead(callback, 1)) return 0;
    UINT64 ms = (UINT32)a[2];
    if (ms < 10) ms = 10;
    if (ms > 0x7fffffff) ms = 0x7fffffff;
    UINT64 period = (ms + 9) / 10;
    UINT64 flags = KiIrqSave();
    USER_MSG_QUEUE *queue = KiUserTimerQueue(hwnd);
    USER_WINDOW_TIMER *entry = NULL, *vacant = NULL;
    if (queue) {
        for (UINT32 i = 0; i < USER_MAX_QUEUE_TIMERS; ++i) {
            USER_WINDOW_TIMER *timer = &queue->Timers[i];
            if (!timer->Period && !vacant) vacant = timer;
            if (timer->Period && timer->Id == id && timer->Window == hwnd) entry = timer;
        }
    }
    if (!entry && vacant) {
        entry = vacant;
        if (!hwnd) {
            /* Generated ids are unique for this hwnd in the owning queue. */
            for (id = 1; ; ++id) {
                BOOLEAN used = FALSE;
                for (UINT32 i = 0; i < USER_MAX_QUEUE_TIMERS; ++i)
                    if (queue->Timers[i].Period && queue->Timers[i].Id == id &&
                        queue->Timers[i].Window == hwnd) used = TRUE;
                if (!used) break;
            }
        }
    }
    if (entry) {
        *entry = (USER_WINDOW_TIMER){id, hwnd, callback, KeGetTickCount() + period, period};
        KiUserSyncInputEvent(queue);
    }
    KiIrqRestore(flags);
    return entry ? (id ? id : 1) : 0;
}

static UINT64 NtUserKillTimer(UINT64 *a)
{
    UINT64 flags = KiIrqSave();
    USER_MSG_QUEUE *queue = KiUserTimerQueue(a[0]);
    BOOLEAN found = FALSE;
    if (queue) {
        for (UINT32 i = 0; i < USER_MAX_QUEUE_TIMERS; ++i) {
            USER_WINDOW_TIMER *timer = &queue->Timers[i];
            if (timer->Period && timer->Id == a[1] && timer->Window == a[0]) {
                *timer = (USER_WINDOW_TIMER){0};
                found = TRUE;
                break;
            }
        }
        if (found) KiUserSyncInputEvent(queue);
    }
    KiIrqRestore(flags);
    return found;
}
static UINT64 NtUserSetActiveWindow(UINT64 *a)
{
    if (a[0] && !KiUserWindowValid(a[0], TRUE))
        return 0;
    UINT64 previous = KiUserWindowHandle(W32kActiveSlot());
    W32kActivateWindow(a[0]);
    return previous;
}
static UINT64 NtUserGetForegroundWindow(UINT64 *a)
{
    (void)a;
    return KiUserWindowHandle(W32kActiveSlot());
}
static UINT64 NtUserQueryWindow(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], FALSE)) return 0;
    /* QueryWindow(hwnd, type): type 0 = thread id, 4 = process id. */
    if ((UINT32)a[1] == 0) return g_window_owner[(UINT16)a[0]];
    if ((UINT32)a[1] == 4) {
        return g_window_process[(UINT16)a[0]]->ProcessId;
    }
    return 0;
}
static UINT64 NtUserGetAncestor(UINT64 *a)
{
    if (!KiUserWindowValid(a[0], FALSE)) return 0;
    UINT16 slot = (UINT16)a[0];
    if (a[1] == 1) {
        UINT16 parent = W32kWindowParent(slot);
        return parent ? KiUserWindowHandle(parent) : 0;
    }
    if (a[1] == 2 || a[1] == 3) return KiUserWindowHandle(W32kRootSlot(slot));
    return 0;
}
static UINT64 NtUserWaitMessage(UINT64 *a)
{
    USER_MSG_LOCAL msg;
    while (!KiUserTakeMessage(&msg, FALSE, 0, 0, 0))
        if (!KiUserWaitForInput()) return 0;
    return 1;
}
/* Desktop/window-station objects are not implemented. Do not return fake
 * handles that clients could later pass to unrelated object services. */
static UINT64 NtUserOpenInputDesktop(UINT64 *a) { (void)a; return 0; }
static UINT64 NtUserOpenWindowStation(UINT64 *a) { (void)a; return 0; }
static UINT64 NtUserSetProcessWindowStation(UINT64 *a) { (void)a; return 0; }
static UINT64 NtUserCloseWindowStation(UINT64 *a) { (void)a; return 0; }
static UINT64 NtUserNotifyWinEvent(UINT64 *a) { return 0; }
static UINT64 NtUserCallHwnd(UINT64 *a) { return 0; }
static UINT64 NtUserCallHwndLock(UINT64 *a) { return 0; }
static UINT64 NtUserCallHwndParam(UINT64 *a) { return 0; }
static UINT64 NtUserCallTwoParam(UINT64 *a) { return 0; }
static UINT64 NtUserEnumDisplayMonitors(UINT64 *a) { return 0; }
/* A desktop is owned by the window manager. Its slot-zero handle is never
 * allocated as an application window or accepted for destruction. */
#define SV_DESKTOP_HWND 0xffff0000ull

static UINT64 NtUserGetDC(UINT64 *a)
{
    UINT64 hwnd = a[0] == SV_DESKTOP_HWND ? 0 : a[0];
    if (hwnd && !KiUserWindowValid(hwnd, TRUE)) return 0;
    /* GetDC(NULL) means the whole screen; GetDC(hwnd) is the client area, which
     * the window manager owns - a client never draws its own caption. */
    INT32 x = 0, y = 0;
    INT32 w = (INT32)GfxFramebuffer.Width, h = (INT32)GfxFramebuffer.Height;
    UINT16 slot = (UINT16)(hwnd & 0xFFFF);
    if (hwnd && slot && W32kWindowExists(slot))
        W32kClientOrigin(slot, &x, &y, &w, &h);
    return W32kAcquireWindowDc(hwnd, x, y, w, h);
}

/* GetDCEx(hwnd, hrgnClip, flags) and GetWindowDC(hwnd) reach the same cached
 * device context; the clipping region and the non-client distinction are not
 * modelled yet. */
static UINT64 NtUserGetDCEx(UINT64 *a)
{
    return NtUserGetDC(a);
}
