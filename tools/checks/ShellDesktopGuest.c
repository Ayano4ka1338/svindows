/* Freestanding x64 guest check. Link user32 before kernel32 so the class
 * is registered with the same window manager that creates the HWND. */
#include "../../user/w/comctl32/Comctl32.h"

typedef struct tray tray;
typedef struct {
    void *qi, *add, *release, *state, *get;
    LONG (*register_window)(tray *, HWND);
} methods;
struct tray {const methods *vt;};
typedef struct { const void *root; BOOL recursive; } watch;

#define IMPORT __declspec(dllimport)
IMPORT HWND SHCreateDesktop(tray *);
IMPORT BOOL SHDesktopMessageLoop(HWND);
IMPORT HWND GetShellWindow(void);
IMPORT BOOL SetShellWindow(HWND);
IMPORT LONG NtDisplayString(const char *);
IMPORT void ExitProcess(DWORD);
IMPORT DWORD SHChangeNotifyRegister(HWND, int, LONG, UINT, int, const watch *);
IMPORT BOOL SHChangeNotifyDeregister(DWORD);
IMPORT BOOL SignalFileOpen(const void *);
IMPORT void SHChangeNotify(LONG, UINT, const void *, const void *);
IMPORT HANDLE SHChangeNotification_Lock(HANDLE, DWORD, void ***, LONG *);
IMPORT BOOL SHChangeNotification_Unlock(HANDLE);
IMPORT BOOL SHGetPathFromIDListW(const void *, WCHAR *);
typedef struct { WORD length, version; DWORD flags, filter; } cabinet;
IMPORT BOOL ReadCabinetState(cabinet *, int);
IMPORT BOOL WriteCabinetState(const cabinet *);
IMPORT void SHGetSetSettings(DWORD *, DWORD, BOOL);
IMPORT void ShellDDEInit(BOOL);
IMPORT HWND FindWindowW(const WCHAR *, const WCHAR *);
IMPORT ATOM GlobalAddAtomW(const WCHAR *);
IMPORT ATOM GlobalDeleteAtom(ATOM);

typedef unsigned long long bytes64;
IMPORT BOOL GetDiskFreeSpaceW(const WCHAR *, DWORD *, DWORD *, DWORD *, DWORD *);
IMPORT BOOL GetDiskFreeSpaceExW(const WCHAR *, bytes64 *, bytes64 *, bytes64 *);

static BOOL check_display(void)
{
    SV_DISPLAY_DEVICEW adapter, monitor;
    SV_DEVMODEW mode;
    adapter.cb = sizeof(adapter);
    monitor.cb = sizeof(monitor);
    mode.dmSize = sizeof(mode);
    if (!EnumDisplayDevicesW(NULL, 0, &adapter, 0) || !(adapter.StateFlags & 4) ||
        !EnumDisplayDevicesW(adapter.DeviceName, 0, &monitor, 0) ||
        !(monitor.StateFlags & 1) || EnumDisplayDevicesW(NULL, 1, &adapter, 0))
        return FALSE;
    if (!EnumDisplaySettingsW(adapter.DeviceName, (DWORD)-1, &mode) ||
        mode.dmPelsWidth != (DWORD)GetSystemMetrics(SM_CXSCREEN) ||
        mode.dmPelsHeight != (DWORD)GetSystemMetrics(SM_CYSCREEN) ||
        mode.dmBitsPerPel != 32 || EnumDisplaySettingsW(NULL, 1, &mode))
        return FALSE;
    adapter.cb = __builtin_offsetof(SV_DISPLAY_DEVICEW, StateFlags);
    adapter.StateFlags = 0xabcdef;
    return EnumDisplayDevicesW(NULL, 0, &adapter, 0) && adapter.StateFlags == 0xabcdef;
}

static BOOL check_volume(void)
{
    DWORD sectors, bytes, free_count, count;
    bytes64 available, total, free_bytes;
    if (!GetDiskFreeSpaceW(L"C:\\", &sectors, &bytes, &free_count, &count) ||
        !GetDiskFreeSpaceExW(L"C:\\", &available, &total, &free_bytes)) return FALSE;
    bytes64 unit = (bytes64)sectors * bytes;
    return unit && count && free_count <= count && total == count * unit &&
           available == free_count * unit && available == free_bytes &&
           !GetDiskFreeSpaceExW(L"Z:\\", &available, NULL, NULL);
}

static HWND registered;
static DWORD cookie;
static BOOL link_activated;
static UINT dropdowns,button_clicks;
static int delivered, connected, scrolled, opened;
static LONG record_window(tray *self, HWND window) { registered = window; return 0; }
static const methods table = {0,0,0,0,0,record_window};
static const WCHAR deleted[] = L"C:\\gone.txt";

IMPORT BOOL IsWindowInDestroy(HWND);
static HWND destroy_target;
static BOOL seen_destroy;
static unsigned power_events;
static LRESULT receive(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == 2 && window == destroy_target)
        seen_destroy = IsWindowInDestroy(window);
    if (msg == 0x218 && wp == 0x8013 && lp) {
        const DWORD *change = (const DWORD *)lp;
        if (change[0] == 0x5d3e9a59 && change[4] == 4 && change[5] == 0)
            power_events |= 1;
        if (change[0] == 0x245d8541 && change[4] == 16 &&
            change[5] == 0x381b4222 && change[8] == 0x2edf60b2)
            power_events |= 2;
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp)==74 && HIWORD(wp)==BN_CLICKED) ++button_clicks;
    if (msg == 0x4e && lp) {
        struct { HWND sender; UINT_PTR id; UINT code; } *header = (void *)lp;
        if (header->code == (UINT)-177 && header->id == 73) {
            LVITEMW *item = (LVITEMW *)(header + 1);
            if (item->lParam == 42 && item->iItem == 6) {
                item->pszText = L"Callback";
                item->iImage = 7;
            }
            return 0;
        }
        if (header->code == BCN_DROPDOWN && header->id==74) {
            RECT *bounds=(RECT *)(header+1);
            if (bounds->right==120 && bounds->bottom==28) ++dropdowns;
        }
        if (header->code == (UINT)-902) {
            int *size = (int *)(header + 1);
            size[1] = 250;
            size[2] = 250;
            return 0;
        }
        if (header->code == (UINT)-4 && header->id == 72) link_activated = TRUE;
    }
    if (msg == 0x115 && wp == 1) { ++scrolled; return 0; }
    if (msg == 0x3e4) {
        connected = TRUE;
        GlobalDeleteAtom((ATOM)lp);
        GlobalDeleteAtom((ATOM)(lp >> 16));
        return 0;
    }
    if (msg == 0x502 && lp == 0x2000) {
        WCHAR path[260];
        if (SHGetPathFromIDListW(*(void **)wp, path)) ++opened;
        return 0;
    }
    if (msg == 0x501) {
        LONG event = 0;
        void **items = NULL;
        HANDLE lock = SHChangeNotification_Lock((HANDLE)wp, (DWORD)lp, &items, &event);
        WCHAR path[260];
        if (lock && items && event == 4 && !items[1] && SHGetPathFromIDListW(items[0], path)) {
            int i = 0;
            while (deleted[i] && path[i] == deleted[i]) ++i;
            if (!deleted[i] && !path[i] && SHChangeNotifyDeregister(cookie)) ++delivered;
        }
        if (!SHChangeNotification_Unlock(lock)) delivered = -1;
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

typedef struct { DWORD guid[4], id; } key;
typedef struct { USHORT type, pad[3]; void *ptr, *tail; } value;
typedef struct store store;
struct store {
    const struct {
        void *query, *add;
        DWORD (*release)(store *);
        LONG (*count)(store *, DWORD *);
        LONG (*at)(store *, DWORD, key *);
        LONG (*get)(store *, const key *, value *);
        LONG (*set)(store *, const key *, const value *);
    } *methods;
};
IMPORT LONG SHGetPropertyStoreForWindow(HWND, const void *, store **);
IMPORT LONG SetWindowRelaunchProperties(HWND, const WCHAR *, const WCHAR *, const WCHAR *, const WCHAR *);
IMPORT LONG PropVariantClear(value *);

static BOOL check_properties(HWND client, HWND desktop)
{
    static const BYTE iid[16] = {0x55,0,0x6d,0x88,0xf2,0x8c,0x46,0x44,
                                 0x8d,2,0xcd,0xba,0x1d,0xbd,0xcf,0x99};
    WCHAR app[] = {'T','e','s','t',0};
    if (SetWindowRelaunchProperties(client, app, L"test.exe", L"test.exe,0", L"Test") < 0)
        return FALSE;
    app[0] = 'Z';
    store *a, *b;
    if (SHGetPropertyStoreForWindow(client, iid, &a) < 0) return FALSE;
    DWORD count = 0;
    key property;
    value data = {0};
    BOOL ok = !a->methods->count(a, &count) && count == 4 &&
              !a->methods->at(a, 3, &property) && property.id == 5 &&
              !a->methods->get(a, &property, &data) && data.type == 31 &&
              data.ptr && *(WCHAR *)data.ptr == 'T';
    PropVariantClear(&data);
    if (SHGetPropertyStoreForWindow(desktop, iid, &b) >= 0) {
        ok = ok && a != b && !b->methods->count(b, &count) && !count;
        b->methods->release(b);
    } else ok = FALSE;
    a->methods->release(a);
    return ok;
}

typedef struct { USHORT format; void *device; DWORD aspect; LONG index; DWORD medium; } format;
typedef struct enumerator enumerator;
struct enumerator {
    const struct {
        void *query, *add;
        DWORD (*release)(enumerator *);
        LONG (*next)(enumerator *, DWORD, format *, DWORD *);
        LONG (*skip)(enumerator *, DWORD);
        LONG (*reset)(enumerator *);
        LONG (*clone)(enumerator *, enumerator **);
    } *methods;
};
IMPORT LONG SHCreateStdEnumFmtEtc(UINT, const format *, enumerator **);

static BOOL check_formats(void)
{
    format items[] = {{1,NULL,1,-1,1},{13,NULL,1,-1,1}};
    enumerator *a, *b;
    if (SHCreateStdEnumFmtEtc(2, items, &a) < 0) return FALSE;
    items[1].format = 0;
    format result;
    BOOL ok = !a->methods->skip(a, 1) && !a->methods->clone(a, &b);
    if (ok) {
        ok = !a->methods->reset(a) && !b->methods->next(b, 1, &result, NULL) &&
             result.format == 13 && b->methods->next(b, 1, &result, NULL) == 1 &&
             !a->methods->next(a, 1, &result, NULL) && result.format == 1;
        b->methods->release(b);
    }
    a->methods->release(a);
    return ok;
}

IMPORT BOOL Shell_GetImageLists(HANDLE *, HANDLE *);
IMPORT int Shell_GetCachedImageIndexW(const WCHAR *, int, UINT);
IMPORT int SHGetIconOverlayIndexW(const WCHAR *, int);
IMPORT BOOL SetScrollRange(HWND, int, int, int, BOOL);
typedef struct {
    int next; DWORD last; BOOL full; POINT points[3]; DWORD ticks[3];
} scroll_data;
IMPORT BOOL DAD_AutoScroll(HWND, scroll_data *, const POINT *);
static BOOL check_scroll(HWND client)
{
    scroll_data data = {0};
    RECT r;
    if (!SetScrollRange(client, 1, 0, 10, FALSE) || !GetClientRect(client, &r)) return FALSE;
    POINT p = {r.right / 2, r.bottom - 1};
    data.last = (DWORD)-100;
    return !DAD_AutoScroll(client, &data, &p) && !DAD_AutoScroll(client, &data, &p)
        && DAD_AutoScroll(client, &data, &p) && scrolled == 1;
}

IMPORT void *GetProcAddress(HANDLE, const char *);
IMPORT HICON ExtractAssociatedIconExW(HINSTANCE, WCHAR *, WORD *, WORD *);
IMPORT BOOL DestroyIcon(HICON);
static BOOL check_resource_icon(void)
{
    WCHAR path[260] = L"C:\\WINDOWS7\\calc.exe";
    WORD index = 0, id = 0;
    HICON icon = ExtractAssociatedIconExW(NULL, path, &index, &id);
    if (!icon) return FALSE;
    BOOL ok = !index && id == 234 && !GetModuleHandleW(path);
    LONG (*scale)(HICON,int,int,HICON *) =
        GetProcAddress(GetModuleHandleW(L"comctl32.dll"),(const char *)393);
    HICON copy=NULL, same=NULL;
    ok=ok && scale && scale(icon,16,16,&copy)==0 && copy && copy!=icon &&
        scale(copy,16,16,&same)==1 && same==copy;
    if (copy && copy!=icon) DestroyIcon(copy);
    return DestroyIcon(icon) && ok;
}

IMPORT LONG SHGetImageList(int, const void *, void **);

typedef struct image_object image_object;
typedef struct {
    LONG (*query)(image_object *, const void *, void **);
    UINT (*addref)(image_object *);
    UINT (*release)(image_object *);
    void *operations[5];
    LONG (*draw)(image_object *, const void *);
    void *remove;
    LONG (*get_icon)(image_object *, int, UINT, HICON *);
    void *after_get_icon[5];
    LONG (*size)(image_object *, int *, int *);
    void *set_size;
    LONG (*count)(image_object *, int *);
    void *other[13];
    LONG (*resize)(image_object *, int, int);
    void *sizes_and_callback[4];
    LONG (*force_present)(image_object *, int, DWORD);
} image_methods;
struct image_object { const image_methods *vt; };

static BOOL check_image_interfaces(void)
{
    static const DWORD iid2[]={0x192b9d83,0x457b50fc,0x822ba090,0xe1dab5a8};
    static const DWORD iid[]={0x46eb5926,0x4017582e,0x99e8df9f,0x5009aa8d};
    image_object *custom=NULL,*small=NULL,*base=NULL;
    if (SHGetImageList(-1,iid2,(void **)&custom)<0 || !custom) return FALSE;
    int w=0,h=0,n=0;
    BOOL ok=custom->vt->resize(custom,20,20)==0 &&
            custom->vt->query(custom,iid,(void **)&base)==0 && base==custom &&
            base->vt->size(base,&w,&h)==0 && w==20 && h==20;
    if (base) base->vt->release(base);
    custom->vt->release(custom);
    if (SHGetImageList(1,iid2,(void **)&small)<0 || !small) return FALSE;
    ok=ok && small->vt->size(small,&w,&h)==0 && w==16 && h==16 &&
       small->vt->count(small,&n)==0 && n>=2 &&
       small->vt->force_present(small,0,1)==0 &&
       small->vt->force_present(small,n,1)<0;
    LONG (*query)(HANDLE,const void *,void **) =
        GetProcAddress(GetModuleHandleW(L"comctl32.dll"),"HIMAGELIST_QueryInterface");
    struct {
        DWORD size;
        HANDLE list;
        int index;
        HDC dc;
        int x,y,cx,cy,src_x,src_y;
        DWORD background,foreground,style,rop,state,frame,effect;
    } params = {0};
    params.size=sizeof(params);
    params.dc=CreateCompatibleDC(NULL);
    HBITMAP image=CreateCompatibleBitmap(params.dc,16,16);
    if (image) SelectObject(params.dc,image);
    base=NULL;
    ok=ok && image && query && query(small,iid,(void **)&base)==0 && base==small &&
       base->vt->draw(base,&params)==0;
    HICON extracted=NULL;
    ok=ok && base->vt->get_icon(base,0,0,&extracted)==0 && extracted &&
       DestroyIcon(extracted);
    params.index=n;
    ok=ok && base->vt->draw(base,&params)<0;
    if (base) base->vt->release(base);
    if (params.dc) DeleteDC(params.dc);
    if (image) DeleteObject(image);
    small->vt->release(small);
    return ok;
}

typedef struct { DWORD size; HICON icon; int system, resource; WCHAR path[260]; } stock_info;
IMPORT LONG SHGetStockIconInfo(int, UINT, stock_info *);
static BOOL check_stock_icons(void)
{
    stock_info file = {sizeof(file)}, folder = {sizeof(folder)};
    BOOL ok = !SHGetStockIconInfo(0,0x101,&file) && file.icon &&
              !SHGetStockIconInfo(3,0x100,&folder) && folder.icon &&
              file.resource != folder.resource && file.path[0] && folder.path[0];
    if (file.icon) DestroyIcon(file.icon);
    if (folder.icon) DestroyIcon(folder.icon);
    return ok;
}
static BOOL check_images(void)
{
    HANDLE large, small;
    int link = SHGetIconOverlayIndexW(NULL, 0x0ffffffe);
    int app = Shell_GetCachedImageIndexW(L"C:\\WINDOWS7\\calc.exe",0,0);
    return app >= 2 && app == Shell_GetCachedImageIndexW(L"C:\\windows7\\CALC.EXE",0,0)
           && link > 0 && link == SHGetIconOverlayIndexW(NULL, 0x0ffffffe)
           && SHGetIconOverlayIndexW(NULL, 0x0fffffff) != link
           && SHGetIconOverlayIndexW(NULL, 0) == -1
           && Shell_GetImageLists(&large, &small) && large && small && large != small &&
           Shell_GetCachedImageIndexW(L"C:\\DESKTEST.EXE", 0, 0) == 0 &&
           Shell_GetCachedImageIndexW(L"C:\\WINDOWS", 0, 0) == 1;
}

IMPORT void *ILCreateFromPathW(const WCHAR *);
IMPORT void ILFree(void *);
IMPORT LONG SHCreateDataObject(void *, UINT, void *const *, void *, const void *, void **);
IMPORT LONG SHGetItemFromDataObject(void *, DWORD, const void *, void **);
IMPORT LONG SHGetIDListFromObject(void *, void **);
IMPORT BOOL ILIsEqual(const void *, const void *);
IMPORT USHORT RtlCaptureStackBackTrace(DWORD, DWORD, void **, DWORD *);

IMPORT LONG SHGetTemporaryPropertyForItem(store *, const key *, value *);
IMPORT LONG SHSetTemporaryPropertyForItem(store *, const key *, const value *);
IMPORT BOOL DAD_SetDragImage(HANDLE, const POINT *);
IMPORT BOOL DAD_DragEnterEx2(HWND, POINT, void *);
IMPORT BOOL DAD_DragMove(POINT);
IMPORT BOOL DAD_ShowDragImage(BOOL);
IMPORT BOOL DAD_DragLeave(void);

static BOOL check_drag(HWND desktop)
{
    HANDLE large, small;
    POINT hot = {2, 2}, start = {50, 50}, end = {80, 80};
    if (!Shell_GetImageLists(&large, &small) || !DAD_SetDragImage(small, &hot)) return FALSE;
    BOOL ok = DAD_DragEnterEx2(desktop, start, NULL) && DAD_DragMove(end)
        && DAD_ShowDragImage(FALSE) && DAD_ShowDragImage(TRUE)
        && DAD_DragLeave() && !DAD_DragMove(start);
    return DAD_SetDragImage(NULL, NULL) && ok;
}

IMPORT HWND GetDlgItem(HWND, int);
IMPORT HWND FindWindowExW(HWND, HWND, const WCHAR *, const WCHAR *);
IMPORT int CompareStringOrdinal(const WCHAR *, int, const WCHAR *, int, BOOL);
IMPORT BOOL SHFindFiles(const void *, const void *);
static BOOL check_file_search(void)
{
    void *folder = ILCreateFromPathW(L"C:\\WINDOWS7");
    if (!folder) return FALSE;
    BOOL launched = SHFindFiles(folder, NULL);
    ILFree(folder);
    if (!launched) return FALSE;
    HWND window = FindWindowW(L"SvFileSearch", NULL);
    HWND mask = GetDlgItem(window, 101), results = GetDlgItem(window, 103);
    BOOL ok = mask && results && SendMessageW(results, 0x1004, 0, 0) > 1;
    SetWindowTextW(mask, L"C:\\WINDOWS7\\calc.exe");
    SendMessageW(window, WM_COMMAND, 102, 0);
    ok = ok && SendMessageW(results, 0x1004, 0, 0) == 1;
    SetWindowTextW(mask, L"C:\\WINDOWS7\\*.missing");
    SendMessageW(window, WM_COMMAND, 102, 0);
    ok = ok && !SendMessageW(results, 0x1004, 0, 0);
    return DestroyWindow(window) && ok;
}

typedef struct {
    DWORD size;
    HWND hwnd;
    UINT callback, edge;
    RECT rect;
    LPARAM param;
} appbar;

IMPORT UINT_PTR SHAppBarMessage(DWORD, appbar *);
IMPORT BOOL SystemParametersInfoA(UINT, UINT, void *, UINT);
IMPORT BOOL SystemParametersInfoW(UINT, UINT, void *, UINT);
static BOOL check_appbars(HWND first)
{
    RECT initial, reserved, restored;
    if (!SystemParametersInfoW(0x30, 0, &initial, 0)) return FALSE;
    HWND second = CreateWindowExW(0, L"NotifyGuest", NULL, WS_POPUP,
        0, 0, 100, 100, NULL, NULL, NULL, NULL);
    if (!second) return FALSE;
    appbar a = {sizeof(a), first, 0x503, 1, initial, 0};
    appbar b = {sizeof(b), second, 0x503, 0, initial, 0};
    a.rect.bottom = initial.top + 32;
    b.rect.right = initial.left + 28;
    BOOL ok = SHAppBarMessage(0, &a) && !SHAppBarMessage(0, &a) &&
        SHAppBarMessage(0, &b) && SHAppBarMessage(3, &a) &&
        SHAppBarMessage(2, &b) && b.rect.top == a.rect.bottom &&
        SHAppBarMessage(3, &b) && SystemParametersInfoW(0x30, 0, &reserved, 0) &&
        reserved.left == b.rect.right && reserved.top == a.rect.bottom;
    b.param = 1;
    ok = ok && SHAppBarMessage(8, &b) && SHAppBarMessage(7, &b) == (UINT_PTR)second;
    DestroyWindow(second);
    ok = ok && !SHAppBarMessage(7, &b);
    SHAppBarMessage(1, &a);
    return ok && SystemParametersInfoW(0x30, 0, &restored, 0) &&
        restored.left == initial.left && restored.top == initial.top;
}

IMPORT LONG GetAppIDRoot(store *, const void *, store **, value *);
static BOOL check_app_id(store *item)
{
    static const BYTE iid[] = {0xd3,0xb0,0x9f,0x7e,0x9f,0x91,7,0x43,
        0xab,0x2e,0x9b,0x18,0x60,0x31,0x0c,0x93};
    key app = {{0x9f4c2855,0x4b399f79,0xd4e1d0a8,0xf3d5e12d},5};
    value input = {31,{0},L"Svindows.Test"}, result = {0};
    store *root = NULL;
    if (SHSetTemporaryPropertyForItem(item, &app, &input) ||
        GetAppIDRoot(item, iid, &root, &result)) return FALSE;
    BOOL ok = root == item && result.type == 31 && result.ptr &&
        ((WCHAR *)result.ptr)[0] == 'S' && ((WCHAR *)result.ptr)[9] == 'T';
    PropVariantClear(&result);
    root->methods->release(root);
    return ok;
}

static BOOL check_selection(void)
{
    static const BYTE data_iid[16] = {0x0e,1,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
    static const BYTE item_iid[16] = {0x1e,0x6d,0x82,0x43,0x18,0xe7,0xee,0x42,
                                      0xbc,0x55,0xa1,0xe2,0x61,0xc3,0x7b,0xfe};
    void *path = ILCreateFromPathW(L"C:\\DESKTEST.EXE"), *copy = NULL;
    store *object = NULL, *item = NULL;
    BOOL ok = path && !SHCreateDataObject(NULL, 1, &path, NULL, data_iid, (void **)&object) &&
        !SHGetItemFromDataObject(object, 0, item_iid, (void **)&item) &&
        !SHGetIDListFromObject(item, &copy) && ILIsEqual(path, copy);
    BOOL appid = ok && check_app_id(item);
    NtDisplayString(appid ? "PASS AppUserModel ID root\n" : "FAIL AppUserModel ID root\n");
    ok = ok && appid;
    store *second = NULL;
    key property = {{12, 3, 4, 5}, 11};
    WCHAR text[] = L"File";
    value input = {31, {0}, text}, result = {0}, empty = {0};
    ok = ok && !SHGetItemFromDataObject(object, 0, item_iid, (void **)&second)
        && !SHSetTemporaryPropertyForItem(item, &property, &input);
    text[0] = 'Z';
    ok = ok && !SHGetTemporaryPropertyForItem(item, &property, &result)
        && result.type == 31 && result.ptr && ((WCHAR *)result.ptr)[0] == 'F'
        && !SHGetTemporaryPropertyForItem(second, &property, &empty) && !empty.type;
    PropVariantClear(&result);
    PropVariantClear(&empty);
    if (second) second->methods->release(second);
    if (item) item->methods->release(item);
    if (object) object->methods->release(object);
    ILFree(path);
    ILFree(copy);
    return ok;
}

typedef struct condition condition;
struct condition {
    const struct {
        void *query, *add;
        DWORD (*release)(condition *);
        void *persist[5];
        LONG (*type)(condition *, DWORD *);
        void *children;
        LONG (*comparison)(condition *, WCHAR **, DWORD *, value *);
        void *semantic, *normalized, *terms;
        LONG (*clone)(condition *, condition **);
    } *vt;
};
IMPORT LONG SHCreateLeafCondition(const key *, DWORD, const value *, const WCHAR *,
                                  const void *, condition **);
IMPORT void CoTaskMemFree(void *);
typedef struct descriptor descriptor;
struct descriptor {
    const struct {
        LONG (*query)(descriptor *, const void *, void **);
        DWORD (*add)(descriptor *);
        DWORD (*release)(descriptor *);
        void *reserved[3];
        union {
            LONG (*name)(descriptor *, WCHAR **);
            LONG (*icon_size)(descriptor *, DWORD *);
        } field;
        void *reserved2[14];
        LONG (*default_view)(descriptor *, DWORD *);
        LONG (*version)(descriptor *, DWORD *);
    } *vt;
};
IMPORT LONG SHGetFolderTypeFromCanonicalName(const WCHAR *, DWORD *);
IMPORT LONG SHGetFolderTypeDescription(const DWORD *, const void *, descriptor **);
IMPORT LONG SHGetTopViewDescription(const DWORD *, const void *, descriptor **);

static BOOL check_descriptions(void)
{
    static const BYTE folder_iid[] = {0x29,0x96,0xba,0xe2,0x8f,0xb1,0x3a,0x4e,
        0xab,0xa5,0x42,0xd8,0x79,0xe7,0x9c,0x80};
    static const BYTE view_iid[] = {0x57,0x21,0x81,0xfe,0x2c,0x52,0xcb,0x46,
        0x8d,0x53,0x6e,0xfe,0x3d,0xce,0x2c,0x46};
    DWORD id[8] = {0}, size = 0, version;
    descriptor *folder = NULL, *view = NULL;
    if (SHGetFolderTypeFromCanonicalName(L"pictures", id) ||
        SHGetFolderTypeDescription(id, folder_iid, &folder)) return FALSE;
    WCHAR *name = NULL;
    BOOL ok = !folder->vt->field.name(folder, &name) && name &&
        name[0] == 'P' && name[7] == 's' && !name[8] &&
        !folder->vt->default_view(folder, id + 4) &&
        SHGetFolderTypeDescription(id, view_iid, &view) < 0 && !view;
    folder->vt->release(folder);
    CoTaskMemFree(name);
    if (!ok || SHGetTopViewDescription(id, view_iid, &view)) return FALSE;
    ok = !view->vt->field.icon_size(view, &size) && size == 96 &&
        !view->vt->version(view, &version) && !version;
    view->vt->release(view);
    id[4] = 123;
    return ok && SHGetTopViewDescription(id, view_iid, &view) < 0 && !view;
}

static BOOL check_condition(void)
{
    static const BYTE iid[] = {0xd4,0x88,0xc9,0x0f,0x35,0xc9,0x97,0x4b,
        0xa9,0x73,0x46,0x28,0x2e,0xa1,0x75,0xc8};
    key title = {{0xf29f85e0,0x10684ff9,0x000891ab,0xd9b3272b}, 2};
    WCHAR text[] = L"Title";
    value input = {31, {0}, text}, output = {0};
    condition *node = NULL, *copy = NULL;
    if (SHCreateLeafCondition(&title, 1, &input, L"", iid, &node) < 0) return FALSE;
    text[0] = 'Z';
    DWORD type, op;
    BOOL ok = !node->vt->type(node, &type) && type == 3 && !node->vt->clone(node, &copy);
    node->vt->release(node);
    WCHAR *name = NULL;
    ok = ok && !copy->vt->comparison(copy, &name, &op, &output) && op == 1
        && name && name[0] == 'S' && name[7] == 'T' && output.type == 31
        && output.ptr && ((WCHAR *)output.ptr)[0] == 'T';
    if (copy) copy->vt->release(copy);
    CoTaskMemFree(name);
    PropVariantClear(&output);
    return ok;
}

typedef struct categories categories;
struct categories {
    const struct {
        void *query, *add;
        DWORD (*release)(categories *);
        LONG (*next)(categories *, DWORD, DWORD *, DWORD *);
        LONG (*skip)(categories *, DWORD);
        LONG (*reset)(categories *);
        LONG (*clone)(categories *, categories **);
    } *vt;
};
IMPORT LONG SHEnumClassesOfCategories(DWORD, const DWORD *, DWORD, const DWORD *, categories **);
IMPORT LONG RegCreateKeyW(HANDLE, const WCHAR *, HANDLE *);
IMPORT LONG RegCloseKey(HANDLE);
IMPORT LONG RegOpenKeyExW(HANDLE, const WCHAR *, DWORD, DWORD, HANDLE *);
IMPORT LONG RegQueryValueExW(HANDLE, const WCHAR *, DWORD *, DWORD *, BYTE *, DWORD *);
IMPORT LONG SHWriteClassesOfCategories(DWORD, const DWORD *, DWORD, const DWORD *,
                                       DWORD, DWORD, const DWORD *);

IMPORT LONG RegSetValueExW(HANDLE, const WCHAR *, DWORD, DWORD, const BYTE *, DWORD);
IMPORT LONG RegDeleteValueA(HANDLE, const char *);
IMPORT LONG RegQueryInfoKeyA(HANDLE, char *, DWORD *, DWORD *, DWORD *, DWORD *,
                             DWORD *, DWORD *, DWORD *, DWORD *, DWORD *, void *);
IMPORT BOOL LookupPrivilegeValueA(const char *, const char *, DWORD *);

static BOOL check_ansi_registry(void)
{
    HANDLE key;
    DWORD luid[2], value=42, count=0, length=1;
    char text=1;
    if (!LookupPrivilegeValueA(NULL,"SeShutdownPrivilege",luid) ||
        luid[0]!=19 || luid[1] || LookupPrivilegeValueA(NULL,"UnknownPrivilege",luid))
        return FALSE;
    if (RegCreateKeyW((HANDLE)(UINT_PTR)0x80000001u,L"Software\\RegistryGuest",&key))
        return FALSE;
    BOOL ok=!RegSetValueExW(key,L"Test",0,4,(const BYTE *)&value,4) &&
        !RegSetValueExW(key,NULL,0,4,(const BYTE *)&value,4) &&
        !RegQueryInfoKeyA(key,&text,&length,NULL,NULL,NULL,NULL,&count,NULL,NULL,NULL,NULL) &&
        !length && !text && count==2 && !RegDeleteValueA(key,"test") &&
        RegDeleteValueA(key,"Test")==2 && !RegDeleteValueA(key,NULL) &&
        !RegQueryInfoKeyA(key,NULL,NULL,NULL,NULL,NULL,NULL,&count,NULL,NULL,NULL,NULL) &&
        !count;
    RegCloseKey(key);
    return ok;
}

static BOOL check_categories(void)
{
    static const WCHAR *keys[] = {
        L"CLSID\\{11223344-0000-0000-0000-000000000000}\\Implemented Categories\\{11111111-0000-0000-0000-000000000000}",
        L"CLSID\\{11223344-0000-0000-0000-000000000000}\\Required Categories\\{22222222-0000-0000-0000-000000000000}"
    };
    for (int i = 0; i < 2; ++i) {
        HANDLE key;
        if (RegCreateKeyW((HANDLE)(UINT_PTR)0x80000000u, keys[i], &key)) return FALSE;
        RegCloseKey(key);
    }
    const DWORD impl[4] = {0x11111111}, req[4] = {0x22222222};
    DWORD id[4], count;
    categories *e, *clone = NULL;
    if (SHEnumClassesOfCategories(1, impl, 0, NULL, &e)) return FALSE;
    BOOL ok = e->vt->next(e, 1, id, &count) == 1 && count == 0;
    e->vt->release(e);
    if (!ok || SHEnumClassesOfCategories(1, impl, 1, req, &e)) return FALSE;
    ok = !e->vt->next(e, 1, id, &count) && count == 1 && id[0] == 0x11223344 &&
        !e->vt->clone(e, &clone) && !e->vt->reset(e) && !e->vt->skip(e, 1) &&
        e->vt->skip(e, 1) == 1 && clone->vt->next(clone, 1, id, NULL) == 1;
    if (clone) clone->vt->release(clone);
    e->vt->release(e);
    HANDLE cache;
    if (!ok || SHWriteClassesOfCategories(1, impl, 0, NULL, 1, 0, NULL) ||
        RegOpenKeyExW((HANDLE)(UINT_PTR)0x80000001u,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Discardable\\PostSetup\\Component Categories\\{11111111-0000-0000-0000-000000000000}\\Enum",
            0, 1, &cache)) return FALSE;
    DWORD header[7], type, size = sizeof(header);
    ok = !RegQueryValueExW(cache, L"Implementing", NULL, &type, (BYTE *)header, &size)
        && type == 3 && size == sizeof(header) && header[0] == 28 && header[1] == 1 &&
        header[6] == 0; /* Class requires a category not supplied to this refresh. */
    RegCloseKey(cache);
    return ok;
}

typedef struct { UINT type, control, item, width, height; UINT_PTR data; } measure_item;
IMPORT BOOL MeasureMenuItem(measure_item *, const WCHAR *, BOOL, HFONT);
static BOOL check_menu_measurement(void)
{
    measure_item a = {1}, b = {1};
    return MeasureMenuItem(&a, L"&Open", FALSE, NULL) && a.width && a.height &&
        MeasureMenuItem(&b, L"Open\tCtrl+O", TRUE, NULL) && b.width > a.width && b.height >= a.height;
}

static BOOL check_stack(void)
{
    void *frames[8];
    DWORD hash = 0, sum = 0;
    USHORT count = RtlCaptureStackBackTrace(0, 8, frames, &hash);
    if (!count || count > 8) return FALSE;
    for (unsigned i = 0; i < count; ++i) sum += (DWORD)(UINT_PTR)frames[i];
    return hash == sum;
}

typedef struct {
    DWORD size;
    const void *protocol;
    DWORD protocol_len;
    const void *suffix;
    DWORD suffix_len, scheme;
} parsed_url;
IMPORT LONG ParseURLW(const WCHAR *, parsed_url *);
IMPORT LONG ParseURLA(const char *, parsed_url *);
IMPORT BOOL StrToIntExW(const WCHAR *, DWORD, int *);
IMPORT LONG IUnknown_SetOwner(void *, void *);

typedef struct test_service test_service;
typedef struct {
    LONG (*query)(test_service *, const DWORD *, void **);
    DWORD (*add)(test_service *);
    DWORD (*release)(test_service *);
    LONG (*set_owner)(test_service *, void *);
} test_service_methods;
struct test_service { const test_service_methods *vt; DWORD refs; void *owner; };

static DWORD service_add(test_service *s) { return ++s->refs; }
static DWORD service_release(test_service *s) { return --s->refs; }
static LONG service_query(test_service *s, const DWORD *iid, void **out)
{
    *out = NULL;
    if (iid[0] != 0x5836fb00 || iid[1] != 0x11cf8187 ||
        iid[2] != 0xaa002ba1 || iid[3] != 0x37e84a00) return (LONG)0x80004002u;
    *out = s;
    service_add(s);
    return 0;
}
static LONG service_owner(test_service *s, void *owner)
{
    s->owner = owner;
    return 1;
}
IMPORT LONG IUnknown_SetSite(void *,void *);
IMPORT LONG IUnknown_GetSite(void *,const DWORD *,void **);

static LONG site_query(test_service *s,const DWORD *iid,void **out)
{
    *out=NULL;
    if (iid[0]!=0xfc4801a3 || iid[1]!=0x11cf2ba9 ||
        iid[2]!=0xaa0029a2 || iid[3]!=0x52733d00) return (LONG)0x80004002u;
    *out=s;
    service_add(s);
    return 0;
}
static LONG site_get(test_service *s,const DWORD *iid,void **out)
{
    if (!s->owner) return (LONG)0x80004005u;
    return service_query(s->owner,iid,out);
}
static BOOL check_site(void)
{
    static const DWORD iid[]={0x5836fb00,0x11cf8187,0xaa002ba1,0x37e84a00};
    static const struct {
        test_service_methods base;
        LONG (*get)(test_service *,const DWORD *,void **);
    } vt={{site_query,service_add,service_release,service_owner},site_get};
    test_service object={&vt.base,1,NULL},site={NULL,1,NULL};
    void *result=NULL;
    BOOL ok=IUnknown_SetSite(&object,&site)==1 &&
        IUnknown_GetSite(&object,iid,&result)==0 && result==&site &&
        site.refs==2 && object.refs==1;
    if (result==&site) service_release(&site);
    return IUnknown_SetSite(&object,NULL)==1 && !object.owner && ok;
}

IMPORT LONG CoRegisterClassObject(const DWORD *,void *,DWORD,DWORD,DWORD *);
IMPORT LONG CoRevokeClassObject(DWORD);
IMPORT LONG CoCreateInstance(const DWORD *,void *,DWORD,const DWORD *,void **);

typedef struct local_factory {
    const void *const *vt;
    DWORD refs;
    test_service *service;
} local_factory;
static DWORD factory_add(local_factory *f) { return ++f->refs; }
static DWORD factory_release(local_factory *f) { return --f->refs; }
static LONG factory_query(local_factory *f,const DWORD *iid,void **out)
{
    *out=NULL;
    if (iid[0]>1 || iid[1] || iid[2]!=0xc0 || iid[3]!=0x46000000)
        return (LONG)0x80004002u;
    *out=f;
    factory_add(f);
    return 0;
}
static LONG factory_create(local_factory *f,void *outer,const DWORD *iid,void **out)
{
    if (outer) return (LONG)0x80040110u;
    return service_query(f->service,iid,out);
}
typedef struct test_context test_context;
struct test_context {
    const struct {
        void *query, *add;
        DWORD (*release)(test_context *);
        LONG (*bind)(test_context *, void *);
        void *revoke;
        LONG (*clear)(test_context *);
        void *set_options, *get_options, *rot;
        LONG (*set)(test_context *, const WCHAR *, void *);
        LONG (*get)(test_context *, const WCHAR *, void **);
        void *enumerate;
        LONG (*remove)(test_context *, const WCHAR *);
    } *vt;
};
IMPORT LONG CreateBindCtx(DWORD, test_context **);

static BOOL check_context(void)
{
    static const test_service_methods vt={service_query,service_add,service_release,service_owner};
    test_service first={&vt,1,NULL}, second={&vt,1,NULL};
    test_context *a=NULL, *b=NULL;
    if (CreateBindCtx(0,&a)) return FALSE;
    void *result = NULL;
    WCHAR name[] = L"UI During Binding";
    BOOL ok = !CreateBindCtx(0,&b) && a!=b &&
        !a->vt->set(a,name,&first) && first.refs==2;
    name[0]='X';
    ok = ok && b->vt->get(b,L"UI During Binding",&result)<0 && !result &&
        !a->vt->get(a,L"UI During Binding",&result) && result==&first && first.refs==3;
    if (result) service_release(result);
    ok = ok && !a->vt->set(a,L"UI During Binding",&second) && first.refs==1 &&
         !a->vt->bind(a,&first) && first.refs==2 && !a->vt->clear(a) &&
         first.refs==1 && second.refs==2 && !a->vt->remove(a,L"UI During Binding") &&
         second.refs==1 && !a->vt->set(a,NULL,&second);
    if (b) b->vt->release(b);
    a->vt->release(a);
    return ok && first.refs==1 && second.refs==1;
}

static BOOL check_class_registration(void)
{
    static const DWORD cls[]={0x9223eda3,0x457627cf,0xda761e94,0x11acb705};
    static const DWORD iid[]={0x5836fb00,0x11cf8187,0xaa002ba1,0x37e84a00};
    static const test_service_methods vt={service_query,service_add,service_release,service_owner};
    static const void *const methods[]={factory_query,factory_add,factory_release,factory_create};
    test_service service={&vt,1,NULL};
    local_factory factory={methods,1,&service};
    DWORD cookie=0;
    void *result=NULL;
    if (CoRegisterClassObject(cls,&factory,5,1,&cookie)<0) return FALSE;
    BOOL ok=factory.refs==2 && CoCreateInstance(cls,NULL,1,iid,&result)==0 &&
            result==&service && service.refs==2 && factory.refs==2;
    if (result==&service) service_release(&service);
    return CoRevokeClassObject(cookie)==0 && factory.refs==1 && ok &&
           CoCreateInstance(cls,NULL,1,iid,&result)<0 && !result;
}

static BOOL check_clsid_registry(void)
{
    typedef LONG (*get_key_fn)(const DWORD *, const WCHAR *, BOOL, BOOL, DWORD, HANDLE *);
    get_key_fn get_key = (get_key_fn)GetProcAddress(GetModuleHandleW(L"shlwapi.dll"),
                                                    (const char *)344);
    /* KEY_QUERY_VALUE is argument five, the output handle is argument six. */
    const DWORD id[] = {0x93a56381, 0x485ae0cd, 0x81670eb6, 0x1bf8129e};
    HANDLE key = NULL;
    if (!get_key || get_key(id, L"InprocServer32", FALSE, FALSE, 1, &key) || !key)
        return FALSE;
    DWORD size = 0, type = 0;
    LONG err = RegQueryValueExW(key, NULL, NULL, &type, NULL, &size);
    RegCloseKey(key);
    if (err || type != 1 || size <= sizeof(WCHAR)) return FALSE;
    if (get_key(id, L"Settings", TRUE, TRUE, 3, &key) || !key) return FALSE;
    RegCloseKey(key);
    if (get_key(id, L"Settings", TRUE, FALSE, 1, &key) || !key) return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static BOOL check_shell_helpers(void)
{
    static const test_service_methods vt = {service_query, service_add, service_release, service_owner};
    test_service service = {&vt, 1, NULL};
    static const WCHAR url[] = L"HtTpS://host";
    static const char custom[] = "x+v.2:";
    parsed_url result = {sizeof(result)};
    int number = 42;
    if (IUnknown_SetOwner(&service, &service) != 1 || service.owner != &service ||
        service.refs != 1 || IUnknown_SetOwner(NULL, NULL) != (LONG)0x80004005u) return FALSE;
    if (ParseURLW(url, &result) || result.protocol != url || result.protocol_len != 5 ||
        result.scheme != 11 || result.suffix != url + 6 || result.suffix_len != 6) return FALSE;
    if (ParseURLA(custom, &result) || result.scheme || result.suffix != custom + 6 ||
        result.suffix_len || ParseURLW(L"C:\\", &result) != (LONG)0x80041001u ||
        result.protocol) return FALSE;
    result.size--;
    return ParseURLW(url, &result) == (LONG)0x80070057u &&
        !StrToIntExW(L"0x", 1, &number) && number == 42 &&
        StrToIntExW(L" -0xFF!", 1, &number) && number == 255 &&
        StrToIntExW(L"-123px", 0, &number) && number == -123;
}

typedef struct bag_object bag_object;
typedef struct { void *qi, *add; DWORD (*release)(bag_object *); } bag_methods;
struct bag_object { const bag_methods *vt; };
IMPORT LONG SHGetViewStatePropertyBag(const BYTE *, const WCHAR *, DWORD, const DWORD *, bag_object **);
IMPORT LONG SHCreatePropertyBagOnMemory(DWORD, const DWORD *, bag_object **);
IMPORT LONG SHPropertyBag_WriteDWORD(bag_object *, const WCHAR *, DWORD);
IMPORT LONG SHPropertyBag_ReadDWORD(bag_object *, const WCHAR *, DWORD *);
IMPORT LONG SHPropertyBag_WriteStr(bag_object *, const WCHAR *, const WCHAR *);
IMPORT LONG SHPropertyBag_ReadStr(bag_object *, const WCHAR *, WCHAR *, DWORD);
IMPORT LONG SHPropertyBag_Delete(bag_object *, const WCHAR *);
IMPORT LONG SHPropertyBag_WriteStream(bag_object *, const WCHAR *, bag_object *);
IMPORT LONG SHPropertyBag_ReadStream(bag_object *, const WCHAR *, bag_object **);
IMPORT bag_object *SHCreateMemStream(const BYTE *, DWORD);
IMPORT LONG IStream_Read(bag_object *, void *, DWORD);
IMPORT LONG IStream_Size(bag_object *, unsigned long long *);

IMPORT DWORD GetCurrentThreadId(void);
IMPORT DWORD GetQueueStatus(UINT);
IMPORT BOOL PostThreadMessageA(DWORD, UINT, WPARAM, LPARAM);
IMPORT char *CharUpperA(char *);
IMPORT HANDLE ImmCreateContext(void);
IMPORT HANDLE ImmGetContext(HWND);
IMPORT HANDLE ImmAssociateContext(HWND, HANDLE);
IMPORT BOOL ImmReleaseContext(HWND, HANDLE);
IMPORT BOOL ImmDestroyContext(HANDLE);
IMPORT BOOL ImmSetCompositionStringW(HANDLE, DWORD, const void *, DWORD, const void *, DWORD);
IMPORT LONG ImmGetCompositionStringW(HANDLE, DWORD, void *, DWORD);
IMPORT BOOL ImmNotifyIME(HANDLE, DWORD, DWORD, DWORD);
IMPORT HDC CreateCompatibleDC(HDC);
IMPORT BOOL DeleteDC(HDC);
IMPORT int SaveDC(HDC);
IMPORT BOOL RestoreDC(HDC, int);
IMPORT int SetGraphicsMode(HDC, int);
IMPORT int GetGraphicsMode(HDC);
IMPORT BOOL SetWorldTransform(HDC, const float *);
IMPORT BOOL ModifyWorldTransform(HDC, const float *, DWORD);
IMPORT BOOL LPtoDP(HDC, POINT *, int);
IMPORT BOOL DPtoLP(HDC, POINT *, int);
IMPORT BOOL CalculateAspectRatio(const POINT *, BOOL, RECT *);
IMPORT LONG UrlApplySchemeW(const WCHAR *, WCHAR *, DWORD *, DWORD);
IMPORT LONG UrlUnescapeA(char *, char *, DWORD *, DWORD);
IMPORT LONG SHPackDispParams(void *, void *, UINT, ...);
IMPORT LONG SHPropertyBag_WriteRECTL(bag_object *, const WCHAR *, const RECT *);
IMPORT LONG SHPropertyBag_ReadRECTL(bag_object *, const WCHAR *, RECT *);
IMPORT LONG SHClearViewStatePropertyBag(const BYTE *, const WCHAR *, DWORD);

static BOOL check_queue(void)
{
    MSG msg;
    char label[] = "abc";
    GetQueueStatus(8);
    if (!PostThreadMessageA(GetCurrentThreadId(), 0x83e1, 123, 456)) return FALSE;
    DWORD first = GetQueueStatus(8), second = GetQueueStatus(8);
    return first == 0x80008 && second == 0x80000 &&
        PeekMessageW(&msg, NULL, 0x83e1, 0x83e1, 1) && msg.wParam == 123 &&
        msg.lParam == 456 && !msg.hwnd && CharUpperA(label) == label && label[2] == 'C';
}

static BOOL check_input(HWND window)
{
    HANDLE ctx = ImmCreateContext();
    if (!ctx) return FALSE;
    HANDLE initial = ImmAssociateContext(window, ctx);
    WCHAR str[3] = {0};
    BOOL ok = initial && ImmGetContext(window) == ctx &&
        ImmSetCompositionStringW(ctx, 9, L"ab", 4, NULL, 0) &&
        ImmGetCompositionStringW(ctx, 8, NULL, 0) == 4 &&
        ImmNotifyIME(ctx, 0x15, 1, 0) &&
        ImmGetCompositionStringW(ctx, 8, NULL, 0) == 0 &&
        ImmGetCompositionStringW(ctx, 0x800, str, sizeof(str)) == 4 &&
        str[0] == 'a' && str[1] == 'b' && ImmReleaseContext(window, ctx);
    return ImmAssociateContext(window, initial) == ctx && ImmDestroyContext(ctx) && ok;
}

static BOOL check_transform(void)
{
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return FALSE;
    const float scale[] = {2,0,0,3,0,0}, translate[] = {1,0,0,1,5,-2};
    POINT p = {4,5}, bounds = {80,80};
    RECT image = {0,0,200,100};
    int saved = SaveDC(dc);
    BOOL ok = saved > 0 && !SetWorldTransform(dc, scale) && SetGraphicsMode(dc, 2) == 1 &&
        SetWorldTransform(dc, scale) && ModifyWorldTransform(dc, translate, 3) &&
        LPtoDP(dc, &p, 1) && p.x == 13 && p.y == 13 &&
        DPtoLP(dc, &p, 1) && p.x == 4 && p.y == 5 &&
        RestoreDC(dc, saved) && GetGraphicsMode(dc) == 1 &&
        LPtoDP(dc, &p, 1) && p.x == 4 && p.y == 5 &&
        CalculateAspectRatio(&bounds, TRUE, &image) && image.top == 20 && image.bottom == 60;
    DeleteDC(dc);
    return ok;
}

static BOOL check_dispatch(void)
{
    struct { unsigned short type, pad[3]; UINT_PTR data[2]; } args[2];
    struct { void *args, *named; DWORD count, names; } params;
    char escaped[] = "a%20b";
    WCHAR url[32];
    DWORD length = 3;
    return !SHPackDispParams(&params, args, 2, 3, 123L, 11, -1) && params.args == args &&
        params.count == 2 && !params.names && args[0].type == 11 &&
        (short)args[0].data[0] == -1 && args[1].type == 3 && args[1].data[0] == 123 &&
        UrlApplySchemeW(L"www.test", url, &length, 2) == (LONG)0x80004003u && length == 16 &&
        !UrlApplySchemeW(L"www.test", url, &length, 2) && length == 15 && url[7] == 'w' &&
        !UrlUnescapeA(escaped, NULL, NULL, 0x100000) && escaped[1] == ' ' && !escaped[3];
}

static BOOL check_view_bags(void)
{
    static const DWORD iid[] = {0x55272a00,0x11ce42cb,0xaa003581,0x51b84b00};
    static const BYTE folder[] = {3,0,42,0,0}, other[] = {3,0,43,0,0};
    static BYTE bytes[4096], back[4096];
    bag_object *bag = NULL, *stream = NULL;
    WCHAR text[16];
    DWORD number;
    unsigned long long size;
    if (SHCreatePropertyBagOnMemory(2, iid, &bag)) return FALSE;
    BOOL ok = !SHPropertyBag_WriteStr(bag, L"Title", L"Files") &&
        !SHPropertyBag_ReadStr(bag, L"title", text, 16) && text[0] == 'F' && !text[5] &&
        !SHPropertyBag_Delete(bag, L"Title") &&
        SHPropertyBag_ReadStr(bag, L"Title", text, 16) < 0;
    bag->vt->release(bag);
    if (!ok || SHGetViewStatePropertyBag(folder, L"Shell", 5, iid, &bag)) return FALSE;
    for (unsigned i = 0; i < sizeof(bytes); ++i) bytes[i] = (BYTE)(i * 13 + 7);
    RECT rect = {-5,1,420,300}, check;
    stream = SHCreateMemStream(bytes, sizeof(bytes));
    ok = stream && !SHPropertyBag_WriteRECTL(bag, L"Pos", &rect) && !SHPropertyBag_WriteDWORD(bag, L"Mode", 9) &&
        !SHPropertyBag_WriteStream(bag, L"NavBar", stream);
    if (stream) stream->vt->release(stream);
    bag->vt->release(bag);
    if (!ok || SHGetViewStatePropertyBag(other, L"Shell", 5, iid, &bag)) return FALSE;
    ok = SHPropertyBag_ReadDWORD(bag, L"Mode", &number) < 0;
    bag->vt->release(bag);
    if (!ok || SHGetViewStatePropertyBag(folder, L"Shell", 5, iid, &bag)) return FALSE;
    stream = NULL;
    ok = !SHPropertyBag_ReadRECTL(bag, L"Pos", &check) && check.left == -5 && check.bottom == 300 &&
        !SHPropertyBag_ReadDWORD(bag, L"Mode", &number) && number == 9 &&
        !SHPropertyBag_ReadStream(bag, L"NavBar", &stream) && stream &&
        !IStream_Size(stream, &size) && size == sizeof(bytes) &&
        !IStream_Read(stream, back, sizeof(back));
    ok = ok && !SHClearViewStatePropertyBag(folder, L"Shell", 5) &&
        SHPropertyBag_ReadDWORD(bag, L"Mode", &number) < 0;
    for (unsigned i = 0; ok && i < sizeof(bytes); ++i) ok = bytes[i] == back[i];
    if (stream) stream->vt->release(stream);
    bag->vt->release(bag);
    return ok;
}

IMPORT HANDLE LoadLibraryA(const char *);

IMPORT BOOL SHCreateThread(DWORD (*)(void *), void *, DWORD, DWORD (*)(void *));
IMPORT HANDLE CreateEventW(void *, BOOL, BOOL, const WCHAR *);
IMPORT BOOL SetEvent(HANDLE);
IMPORT DWORD WaitForSingleObject(HANDLE, DWORD);
IMPORT BOOL CloseHandle(HANDLE);
static DWORD callback_thread, worker_thread;
static DWORD shell_callback(void *event)
{
    (void)event;
    callback_thread = GetCurrentThreadId();
    return 0;
}
static DWORD shell_worker(void *event)
{
    worker_thread = GetCurrentThreadId();
    SetEvent(event);
    return 0;
}
static BOOL check_shell_worker(void)
{
    HANDLE done = CreateEventW(0, FALSE, FALSE, 0);
    if (!done) return FALSE;
    BOOL ok = SHCreateThread(shell_worker, done, 0x282a, shell_callback) &&
        callback_thread && callback_thread != GetCurrentThreadId() &&
        WaitForSingleObject(done, 5000) == 0 && worker_thread == callback_thread;
    CloseHandle(done);
    return ok;
}

typedef struct {
    const void *vt;
    DWORD refs,thread;
    HANDLE done;
} test_job;
static DWORD job_ref(test_job *j) { return __atomic_add_fetch(&j->refs,1,__ATOMIC_RELAXED); }
static DWORD job_unref(test_job *j)
{
    DWORD n=__atomic_sub_fetch(&j->refs,1,__ATOMIC_ACQ_REL);
    if (n==1) SetEvent(j->done);
    return n;
}
static LONG job_run(test_job *j)
{
    j->thread=GetCurrentThreadId();
    return 0;
}
static BOOL check_scheduler(void)
{
    static const DWORD cls[]={0x603d3800,0x11d0bd81,0xc000a5a3,0xec06d74f};
    static const DWORD iid[]={0x6ccb7be0,0x11d06807,0xc00010b8,0xec06d74f};
    static const void *const methods[]={NULL,job_ref,job_unref,job_run};
    static test_job job;
    struct scheduler {
        const struct {
            void *query,*addref;
            DWORD (*release)(void *);
            LONG (*add)(void *,void *,const DWORD *,UINT_PTR,DWORD);
        } *vt;
    } *s=NULL;
    if (CoCreateInstance(cls,NULL,1,iid,(void **)&s)<0 || !s) return FALSE;
    job=(test_job){methods,1,0,CreateEventW(NULL,FALSE,FALSE,NULL)};
    BOOL ok=job.done && s->vt->add(s,&job,cls,42,0x10000000)==0 &&
        WaitForSingleObject(job.done,5000)==0 && job.refs==1 && job.thread &&
        job.thread!=GetCurrentThreadId();
    s->vt->release(s);
    if (job.done && job.refs==1) CloseHandle(job.done);
    return ok;
}

static BOOL check_resolver(HWND window)
{
    static const DWORD cls[]={0x660b90c8,0x4b5873a9,0x5b35ae8c,0x1b34557f};
    static const DWORD iid[]={0x46a6eeff,0x4dc6908e,0xbe64a692,0x1cb47791};
    struct resolver {
        const struct {
            void *query,*addref;
            DWORD (*release)(void *);
            void *link;
            LONG (*window)(void *,HWND,WCHAR **,BOOL *,BOOL *,BOOL *);
            void *process,*shortcut,*find,*best,*can_pin,*relaunch;
            LONG (*generate)(void *,HWND,void **);
        } *vt;
    } *r=NULL;
    if (CoCreateInstance(cls,NULL,1,iid,(void **)&r)<0 || !r) return FALSE;
    WCHAR *id=NULL;
    BOOL explicit_id=TRUE;
    BOOL ok=r->vt->window(r,window,&id,NULL,&explicit_id,NULL)==0 && id && *id && !explicit_id;
    CoTaskMemFree(id);
    /* The guest has no Start Menu shortcut. Check the actual Explorer ABI. */
    void *item=(void *)1;
    ok=ok && r->vt->generate(r,window,&item)==(LONG)0x80070490u && !item;
    ok=ok && r->vt->generate(r,window,NULL)==(LONG)0x80004003u;
    r->vt->release(r);
    return ok;
}

static int visit_pointer(void *item, void *count)
{
    int *n = count;
    if (item != (void *)(ULONG_PTR)(*n + 1)) *n = -100;
    return ++*n < 2;
}

static BOOL check_session_subscription(HWND window)
{
    HANDLE module = LoadLibraryA("winsta.dll");
    if (!module) return FALSE;
    BOOL (*subscribe)(HANDLE, HWND, DWORD) =
        GetProcAddress(module, "WinStationRegisterConsoleNotification");
    BOOL (*unsubscribe)(HANDLE, HWND) =
        GetProcAddress(module, "WinStationUnRegisterConsoleNotification");
    return subscribe && unsubscribe && !subscribe(0, window, 2) &&
           subscribe(0, window, 0) && subscribe(0, window, 0) &&
           unsubscribe(0, window) && !unsubscribe(0, window);
}

static BOOL check_split(HWND parent)
{
    HWND button=CreateWindowExW(0,L"BUTTON",L"Action",WS_CHILD|BS_SPLITBUTTON,
                                0,0,120,28,parent,(HMENU)74,NULL,NULL);
    if (!button) return FALSE;
    SendMessageW(button,WM_LBUTTONDOWN,1,(12<<16)|117);
    SendMessageW(button,WM_LBUTTONUP,0,(12<<16)|117);
    SendMessageW(button,WM_KEYDOWN,VK_DOWN,0);
    SendMessageW(button,BM_CLICK,0,0);
    DestroyWindow(button);
    return dropdowns==2 && button_clicks==1;
}

IMPORT COLORREF GetPixel(HDC,int,int);
IMPORT HANDLE ImageList_Create(int,int,UINT,int,int);
IMPORT int ImageList_Add(HANDLE,HBITMAP,HBITMAP);
IMPORT BOOL ImageList_Draw(HANDLE,int,HDC,int,int,UINT);
IMPORT BOOL ImageList_Destroy(HANDLE);

static BOOL check_strip_alpha(void)
{
    DWORD info[10] = {40,4,(DWORD)-1,0x00200001};
    void *bits = NULL;
    HBITMAP strip = CreateDIBSection(NULL,info,0,&bits,NULL,0);
    if (!strip || !bits) return FALSE;
    DWORD *pixels = bits;
    pixels[0]=pixels[1]=0xff0000ff;
    pixels[2]=0;
    pixels[3]=0x80ff0000;
    HANDLE list = ImageList_Create(2,1,0x20,2,1);
    BOOL ok = list && ImageList_Add(list,strip,NULL)==0;
    DeleteObject(strip);
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP dest = CreateCompatibleBitmap(dc,2,1);
    if (dc && dest) SelectObject(dc,dest);
    ok = ok && dc && dest && ImageList_Draw(list,0,dc,0,0,1) &&
         ImageList_Draw(list,1,dc,0,0,1) &&
         GetPixel(dc,0,0)==RGB(0,0,255) && GetPixel(dc,1,0)==RGB(128,0,127);
    if (dc) DeleteDC(dc);
    if (dest) DeleteObject(dest);
    if (list) ImageList_Destroy(list);
    return ok;
}

static BOOL check_bar_colors(HWND bar)
{
    HDC dc=CreateCompatibleDC(NULL);
    HBITMAP image=CreateCompatibleBitmap(dc,180,32);
    if (dc && image) SelectObject(dc,image);
    BOOL ok=dc && image && SendMessageW(bar,0x200b,0,(LPARAM)L"Explorer")==0;
    SendMessageW(bar,0x413,0,RGB(12,34,56));
    SendMessageW(bar,0x318,(WPARAM)dc,4);
    ok=ok && GetPixel(dc,20,10)==RGB(12,34,56);
    SendMessageW(bar,0x413,0,0xff000000u);
    SendMessageW(bar,0x318,(WPARAM)dc,4);
    COLORREF color=GetPixel(dc,20,10);
    ok=ok && color && color!=0xffffffffu && color!=RGB(12,34,56);
    if (dc) DeleteDC(dc);
    if (image) DeleteObject(image);
    return ok;
}

IMPORT void *VirtualAllocEx(HANDLE,void *,UINT_PTR,DWORD,DWORD);
IMPORT BOOL VirtualFreeEx(HANDLE,void *,UINT_PTR,DWORD);
static BOOL check_local_alloc(void)
{
    HANDLE current=(HANDLE)(INT_PTR)-1;
    if (VirtualAllocEx(NULL,NULL,4096,0x3000,4)) return FALSE;
    volatile DWORD *page=VirtualAllocEx(current,NULL,4096,0x3000,4);
    if (!page) return FALSE;
    *page=0x51625374;
    if (VirtualFreeEx(NULL,(void *)page,0,0x8000)) return FALSE;
    return *page==0x51625374 && VirtualFreeEx(current,(void *)page,0,0x8000);
}

IMPORT BOOL GetComboBoxInfo(HWND,void *);
IMPORT BOOL GetCursorInfo(void *);
IMPORT int ShowCursor(BOOL);
IMPORT BOOL GetPhysicalCursorPos(POINT *);
IMPORT UINT RealGetWindowClassW(HWND,WCHAR *,UINT);
static BOOL check_cursor_info(void)
{
    struct { DWORD size,flags; HCURSOR cursor; POINT position; } info={sizeof(info)};
    HCURSOR arrow=LoadCursorW(NULL,IDC_ARROW);
    HCURSOR old=SetCursor(arrow);
    POINT p;
    BOOL ok=arrow && GetCursorInfo(&info) && info.cursor==arrow &&
            GetPhysicalCursorPos(&p) && p.x==info.position.x && p.y==info.position.y;
    int count=ShowCursor(FALSE);
    ok=ok && GetCursorInfo(&info) && info.flags==(count>=0);
    ShowCursor(TRUE);
    return SetCursor(old)==arrow && ok;
}
static BOOL check_comboex(HWND parent)
{
    HWND bar=CreateWindowExW(0,L"ComboBoxEx32",NULL,WS_CHILD|2,0,0,220,110,parent,(HMENU)76,NULL,NULL);
    if (!bar) return FALSE;
    HWND combo=(HWND)SendMessageW(bar,0x406,0,0);
    HWND edit=(HWND)SendMessageW(bar,0x407,0,0);
    struct {
        UINT mask;
        INT_PTR index;
        WCHAR *text;
        int capacity,image,selected,overlay,indent;
        LPARAM data;
    } item={35,-1,L"Folder",0,3,0,0,0,0x12345678};
    WCHAR text[16]={0};
    BOOL ok=combo && edit && combo!=edit && SendMessageW(bar,0x40b,0,(LPARAM)&item)==0 &&
            SendMessageW(bar,0x146,0,0)==1 && SendMessageW(bar,0x14e,0,0)==0 &&
            SendMessageW(edit,WM_GETTEXT,16,(LPARAM)text)==6 && text[0]=='F';
    item.index=0; item.capacity=4; item.text=text; item.image=0; item.data=0;
    ok=ok && SendMessageW(bar,0x40d,0,(LPARAM)&item) && item.image==3 &&
        item.data==0x12345678 && text[2]=='l' && !text[3] && !SendMessageW(bar,0x144,0,0) &&
        !SendMessageW(bar,0x146,0,0);
    DestroyWindow(bar);
    return ok;
}

static BOOL check_toolbar_strings(HWND parent)
{
    HWND bar = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL, WS_CHILD, 0, 0, 240, 32,
                               parent, (HMENU)75, NULL, NULL);
    if (!bar) return FALSE;
    TBBUTTON buttons[3] = {0}, out = {0};
    WCHAR caption[] = L"Open";
    buttons[0].idCommand = 42;
    buttons[0].iString = 1;
    buttons[1].iString = -1;
    buttons[2].iString = (INT_PTR)caption;
    BOOL ok = SendMessageW(bar, TB_ADDBUTTONSW, 3, (LPARAM)buttons);
    caption[0] = 'X';
    SendMessageW(bar, TB_AUTOSIZE, 0, 0);
    RECT before, after;
    ok = ok && GetWindowRect(bar, &before) &&
        SendMessageW(bar, TB_GETBUTTON, 2, (LPARAM)&out) && out.iString > 0xffff &&
        *(const WCHAR *)out.iString == 'O' &&
        SendMessageW(bar, TB_ADDSTRINGW, 0, (LPARAM)L"First\0Long second command\0") == 0;
    SendMessageW(bar, TB_AUTOSIZE, 0, 0);
    ok = ok && GetWindowRect(bar, &after) && after.right > before.right &&
         SendMessageW(bar, TB_DELETEBUTTON, 2, 0);
    SIZE size;
    RECT bounds;
    ok = ok && SendMessageW(bar,TB_SETBUTTONSIZE,0,(27<<16)|25) &&
         SendMessageW(bar,TB_GETMAXSIZE,0,(LPARAM)&size) && size.cx==50 && size.cy==27 &&
         SendMessageW(bar,TB_GETRECT,42,(LPARAM)&bounds) && bounds.right==25 &&
         !SendMessageW(bar,TB_GETSTATE,42,0) &&
         SendMessageW(bar,TB_ENABLEBUTTON,42,1) &&
         SendMessageW(bar,TB_GETSTATE,42,0)==TBSTATE_ENABLED;
    DestroyWindow(bar);
    return ok;
}

static BOOL check_rebar(HWND parent)
{
    HWND bar = CreateWindowExW(0, L"ReBarWindow32", 0, WS_CHILD, 0, 0, 180, 32,
                               parent, (HMENU)80, 0, 0);
    if (!bar) return FALSE;
    BOOL colors=check_bar_colors(bar);
    HWND child = CreateWindowExW(0, L"STATIC", L"Band", WS_CHILD, 0, 0, 40, 16,
                                 bar, (HMENU)81, 0, 0);
    struct {
        UINT size, mask, style, fg, bg;
        WCHAR *text;
        UINT length, image;
        HWND child;
        UINT minWidth, minHeight, width;
        HANDLE bitmap;
        UINT id;
    } info = {0};
    info.size = sizeof(info);
    info.mask = 0x170;
    info.child = child;
    info.minWidth = 40;
    info.minHeight = 16;
    info.width = 100;
    info.id = 42;
    RECT rect;
    BOOL ok = colors && child && SendMessageW(bar, 0x40a, (WPARAM)-1, (LPARAM)&info) &&
              SendMessageW(bar, 0x40c, 0, 0) == 1 &&
              SendMessageW(bar, 0x410, 42, 0) == 0 &&
              SendMessageW(bar, 0x409, 0, (LPARAM)&rect) && rect.right >= 40 &&
              rect.bottom == 16 && SendMessageW(bar, 0x41b, 0, 0) == 16 &&
              GetWindowRect(bar,&rect) && rect.bottom-rect.top == 16;
    info.id = 0;
    ok = ok && SendMessageW(bar, 0x41c, 0, (LPARAM)&info) && info.id == 42 &&
         SendMessageW(bar, 0x423, 0, 0) && !SendMessageW(bar, 0x40d, 0, 0) &&
         SendMessageW(bar, 0x402, 0, 0) && !SendMessageW(bar, 0x40c, 0, 0);
    DestroyWindow(bar);
    return ok;
}

static BOOL check_icon_font(void)
{
    LOGFONTW wide = {0};
    struct { BYTE fields[28]; char face[32]; } ansi = {0};
    if (!SystemParametersInfoW(0x1f, sizeof(wide), &wide, 0) || !wide.lfHeight ||
        !SystemParametersInfoA(0x1f, sizeof(ansi), &ansi, 0) || !ansi.face[0] ||
        wide.lfFaceName[0] != ansi.face[0]) return FALSE;
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontIndirectW(&wide);
    HGDIOBJ saved = dc && font ? SelectObject(dc, font) : NULL;
    BOOL ok = saved && SelectObject(dc, saved) == font;
    if (dc) DeleteDC(dc);
    if (font) DeleteObject(font);
    return ok;
}

static BOOL check_list(HWND parent)
{
    HWND list = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | LVS_LIST | LVS_SINGLESEL,
                                0, 0, 240, 48, parent, (HMENU)73, NULL, NULL);
    if (!list) return FALSE;
    BOOL ok = SendMessageW(list, LVM_SETCOLUMNWIDTH, 0, 100) &&
              SendMessageW(list, LVM_GETCOLUMNWIDTH, 0, 0) == 100 &&
              SendMessageW(list, LVM_GETCOUNTPERPAGE, 0, 0) == 4;
    LVITEMW item = {0};
    item.mask = LVIF_TEXT;
    item.pszText = L"Test";
    for (int i=0; i<6; ++i) {
        item.iItem = i;
        ok = ok && SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&item) == i;
    }
    RECT bounds = {0};
    LVHITTESTINFO hit = {0};
    hit.pt.x = 110;
    hit.pt.y = 25;
    ok = ok && SendMessageW(list, LVM_GETITEMRECT, 3, (LPARAM)&bounds) &&
         bounds.left == 100 && bounds.top == 24 && bounds.right == 200 &&
         SendMessageW(list, LVM_HITTEST, 0, (LPARAM)&hit) == 3;
    ok = ok && SendMessageW(list, LVM_ENSUREVISIBLE, 5, 0) &&
         SendMessageW(list, LVM_GETTOPINDEX, 0, 0) == 2 &&
         SendMessageW(list, LVM_HITTEST, 0, (LPARAM)&hit) == 5;
    item.iItem = 6;
    item.mask = LVIF_TEXT|LVIF_IMAGE|LVIF_PARAM;
    item.pszText = (WCHAR *)(LONG_PTR)-1;
    item.iImage = -1;
    item.lParam = 42;
    ok = ok && SendMessageW(list,LVM_INSERTITEMW,0,(LPARAM)&item) == 6;
    WCHAR label[32];
    item.pszText = label;
    item.cchTextMax = 32;
    ok = ok && SendMessageW(list,LVM_GETITEMW,0,(LPARAM)&item)
         && item.iImage == 7 && CompareStringOrdinal(label,-1,L"Callback",-1,FALSE)==2;
    struct { UINT size,mask,flags; int width,height,lines; RECT margin; }
        tile = {sizeof(tile),1,3,120,36,0,{0}};
    bounds.left=0;
    hit.pt=(POINT){18,40};
    ok = ok && SendMessageW(list,0x10a2,0,(LPARAM)&tile)
         && SendMessageW(list,0x108e,4,0)==1 && SendMessageW(list,0x108f,0,0)==4
         && SendMessageW(list,LVM_GETITEMRECT,2,(LPARAM)&bounds)
         && bounds.left==0 && bounds.top==36 && bounds.right==120 && bounds.bottom==72
         && SendMessageW(list,LVM_HITTEST,0,(LPARAM)&hit)==2;
    DestroyWindow(list);
    return ok;
}

static BOOL check_pager(HWND parent)
{
    HWND pager = CreateWindowExW(0, L"SysPager", 0, WS_CHILD | 1, 0, 0, 100, 24,
                                  parent, (HMENU)73, 0, 0);
    if (!pager) return FALSE;
    HWND child = CreateWindowExW(0, L"STATIC", L"Content", WS_CHILD, 0, 0, 100, 24,
                                  pager, (HMENU)74, 0, 0);
    SendMessageW(pager, 0x1401, 0, (LPARAM)child);
    SendMessageW(pager, 0x1408, 0, 48);
    BOOL ok = child && SendMessageW(pager, 0x1409, 0, 0) == 48;
    SendMessageW(pager, 0x1408, 0, -1);
    ok = ok && !SendMessageW(pager, 0x1409, 0, 0);
    DestroyWindow(pager);
    return ok;
}

static BOOL check_tooltip(HWND parent)
{
    HWND tip = CreateWindowExW(0, L"tooltips_class32", 0, WS_POPUP, 0, 0, 0, 0,
                               parent, 0, 0, 0);
    if (!tip) return FALSE;
    struct {
        UINT size, flags;
        HWND owner;
        UINT_PTR id;
        RECT rect;
        HINSTANCE instance;
        const WCHAR *text;
        LPARAM param;
        void *reserved;
    } tool = {sizeof(tool), 1, parent, (UINT_PTR)parent, {0}, 0, L"Test tip", 34, 0};
    SendMessageW(tip, 0x403, 0, 400);
    BOOL ok = SendMessageW(tip, 0x415, 1, 0) == 80 &&
              SendMessageW(tip, 0x432, 0, (LPARAM)&tool) &&
              SendMessageW(tip, 0x40d, 0, 0) == 1;
    tool.param = 0;
    ok = ok && SendMessageW(tip, 0x435, 0, (LPARAM)&tool) && tool.param == 34;
    SendMessageW(tip, 0x433, 0, (LPARAM)&tool);
    ok = ok && !SendMessageW(tip, 0x40d, 0, 0);
    DestroyWindow(tip);
    return ok;
}

static BOOL check_structure_array(void)
{
    HANDLE module = LoadLibraryA("COMCTL32.dll");
    void *(*create)(int,int) = GetProcAddress(module, (const char *)320);
    BOOL (*destroy)(void *) = GetProcAddress(module, (const char *)321);
    BOOL (*get)(void *,int,void *) = GetProcAddress(module, (const char *)322);
    void *(*ptr)(void *,int) = GetProcAddress(module, (const char *)323);
    int (*insert)(void *,int,const void *) = GetProcAddress(module, (const char *)324);
    BOOL (*set)(void *,int,const void *) = GetProcAddress(module, (const char *)325);
    int (*remove_item)(void *,int) = GetProcAddress(module, (const char *)326);
    if (!create || !destroy || !get || !ptr || !insert || !set || !remove_item) return FALSE;
    int *array = create(24, 0);
    if (!array) return FALSE;
    DWORD data[6] = {1,2,3,4,5,6}, out[6];
    BOOL ok = insert(array, 100, data) == 0;
    data[5] = 9;
    ok = ok && insert(array, 0, data) == 0 && *array == 2 &&
         insert(array, 0, ptr(array, 1)) == 0 && get(array, 0, out) && out[5] == 6 &&
         remove_item(array, 0) == 0 && get(array, 0, out) && out[5] == 9 &&
         set(array, 6, data) && *array == 7 && !ptr(array, 7) && !ptr(array, -1);
    return destroy(array) && ok;
}

static BOOL check_pointer_array(void)
{
    HANDLE module = LoadLibraryA("COMCTL32.dll");
    if (!module || GetProcAddress(module, (const char *)384)) return FALSE;
    void *(*create)(int) = GetProcAddress(module, (const char *)328);
    void *(*clone)(void *,void *) = GetProcAddress(module, (const char *)331);
    void *(*get)(void *,int) = GetProcAddress(module, (const char *)332);
    int (*insert)(void *,int,void *) = GetProcAddress(module, (const char *)334);
    void (*destroy)(void *,int (*)(void *,void *),void *) =
        GetProcAddress(module, (const char *)386);
    if (!create || !clone || !get || !insert || !destroy) return FALSE;
    void *array = create(8);
    if (!array) return FALSE;
    for (int i = 0; i < 3; ++i)
        if (insert(array, i, (void *)(ULONG_PTR)(i+1)) != i) return FALSE;
    void *copy = clone(array, 0);
    int count = 0, copied = 0;
    destroy(array, visit_pointer, &count);
    if (!copy || get(copy, 2) != (void *)3) return FALSE;
    destroy(copy, visit_pointer, &copied);
    return count == 2 && copied == 2;
}

IMPORT BOOL IsWindowVisible(HWND);
static BOOL check_default_show(void)
{
    HWND hidden=CreateWindowExW(0,L"EDIT",NULL,WS_VISIBLE,CW_USEDEFAULT,
        SW_HIDE,CW_USEDEFAULT,0,NULL,NULL,NULL,NULL);
    RECT bounds;
    BOOL ok=hidden && !IsWindowVisible(hidden) && GetWindowRect(hidden,&bounds) &&
        bounds.right>bounds.left && bounds.bottom>bounds.top;
    if (hidden) DestroyWindow(hidden);
    HWND visible=CreateWindowExW(0,L"EDIT",NULL,WS_VISIBLE,CW_USEDEFAULT,
        CW_USEDEFAULT,CW_USEDEFAULT,0,NULL,NULL,NULL,NULL);
    ok=ok && visible && IsWindowVisible(visible);
    if (visible) DestroyWindow(visible);
    return ok;
}

IMPORT LONG CoInitializeEx(void *, DWORD);
IMPORT LONG CoGetApartmentType(int *, int *);
IMPORT void CoUninitialize(void);
IMPORT LONG OleInitialize(void *);
IMPORT void OleUninitialize(void);

IMPORT LONG PropVariantCopy(value *, const value *);
static BOOL check_variant_buffers(void)
{
    HANDLE module = LoadLibraryA("propsys.dll");
    if (!module) return FALSE;
    for (unsigned i=0;i<2;++i) {
        LONG (*init)(const void *, DWORD, value *) = GetProcAddress(module,
            i ? "InitPropVariantFromBuffer" : "InitVariantFromBuffer");
        LONG (*read)(const value *, void *, DWORD) = GetProcAddress(module,
            i ? "PropVariantToBuffer" : "VariantToBuffer");
        DWORD input = 0xff001234u, output = 0;
        value original = {0}, copy = {0};
        if (!init || !read || init(&input, sizeof(input), &original) ||
            original.type != (i ? 0x1011 : 0x2011) ||
            PropVariantCopy(&copy, &original) || PropVariantClear(&original))
            return FALSE;
        input = 0;
        if (read(&copy, &output, sizeof(output)) || output != 0xff001234u ||
            read(&copy, &output, sizeof(output)+1) >= 0 || PropVariantClear(&copy))
            return FALSE;
    }
    return TRUE;
}

typedef struct {
    DWORD size;
    BOOL (*message)(MSG *, HWND, UINT, UINT, UINT, BOOL);
    BOOL (*wait)(UINT, DWORD);
    DWORD (*status)(UINT);
    DWORD (*objects)(DWORD, const HANDLE *, DWORD, DWORD, DWORD);
} TEST_PUMP;
static DWORD (*real_status)(UINT);
static unsigned pump_started, pump_stopped, pump_calls;
static DWORD count_status(UINT flags)
{
    ++pump_calls;
    return real_status(flags);
}

static BOOL install_pump(BOOL stopping, TEST_PUMP *table)
{
    if (stopping) { ++pump_stopped; return !table; }
    if (!table || table->size != sizeof(*table) || !table->message ||
        !table->wait || !table->status || !table->objects) return FALSE;
    ++pump_started;
    real_status = table->status;
    table->status = count_status;
    return TRUE;
}

static BOOL check_pump(void)
{
    HMODULE user = GetModuleHandleW(L"user32.dll");
    BOOL (*install)(BOOL (*)(BOOL, TEST_PUMP *)) = GetProcAddress(user, "RegisterMessagePumpHook");
    BOOL (*remove)(void) = GetProcAddress(user, "UnregisterMessagePumpHook");
    if (!install || !remove || install(NULL) || !install(install_pump)) return FALSE;
    BOOL nested = install(install_pump);
    GetQueueStatus(8);
    if (nested && !remove()) return FALSE;
    GetQueueStatus(8);
    if (!remove()) return FALSE;
    GetQueueStatus(8);
    return nested && pump_started == 1 && pump_stopped == 1 && pump_calls == 2 && !remove();
}

static BOOL check_apartment(void)
{
    int type, qualifier;
    if (CoGetApartmentType(&type, &qualifier) != (LONG)0x800401f0u ||
        CoInitializeEx(NULL, 2) != 0 || OleInitialize(NULL) != 0 ||
        CoInitializeEx(NULL, 0) != (LONG)0x80010106u) return FALSE;
    OleUninitialize();
    if (CoGetApartmentType(&type, &qualifier) || type != 3 || qualifier) return FALSE;
    CoUninitialize();
    if (CoInitializeEx(NULL, 0) || CoGetApartmentType(&type, &qualifier) || type != 1)
        return FALSE;
    CoUninitialize();
    return CoGetApartmentType(&type, &qualifier) == (LONG)0x800401f0u;
}

typedef struct test_id_enum test_id_enum;
struct test_id_enum {
    const struct {
        void *query, *add;
        DWORD (*release)(test_id_enum *);
        LONG (*next)(test_id_enum *, DWORD, void **, DWORD *);
    } *vt;
};
typedef struct test_folder test_folder;
struct test_folder {
    const struct {
        void *query, *add;
        DWORD (*release)(test_folder *);
        void *parse;
        LONG (*enumerate)(test_folder *, HWND, DWORD, test_id_enum **);
        LONG (*bind)(test_folder *, const void *, void *, const DWORD *, test_folder **);
        void *storage, *compare, *view;
        LONG (*attributes)(test_folder *, UINT, const void *const *, DWORD *);
    } *vt;
};
IMPORT LONG SHBindToParent(const void *, const DWORD *, test_folder **, const void **);

typedef struct test_item test_item;
struct test_item {
    const struct {
        void *query, *add;
        DWORD (*release)(test_item *);
        LONG (*bind)(test_item *, void *, const DWORD *, const DWORD *, test_folder **);
    } *vt;
};
IMPORT LONG SHCreateItemFromIDList(const void *, const DWORD *, test_item **);

static LONG browser_query(test_service *browser, const DWORD *iid, void **out)
{
    *out = NULL;
    if (iid[0] != 0x114 && iid[0] != 0) return (LONG)0x80004002u;
    *out = browser;
    service_add(browser);
    return 0;
}

static LONG browser_window(test_service *browser, void *out)
{
    *(HWND *)out = browser->owner;
    return 0;
}

static BOOL check_folder_view(HWND parent)
{
    static const test_service_methods methods = {browser_query,service_add,service_release,browser_window};
    test_service browser = {&methods,1,parent};
    static const DWORD item_iid[] = {0x43826d1e,0x42eee718,0xe2a155bc,0xfe7bc361};
    static const DWORD sf_view[] = {0x3981e226,0x11d3f559,0xc0003a8e,0xd537684f};
    static const DWORD view_iid[] = {0x214e3,0,0xc0,0x46000000};
    test_item *item = NULL;
    void *pidl = ILCreateFromPathW(L"C:\\Windows7");
    if (!pidl) return FALSE;
    LONG hr = SHCreateItemFromIDList(pidl,item_iid,&item);
    ILFree(pidl);
    if (hr || !item) return FALSE;
    test_folder *view = NULL;
    hr = item->vt->bind(item,NULL,sf_view,view_iid,&view);
    item->vt->release(item);
    if (hr || !view) return FALSE;
    void **vt = *(void ***)view;
    DWORD settings[] = {1,0};
    RECT r = {0,0,240,180};
    HWND window = NULL;
    LONG (*create)(void *,void *,DWORD *,void *,RECT *,HWND *) = vt[9];
    LONG (*refresh)(void *) = vt[8], (*destroy)(void *) = vt[10];
    BOOL ok = !create(view,NULL,settings,&browser,&r,&window) && window && browser.refs==2;
    HWND list = window ? GetDlgItem(window,1) : NULL;
    int count = list ? (int)SendMessageW(list,LVM_GETITEMCOUNT,0,0) : 0;
    ok = ok && count>0 && !refresh(view) && SendMessageW(list,LVM_GETITEMCOUNT,0,0)==count;
    static const DWORD frame_class[] = {0xbde9ee7c,0x4fcf329f,0xc6f87aba,0x9d57b4e9};
    static const DWORD frame_iid[] = {0x12e418eb,0x4b3e5c72,0xf67c6bbf,0xe5a1e4ae};
    void *frame = NULL;
    ok = ok && !CoCreateInstance(frame_class,NULL,1,frame_iid,&frame) && frame;
    if (frame) {
        void **methods = *(void ***)frame;
        LONG (*init)(void *,void *,const RECT *,HWND *) = methods[5];
        LONG (*attach)(void *,void *,HWND,void *,BOOL) = methods[7];
        HWND host = NULL;
        RECT bounds;
        ok = !init(frame,&browser,&r,&host) && host && !attach(frame,view,window,NULL,TRUE)
             && GetParent(window)==host && SetWindowPos(host,NULL,0,0,320,200,SWP_NOZORDER|SWP_NOACTIVATE)
             && GetClientRect(list,&bounds) && bounds.right==320 && bounds.bottom==200 && ok;
        HWND tree = host ? FindWindowExW(host,NULL,L"SysTreeView32",NULL) : NULL;
        RECT pane;
        ok = ok && tree && SetWindowPos(host,NULL,0,0,800,500,SWP_NOZORDER|SWP_NOACTIVATE)
             && GetClientRect(tree,&pane) && pane.right>0 && pane.bottom==500
             && GetClientRect(list,&bounds) && bounds.right+pane.right==800
             && bounds.bottom==500 && SendMessageW(tree,0x1105,0,0)>3;
        WCHAR name[64];
        TREE_ITEM selected = {0};
        selected.Mask = 1;
        selected.Text = name;
        selected.TextCapacity = 64;
        selected.Handle = (TREE_NODE *)SendMessageW(tree,0x110a,9,0);
        ok = ok && selected.Handle && SendMessageW(tree,0x113e,0,(LPARAM)&selected)
             && CompareStringOrdinal(name,-1,L"Windows7",-1,TRUE)==2;
    }
    ok = !destroy(view) && browser.refs==1 && ok;
    view->vt->release(view);
    if (frame) ((DWORD (*)(void *))(*(void ***)frame)[2])(frame);
    return ok;
}

static BOOL check_folder_binding(void)
{
    static const DWORD iid[] = {0x214e6, 0, 0xc0, 0x46000000};
    void *pidl = ILCreateFromPathW(L"C:\\WINDOWS7");
    const void *child = NULL;
    test_folder *parent = NULL, *folder = NULL;
    DWORD mask = 0x60000000;
    BOOL ok = pidl && !SHBindToParent(pidl, iid, &parent, &child) && parent && child &&
        !parent->vt->attributes(parent, 1, &child, &mask) && mask == 0x60000000 &&
        !parent->vt->bind(parent, child, NULL, iid, &folder) && folder &&
        !folder->vt->attributes(folder, 0, NULL, &mask) && mask == 0x60000000;
    static const DWORD item_iid[] = {0x43826d1e,0x42eee718,0xe2a155bc,0xfe7bc361};
    static const DWORD sf_object[] = {0x3981e224,0x11d3f559,0xc0003a8e,0xd537684f};
    test_item *item = NULL;
    test_folder *bound = NULL;
    ok = ok && !SHCreateItemFromIDList(pidl,item_iid,&item) && item &&
         !item->vt->bind(item,NULL,sf_object,iid,&bound) && bound;
    if (bound) bound->vt->release(bound);
    if (item) item->vt->release(item);
    test_id_enum *files = NULL;
    void *first = NULL;
    ok = ok && !folder->vt->enumerate(folder, NULL, 0x40, &files) && files &&
         !files->vt->next(files, 1, &first, NULL) && first;
    if (ok) {
        const void *entry = first;
        mask = 0x60000000;
        ok = !folder->vt->attributes(folder, 1, &entry, &mask) && mask == 0x40000000;
    }
    ILFree(first);
    if (files) files->vt->release(files);
    files=NULL;
    first=NULL;
    bound=NULL;
    item=NULL;
    void *programs=ILCreateFromPathW(L"::{865E5E76-AD83-4DCA-A109-50DC2113CE9A}");
    ok = ok && programs && !SHCreateItemFromIDList(programs,item_iid,&item) && item
         && !item->vt->bind(item,NULL,sf_object,iid,&bound) && bound
         && !bound->vt->enumerate(bound,NULL,0x60,&files) && files
         && !files->vt->next(files,1,&first,NULL) && first;
    ILFree(first);
    if (files) files->vt->release(files);
    if (bound) bound->vt->release(bound);
    if (item) item->vt->release(item);
    ILFree(programs);
    if (folder) folder->vt->release(folder);
    if (parent) parent->vt->release(parent);
    ILFree(pidl);
    return ok;
}

IMPORT LONG NtCreateWaitablePort(HANDLE *, void *, DWORD, DWORD, DWORD);
IMPORT HANDLE CreateThread(void *, UINT_PTR, DWORD (*)(void *), void *, DWORD, DWORD *);
IMPORT LONG NtRequestPort(HANDLE, void *);
IMPORT LONG NtRequestWaitReplyPort(HANDLE, void *, void *);
IMPORT LONG NtReplyPort(HANDLE, void *);
IMPORT LONG NtReplyWaitReceivePort(HANDLE, void **, void *, void *);
typedef struct {
    WORD bytes, total, type, offset;
    UINT_PTR process, thread;
    DWORD id, padding;
    UINT_PTR view;
    DWORD value;
} test_message;
_Static_assert(__builtin_offsetof(test_message, value) == 40, "PORT_MESSAGE header");

static volatile LONG request_status;
static DWORD request_worker(void *port)
{
    test_message msg = {4,44}, reply;
    msg.value = 41;
    LONG status = NtRequestWaitReplyPort(port, &msg, &reply);
    if (!status && (reply.value != 42 || reply.type != 2)) status = -1;
    request_status = status;
    return 0;
}

static BOOL check_port_messages(void)
{
    HANDLE port = NULL;
    if (NtCreateWaitablePort(&port, NULL, 0, sizeof(test_message), 0) < 0) return FALSE;
    test_message msg = {4,44}, data;
    msg.value = 12;
    BOOL ok = !NtRequestPort(port, &msg) && !WaitForSingleObject(port, 0) &&
              !NtReplyWaitReceivePort(port, NULL, NULL, &data) &&
              data.value == 12 && data.type == 3 && data.thread == GetCurrentThreadId() &&
              WaitForSingleObject(port, 0) == 258;
    for (int cancel = 0; ok && cancel < 2; ++cancel) {
        request_status = -1;
        HANDLE thread = CreateThread(NULL, 0, request_worker, port, 0, NULL);
        if (!thread) { ok = FALSE; break; }
        ok = !WaitForSingleObject(port, 3000) &&
             !NtReplyWaitReceivePort(port, NULL, NULL, &data) &&
             data.value == 41 && data.type == 1 && data.id;
        if (ok && !cancel) {
            data.value++;
            ok = !NtReplyPort(port, &data) && NtReplyPort(port, &data) < 0;
        }
        if (!ok || cancel) { CloseHandle(port); port = NULL; }
        ok = !WaitForSingleObject(thread, 3000) && ok &&
             request_status == (cancel ? (LONG)0xc0000037 : 0);
        CloseHandle(thread);
    }
    if (port) CloseHandle(port);
    return ok;
}

IMPORT LONG NtConnectPort(HANDLE *, void *, void *, void *, void *, DWORD *, void *, DWORD *);
IMPORT LONG NtAcceptConnectPort(HANDLE *, void *, void *, BOOL, void *, void *);
IMPORT LONG NtCompleteConnectPort(HANDLE);

IMPORT DWORD GetThreadId(HANDLE);
IMPORT DWORD SignalObjectAndWait(HANDLE, HANDLE, DWORD, BOOL);
IMPORT LONG WerSetFlags(DWORD);
IMPORT LONG WerGetFlags(HANDLE, DWORD *);
IMPORT BOOL ImmDisableIME(DWORD);
IMPORT LONG NtAlpcConnectPort(HANDLE *, void *, void *, void *, DWORD, void *,
                              void *, UINT_PTR *, void *, void *, long long *);
IMPORT LONG NtAlpcSendWaitReceivePort(HANDLE, DWORD, void *, void *, void *,
                                      UINT_PTR *, void *, long long *);

IMPORT HANDLE CreateSemaphoreW(void *, LONG, LONG, const WCHAR *);
IMPORT HANDLE OpenSemaphoreW(DWORD, BOOL, const WCHAR *);
IMPORT HANDLE OpenMutexW(DWORD, BOOL, const WCHAR *);
IMPORT BOOL ReleaseSemaphore(HANDLE, LONG, LONG *);
IMPORT BOOL PulseEvent(HANDLE);
IMPORT BOOL GetWindowCompositionInfo(HWND, DWORD *);
IMPORT int GetWindowRgn(HWND, HRGN);
IMPORT int SetWindowRgn(HWND, HRGN, BOOL);
IMPORT BOOL PtInRegion(HRGN, int, int);
IMPORT BOOL RectInRegion(HRGN, const RECT *);

static volatile DWORD pulse_result;
static HANDLE pulse_ready;
static DWORD pulse_worker(void *event)
{
    pulse_result = SignalObjectAndWait(pulse_ready, event, 3000, FALSE);
    return 0;
}

/* Supply raw x64 argument slots so the test controls the padding around
 * the DWORD event type and the BOOLEAN initial state. */
IMPORT LONG NtCreateEvent(HANDLE *,DWORD,void *,UINT_PTR,UINT_PTR);
static BOOL check_event_argument_width(void)
{
    HANDLE event = NULL;
    if (NtCreateEvent(&event,0x1f0003,NULL,0xaaaaaaaa00000000ull,0xbbbbbbbbbbbbbb00ull))
        return FALSE;
    BOOL ok = WaitForSingleObject(event,0)==258;
    CloseHandle(event);
    if (NtCreateEvent(&event,0x1f0003,NULL,1,0xcccccccccccccc01ull)) return FALSE;
    ok = ok && !WaitForSingleObject(event,0) && WaitForSingleObject(event,0)==258;
    CloseHandle(event);
    return ok;
}

static BOOL check_named_sync(void)
{
    const WCHAR *name = L"SvTestSemaphore";
    HANDLE first = CreateSemaphoreW(NULL, 0, 1, name);
    HANDLE second = OpenSemaphoreW(0x100002, FALSE, name);
    BOOL ok = first && second && !OpenMutexW(1, FALSE, name) &&
        ReleaseSemaphore(second, 1, NULL) && !WaitForSingleObject(first, 0) &&
        WaitForSingleObject(second, 0) == 258;
    if (first) CloseHandle(first);
    if (second) CloseHandle(second);
    if (!ok || OpenSemaphoreW(1, FALSE, name)) return FALSE;
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    pulse_ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    pulse_result = (DWORD)-1;
    HANDLE thread = CreateThread(NULL, 0, pulse_worker, event, 0, NULL);
    ok = thread && !WaitForSingleObject(pulse_ready, 3000) && PulseEvent(event) &&
         !WaitForSingleObject(thread, 3000) && !pulse_result &&
         WaitForSingleObject(event, 0) == 258;
    if (thread) CloseHandle(thread);
    CloseHandle(pulse_ready);
    CloseHandle(event);
    return ok;
}

#include "../../user/w/include/SvDisplay.h"
IMPORT LONG DisplayConfigGetDeviceInfo(SV_DISPLAY_PACKET *);
IMPORT LONG GetDisplayConfigBufferSizes(DWORD, DWORD *, DWORD *);
IMPORT LONG QueryDisplayConfig(DWORD, DWORD *, SV_PATH *, DWORD *, SV_MODE *, DWORD *);
IMPORT LONG D3DKMTOpenAdapterFromGdiDisplayName(SV_OPEN_DISPLAY *);
IMPORT LONG D3DKMTOpenAdapterFromHdc(SV_OPEN_DC *);
IMPORT LONG D3DKMTCloseAdapter(const DWORD *);
IMPORT LONG D3DKMTGetPresentQueueEvent(DWORD, HANDLE *);
IMPORT LONG ChangeDisplaySettingsExW(const WCHAR *, const SV_DEVMODEW *, HWND, DWORD, void *);

IMPORT HANDLE RegisterEventSourceW(const WCHAR *, const WCHAR *);
IMPORT BOOL ReportEventW(HANDLE, WORD, WORD, DWORD, const void *, WORD, DWORD,
                         const WCHAR *const *, const BYTE *);
IMPORT BOOL DeregisterEventSource(HANDLE);
IMPORT BOOL VerQueryValueW(const void *, const WCHAR *, void **, unsigned *);

IMPORT LONG WerRegisterMemoryBlock(void *,DWORD);
IMPORT LONG WerUnregisterMemoryBlock(void *);
IMPORT LONG D3DKMTCheckMonitorPowerState(const DWORD *);
IMPORT LONG D3DKMTCheckVidPnExclusiveOwnership(const DWORD *);
IMPORT LONG D3DKMTWaitForVerticalBlankEvent(const DWORD *);

static BOOL check_reporting(void)
{
    DWORD block = 1;
    if (!WerRegisterMemoryBlock(NULL,4) || WerRegisterMemoryBlock(&block,sizeof(block)) ||
        WerUnregisterMemoryBlock(&block) || !WerUnregisterMemoryBlock(&block)) return FALSE;
    HANDLE source = RegisterEventSourceW(NULL,L"ShellDesktopGuest");
    const WCHAR *msg = L"startup";
    if (!source || !ReportEventW(source,4,0,1,NULL,1,0,&msg,NULL) ||
        !DeregisterEventSource(source) || DeregisterEventSource(source)) return FALSE;
    /* Empty root, one binary child and one string child. */
    WORD tree[] = {40,0,0,0, 16,4,0,'A',0,0,0x1234,0xabcd, 16,2,1,'B',0,0,'X',0};
    void *result;
    unsigned length;
    if (!VerQueryValueW(tree,L"\\a",&result,&length) || length != 4 ||
        result != tree+10 || !VerQueryValueW(tree,L"\\B",&result,&length) ||
        length != 2 || result != tree+18) return FALSE;
    tree[12] = 18;
    return !VerQueryValueW(tree,L"\\B",&result,&length);
}

IMPORT LONG D3DKMTOpenAdapterFromDeviceName(SV_OPEN_DEVICE *);
IMPORT LONG D3DKMTGetDisplayModeList(void *);
IMPORT DWORD GetLastError(void);

typedef struct {
    void *memory;
    DWORD format, width, height, pitch;
    HDC device;
    void *palette;
    HDC dc;
    HBITMAP bitmap;
} TEST_MEMORY_DC;
IMPORT LONG D3DKMTCreateDCFromMemory(TEST_MEMORY_DC *);
IMPORT LONG D3DKMTDestroyDCFromMemory(const void *);

static BOOL check_memory_dc(void)
{
    DWORD pixels[] = {0,0x112233,0xdeadbeef,0,0,0xfeedface};
    TEST_MEMORY_DC desc = {pixels,22,2,2,4,NULL,NULL,NULL,NULL};
    if (!D3DKMTCreateDCFromMemory(&desc)) return FALSE;
    desc.pitch = 12;
    if (D3DKMTCreateDCFromMemory(&desc)) return FALSE;
    BOOL ok = GetPixel(desc.dc,1,0) == 0x332211 &&
        SetPixel(desc.dc,0,1,0x332211) == 0x332211 &&
        (pixels[3]&0xffffff) == 0x112233 && pixels[2]==0xdeadbeef &&
        pixels[5]==0xfeedface;
    struct { HDC dc; HBITMAP bitmap; } pair = {desc.dc,desc.bitmap};
    return !D3DKMTDestroyDCFromMemory(&pair) && D3DKMTDestroyDCFromMemory(&pair) && ok;
}

IMPORT LONG D3DKMTOpenAdapterFromLuid(SV_OPEN_LUID *);
IMPORT LONG D3DKMTCreateDevice(SV_CREATE_DEVICE *);
IMPORT LONG D3DKMTDestroyDevice(const DWORD *);
IMPORT LONG D3DKMTGetDeviceState(DWORD *);
IMPORT LONG D3DKMTSetQueuedLimit(DWORD *);
IMPORT LONG D3DKMTGetMultisampleMethodList(void *);
IMPORT LONG D3DKMTSetVidPnSourceOwner(const SV_SOURCE_OWNER *);
IMPORT LONG D3DKMTQueryAdapterInfo(SV_ADAPTER_QUERY *);

IMPORT LONG D3DKMTCreateContext(SV_CREATE_CONTEXT *);
IMPORT LONG D3DKMTDestroyContext(const DWORD *);
IMPORT LONG D3DKMTSetContextSchedulingPriority(const SV_CONTEXT_PRIORITY *);
IMPORT LONG D3DKMTGetContextSchedulingPriority(SV_CONTEXT_PRIORITY *);
IMPORT LONG D3DKMTCreateSynchronizationObject(SV_CREATE_SYNC *);
IMPORT LONG D3DKMTCreateSynchronizationObject2(SV_CREATE_SYNC2 *);
IMPORT LONG D3DKMTDestroySynchronizationObject(const DWORD *);
IMPORT LONG D3DKMTWaitForSynchronizationObject(const SV_WAIT_SYNC *);
IMPORT LONG D3DKMTWaitForSynchronizationObject2(const SV_WAIT_SYNC2 *);
IMPORT LONG D3DKMTSignalSynchronizationObject(const SV_SIGNAL_SYNC *);
IMPORT LONG D3DKMTSignalSynchronizationObject2(const SV_SIGNAL_SYNC2 *);

static BOOL check_context_streams(DWORD device, DWORD *remaining_context)
{
    SV_CREATE_CONTEXT first = {.device=device}, second = {.device=device,.flags=1};
    if (D3DKMTCreateContext(&first) != (LONG)0xc00000bb) return FALSE;
    first.flags = 1;
    if (D3DKMTCreateContext(&first) || D3DKMTCreateContext(&second)) return FALSE;
    *remaining_context = second.context;
    SV_CONTEXT_PRIORITY priority = {first.context,3};
    if (D3DKMTSetContextSchedulingPriority(&priority)) return FALSE;
    priority.priority = 0;
    if (D3DKMTGetContextSchedulingPriority(&priority) || priority.priority != 3) return FALSE;
    SV_CREATE_SYNC sem = {device,2,{1,2}};
    if (D3DKMTCreateSynchronizationObject(&sem) >= 0) return FALSE;
    sem.data[1] = 0;
    SV_CREATE_SYNC2 fence = {.device=device,.info.type=3};
    SV_CREATE_SYNC2 notice = {.device=device,.info.type=4};
    HANDLE event = CreateEventW(NULL,FALSE,FALSE,NULL);
    notice.info.event = event;
    BOOL ok = event && !D3DKMTCreateSynchronizationObject(&sem) &&
              !D3DKMTCreateSynchronizationObject2(&fence) &&
              !D3DKMTCreateSynchronizationObject2(&notice);
    SV_WAIT_SYNC wait = {first.context,1,{sem.object}};
    SV_WAIT_SYNC2 until = {{first.context,1,{fence.object}},{0x100000007ull}};
    SV_SIGNAL_SYNC release = {{second.context,1,{sem.object}},0};
    SV_SIGNAL_SYNC2 signal = {{{first.context,1,{notice.object}},0}};
    ok = ok && !D3DKMTWaitForSynchronizationObject(&wait) &&
         !D3DKMTWaitForSynchronizationObject2(&until) &&
         !D3DKMTSignalSynchronizationObject2(&signal) &&
         WaitForSingleObject(event,0)==258 &&
         !D3DKMTSignalSynchronizationObject(&release) && WaitForSingleObject(event,0)==258;
    signal.signal.list.context = second.context;
    signal.signal.list.objects[0] = fence.object;
    signal.fence[0] = 7;
    ok = ok && !D3DKMTSignalSynchronizationObject2(&signal) && WaitForSingleObject(event,0)==258;
    signal.fence[0] = until.fence[0];
    ok = ok && !D3DKMTSignalSynchronizationObject2(&signal) && !WaitForSingleObject(event,0) &&
         !D3DKMTDestroySynchronizationObject(&sem.object) &&
         D3DKMTWaitForSynchronizationObject(&wait)<0 &&
         !D3DKMTDestroySynchronizationObject(&notice.object) &&
         !D3DKMTDestroySynchronizationObject(&fence.object) &&
         !D3DKMTDestroyContext(&first.context) && D3DKMTGetContextSchedulingPriority(&priority)<0;
    if (event) CloseHandle(event);
    return ok;
}

IMPORT LONG D3DKMTCreateAllocation(SV_CREATE_ALLOCATION *);
IMPORT LONG D3DKMTCreateAllocation2(SV_CREATE_ALLOCATION *);
IMPORT LONG D3DKMTDestroyAllocation(const SV_ALLOCATION_LIST *);
IMPORT LONG D3DKMTQueryAllocationResidency(SV_ALLOCATION_VALUES *);
IMPORT LONG D3DKMTSetAllocationPriority(const SV_ALLOCATION_VALUES *);
IMPORT LONG D3DKMTLock(SV_LOCK_ALLOCATION *);
IMPORT LONG D3DKMTUnlock(const SV_UNLOCK_ALLOCATION *);
IMPORT LONG D3DKMTRender(SV_RENDER *);
IMPORT LONG D3DKMTPresent(const void *);

static BOOL check_kmt_memory(DWORD device, DWORD context, DWORD *remaining, DWORD **storage)
{
    DWORD *pages = VirtualAllocEx((HANDLE)-1,NULL,8192,0x3000,4);
    if (!pages) return FALSE;
    *storage = pages;
    SV_ALLOCATION_INFO2 info[2] = {0};
    info[0].base.memory = pages;
    info[1].base.memory = pages+1;
    SV_CREATE_ALLOCATION create = {.device=device,.count=2,.info2=info,.flags=1};
    BOOL ok = D3DKMTCreateAllocation2(&create)<0 && !create.resource && !info[0].base.allocation;
    info[1].base.memory = pages+1024;
    ok = ok && !D3DKMTCreateAllocation2(&create) && create.resource;
    DWORD ids[2] = {info[0].base.allocation,info[1].base.allocation};
    DWORD values[2] = {0,0};
    SV_ALLOCATION_VALUES query = {{device,0,ids,2},values};
    SV_ALLOCATION_LIST resource = {device,create.resource,NULL,0};
    ok = ok && ids[0] && ids[1] && ids[0]!=ids[1] &&
        !D3DKMTQueryAllocationResidency(&query) && values[0]==2 && values[1]==2;
    query.list = resource;
    values[0] = 0xa0000000;
    ok = ok && !D3DKMTSetAllocationPriority(&query) &&
        !D3DKMTQueryAllocationResidency(&query) && values[0]==2;
    SV_LOCK_ALLOCATION lock = {.device=device,.allocation=ids[1],.flags=0x12};
    SV_UNLOCK_ALLOCATION unlock = {device,2,ids};
    if (ok && !D3DKMTLock(&lock) && lock.data == pages+1024) {
        *(DWORD *)lock.data = 0x91827364;
        ok = D3DKMTUnlock(&unlock)<0 && D3DKMTDestroyAllocation(&resource)<0;
        unlock.count = 1;
        unlock.handles = ids+1;
        ok = ok && !D3DKMTUnlock(&unlock) && D3DKMTUnlock(&unlock)<0;
    } else ok = FALSE;
    SV_RENDER render = {.context=context,.flags=15,.command_bytes=8192,
                         .allocation_capacity=16,.patch_capacity=32};
    if (ok && !D3DKMTRender(&render) && render.commands && render.allocations && render.patches &&
        render.command_bytes>=8192 && render.allocation_capacity>=16 && render.patch_capacity>=32) {
        render.allocations[0] = (SV_RENDER_ALLOCATION){ids[0],0};
        render.patches[0] = (SV_RENDER_PATCH){0};
        render.flags = 8;
        render.length = 16;
        render.offset = 0xfffffff8u;
        render.allocation_count = render.patch_count = 1;
        ok = D3DKMTRender(&render)<0;
        render.offset = 0;
        ok = ok && !D3DKMTRender(&render) && !render.queued &&
            !D3DKMTDestroyAllocation(&resource) && D3DKMTRender(&render)<0 &&
            D3DKMTLock(&lock)<0 && D3DKMTQueryAllocationResidency(&query)<0 &&
            pages[1024]==0x91827364;
    } else ok = FALSE;
    SV_ALLOCATION_INFO single = {.memory=pages};
    create = (SV_CREATE_ALLOCATION){.device=device,.count=1,.info=&single};
    ok = ok && !D3DKMTCreateAllocation(&create) && single.allocation != ids[0];
    *remaining = single.allocation;
    /* The caller owns pSystemMem. Keep it until device destruction. */
    if (!ok) D3DKMTDestroyAllocation(&resource);
    return ok;
}

static BOOL check_kmt_present(DWORD device)
{
    HWND window = CreateWindowExW(0,L"STATIC",L"",WS_POPUP,40,40,24,24,NULL,NULL,NULL,NULL);
    if (!window) return FALSE;
    HDC dc = GetDC(window);
    struct {
        DWORD device;
        HWND hwnd;
        DWORD source_id,source,destination,argb;
        RECT dst,src;
        DWORD count;
        const RECT *rects;
        DWORD present_count,interval,flags,broadcast_count,broadcast[64];
        HANDLE limit;
        unsigned long long history;
    } p = {.device=device,.hwnd=window,.argb=0xff112233,.flags=2};
    BOOL ok = dc && !D3DKMTPresent(&p) && GetPixel(dc,5,5)==RGB(17,34,51);
    p.flags |= 0x40;
    p.dst = (RECT){2,3,7,9};
    p.argb = 0xffaa5511;
    ok = ok && !D3DKMTPresent(&p) && GetPixel(dc,5,5)==RGB(170,85,17) &&
        GetPixel(dc,7,5)==RGB(17,34,51);
    p.flags = 4;
    ok = ok && D3DKMTPresent(&p)<0;
    ReleaseDC(window,dc);
    DestroyWindow(window);
    return ok;
}

static BOOL check_kmt_device(void)
{
    SV_OPEN_LUID adapter = {SV_DISPLAY_ADAPTER,0};
    if (D3DKMTOpenAdapterFromLuid(&adapter)) return FALSE;
    DWORD current[12];
    current[0] = 0;
    SV_ADAPTER_QUERY query = {adapter.handle,9,current,sizeof(current)-1};
    BOOL ok = D3DKMTQueryAdapterInfo(&query) < 0;
    query.size = sizeof(current);
    ok = ok && !D3DKMTQueryAdapterInfo(&query) &&
        current[1] == (DWORD)GetSystemMetrics(SM_CXSCREEN) &&
        current[2] == (DWORD)GetSystemMetrics(SM_CYSCREEN);
    SV_CREATE_DEVICE device;
    device.adapter = adapter.handle;
    device.flags = 0;
    if (D3DKMTCreateDevice(&device)) {
        D3DKMTCloseAdapter(&adapter.handle);
        return FALSE;
    }
    DWORD child = 0;
    BOOL streams = check_context_streams(device.device,&child);
    NtDisplayString(streams ? "PASS KMT context synchronization\n" : "FAIL KMT context synchronization\n");
    DWORD allocation = 0, *storage = NULL;
    BOOL memory = streams && check_kmt_memory(device.device,child,&allocation,&storage);
    NtDisplayString(memory ? "PASS KMT memory and null rendering\n" : "FAIL KMT memory and null rendering\n");
    BOOL present = check_kmt_present(device.device);
    NtDisplayString(present ? "PASS KMT color fill present\n" : "FAIL KMT color fill present\n");
    ok = ok && streams && memory && present;
    struct {
        DWORD adapter, source, width, height, format;
        void *methods;
        DWORD count;
    } samples = {adapter.handle,0,current[1],current[2],22,NULL,0};
    DWORD method[2] = {123,456};
    ok = ok && !D3DKMTGetMultisampleMethodList(&samples) && !samples.count;
    samples.methods = method;
    samples.count = 1;
    samples.source = 1;
    ok = ok && D3DKMTGetMultisampleMethodList(&samples) < 0 && samples.count == 1;
    samples.source = 0;
    ok = ok && !D3DKMTGetMultisampleMethodList(&samples) && !samples.count &&
         method[0] == 123 && method[1] == 456;

    DWORD get_limit[] = {device.device,2,0}, set_limit[] = {device.device,1,1};
    ok = ok && !D3DKMTSetQueuedLimit(get_limit) && get_limit[2] == 3 &&
         !D3DKMTSetQueuedLimit(set_limit) && !D3DKMTSetQueuedLimit(get_limit) && get_limit[2] == 1;
    set_limit[2] = 0;
    ok = ok && !D3DKMTSetQueuedLimit(set_limit) && !D3DKMTSetQueuedLimit(get_limit) && get_limit[2] == 3;
    DWORD state[] = {device.device,1,0}, source = 0, type = 1;
    SV_SOURCE_OWNER owner = {device.device,&type,&source,1};
    DWORD wait[] = {adapter.handle,device.device,0};
    ok = ok && device.device != adapter.handle && !D3DKMTGetDeviceState(state) &&
        state[2] == 1 && !D3DKMTSetVidPnSourceOwner(&owner) &&
        !D3DKMTWaitForVerticalBlankEvent(wait);
    owner.count = 0;
    if (D3DKMTSetVidPnSourceOwner(&owner) || D3DKMTDestroyDevice(&device.device)) ok = FALSE;
    SV_LOCK_ALLOCATION stale = {.device=device.device,.allocation=allocation,.flags=0x10};
    if (D3DKMTLock(&stale)>=0 || !VirtualFreeEx((HANDLE)-1,storage,0,0x8000)) ok = FALSE;
    ok = ok && D3DKMTDestroyContext(&child) < 0 && D3DKMTSetQueuedLimit(get_limit) < 0 && D3DKMTGetDeviceState(state) < 0 && D3DKMTWaitForVerticalBlankEvent(wait) < 0 &&
        D3DKMTDestroyDevice(&device.device) < 0;
    return !D3DKMTCloseAdapter(&adapter.handle) && D3DKMTCreateDevice(&device) < 0 && ok;
}

static BOOL check_display_interface(void)
{
    static const BYTE guid[16] = {0x80,0x51,0xa0,0x1c,0x99,0xa6,0x0a,0x45,
                                  0x9a,0x0c,0xde,0x4f,0xbe,0x3d,0xdd,0x89};
    HANDLE api = LoadLibraryA("setupapi.dll");
    if (!api) return FALSE;
    HANDLE (*open)(const BYTE *,const WCHAR *,HWND,DWORD) = GetProcAddress(api,"SetupDiGetClassDevsW");
    BOOL (*enumerate)(HANDLE,void *,const BYTE *,DWORD,void *) = GetProcAddress(api,"SetupDiEnumDeviceInterfaces");
    BOOL (*detail)(HANDLE,void *,void *,DWORD,DWORD *,void *) = GetProcAddress(api,"SetupDiGetDeviceInterfaceDetailW");
    BOOL (*close)(HANDLE) = GetProcAddress(api,"SetupDiDestroyDeviceInfoList");
    if (!open || !enumerate || !detail || !close) return FALSE;
    HANDLE set = open(guid,NULL,NULL,0x12);
    struct { DWORD size; BYTE guid[16]; DWORD flags; UINT_PTR token; } iface;
    struct { DWORD size; WCHAR path[128]; } info;
    iface.size = sizeof(iface);
    info.size = 8;
    DWORD size = 0;
    BOOL ok = set != (HANDLE)-1 && enumerate(set,NULL,guid,0,&iface) &&
        !detail(set,&iface,NULL,0,&size,NULL) && GetLastError()==122 &&
        size == 4 + sizeof(SV_DISPLAY_INTERFACE) &&
        detail(set,&iface,&info,size,NULL,NULL) &&
        !enumerate(set,NULL,guid,1,&iface) && GetLastError()==259;
    if (!close(set) || close(set) || !ok) return FALSE;
    SV_OPEN_DEVICE device = {info.path,0,{0,0}};
    if (D3DKMTOpenAdapterFromDeviceName(&device)) return FALSE;
    DWORD mode[12];
    mode[11] = 0xfeedface;
    struct { DWORD adapter,source; DWORD *buffer; DWORD count; } list = {device.handle,0,NULL,0};
    ok = !D3DKMTGetDisplayModeList(&list) && list.count==1;
    list.buffer = mode;
    ok = ok && !D3DKMTGetDisplayModeList(&list) &&
         mode[0] == (DWORD)GetSystemMetrics(SM_CXSCREEN) &&
         mode[1] == (DWORD)GetSystemMetrics(SM_CYSCREEN) && mode[11]==0xfeedface;
    DWORD request[] = {device.handle,0,0};
    ok = ok && !D3DKMTCheckMonitorPowerState(request) &&
         !D3DKMTCheckVidPnExclusiveOwnership(request) &&
         !D3DKMTWaitForVerticalBlankEvent(request);
    return !D3DKMTCloseAdapter(&device.handle) && D3DKMTCheckMonitorPowerState(request) && ok;
}

IMPORT DWORD GetEnvironmentVariableA(const char *, char *, DWORD);
IMPORT DWORD GetEnvironmentVariableW(const WCHAR *, WCHAR *, DWORD);
IMPORT BOOL SetDeviceGammaRamp(HDC, const void *);

static BOOL check_ansi_environment(void)
{
    char buffer[260];
    WCHAR wide[260];
    DWORD length = GetEnvironmentVariableW(L"SystemRoot",wide,260);
    if (!length || length >= 260 ||
        GetEnvironmentVariableA("sYsTeMrOoT",NULL,0) != length+1 ||
        GetEnvironmentVariableA("SYSTEMROOT",buffer,length) != length+1 ||
        GetEnvironmentVariableA("SystemRoot",buffer,length+1) != length)
        return FALSE;
    for (DWORD i=0; i<=length; ++i)
        if ((BYTE)buffer[i] != wide[i]) return FALSE;
    return !GetEnvironmentVariableA("SV_MISSING_TEST_VARIABLE",buffer,sizeof(buffer)) &&
           GetLastError() == 203;
}

static BOOL check_display_value(const WCHAR *key, const WCHAR *name, const WCHAR *expected)
{
    HANDLE handle;
    WCHAR value[128];
    DWORD size = sizeof(value), type = 0;
    if (RegOpenKeyExW((HANDLE)(UINT_PTR)0x80000002u,key,0,1,&handle)) return FALSE;
    LONG status = RegQueryValueExW(handle,name,NULL,&type,(BYTE *)value,&size);
    RegCloseKey(handle);
    if (status || type != 1 || size < 2 || size > sizeof(value) || (size & 1) ||
        value[size/2-1]) return FALSE;
    return CompareStringOrdinal(value,-1,expected,-1,TRUE) == 2;
}

static BOOL check_display_registry(const SV_DISPLAY_DEVICEW *adapter)
{
    static const WCHAR prefix[] = L"\\Registry\\Machine\\";
    const int length = sizeof(prefix)/sizeof(*prefix)-1;
    SV_DISPLAY_DEVICEW monitor;
    monitor.cb = sizeof(monitor);
    if (!EnumDisplayDevicesW(adapter->DeviceName,0,&monitor,0)) return FALSE;
    return CompareStringOrdinal(adapter->DeviceKey,length,prefix,length,TRUE) == 2 &&
           CompareStringOrdinal(monitor.DeviceKey,length,prefix,length,TRUE) == 2 &&
           check_display_value(L"HARDWARE\\DEVICEMAP\\VIDEO",L"\\Device\\Video0",adapter->DeviceKey) &&
           check_display_value(adapter->DeviceKey+length,L"DriverDesc",adapter->DeviceString) &&
           check_display_value(monitor.DeviceKey+length,L"DriverDesc",monitor.DeviceString);
}

static BOOL check_adapter(void)
{
    DWORD paths, modes;
    SV_PATH path;
    SV_MODE mode[2];
    if (GetDisplayConfigBufferSizes(2,&paths,&modes) || paths != 1 || modes != 2)
        return FALSE;
    modes = 1;
    path.flags = 0xdeadbeef;
    if (QueryDisplayConfig(2,&paths,&path,&modes,mode,NULL) != 122 ||
        path.flags != 0xdeadbeef) return FALSE;
    modes = 2;
    if (QueryDisplayConfig(2,&paths,&path,&modes,mode,NULL) ||
        path.source.mode != 0 || path.target.mode != 1 || mode[0].source.format != 4 ||
        mode[0].source.width != (DWORD)GetSystemMetrics(SM_CXSCREEN) ||
        mode[1].target.active.height != (DWORD)GetSystemMetrics(SM_CYSCREEN))
        return FALSE;
    SV_SOURCE_NAME source = {{1,sizeof(source),path.source.adapter,path.source.id}};
    SV_TARGET_NAME target = {{2,sizeof(target),path.target.adapter,path.target.id}};
    SV_PREFERRED_MODE preferred = {{3,sizeof(preferred),path.target.adapter,path.target.id}};
    SV_ADAPTER_NAME adapter = {{4,sizeof(adapter),path.source.adapter,0}};
    SV_DISPLAY_DEVICEW extended;
    extended.cb = sizeof(extended);
    if (!EnumDisplayDevicesW(NULL,0,&extended,2) ||
        extended.StateFlags != 5u || !check_display_registry(&extended) ||
        DisplayConfigGetDeviceInfo(&source.header) || DisplayConfigGetDeviceInfo(&target.header) ||
        DisplayConfigGetDeviceInfo(&preferred.header) || DisplayConfigGetDeviceInfo(&adapter.header) ||
        preferred.width != mode[0].source.width || preferred.height != mode[0].source.height ||
        preferred.signal.pixel_rate != mode[1].target.pixel_rate || !target.path[0] ||
        target.technology != path.target.technology) return FALSE;
    for (unsigned i=0; i<32; ++i) {
        if (extended.DeviceName[i] != source.name[i]) return FALSE;
        if (!source.name[i]) break;
    }
    source.header.size--;
    source.name[0] = '!';
    if (DisplayConfigGetDeviceInfo(&source.header) != 87 || source.name[0] != '!') return FALSE;
    target.header.adapter.high++;
    if (DisplayConfigGetDeviceInfo(&target.header) != 87) return FALSE;
    SV_OPEN_DEVICE named = {adapter.path,0,{0,0}};
    if (D3DKMTOpenAdapterFromDeviceName(&named)) return FALSE;
    DWORD value = 0;
    SV_ADAPTER_QUERY driver = {named.handle,13,&value,sizeof(value)};
    BOOL valid = named.adapter.low == path.source.adapter.low &&
        named.adapter.high == path.source.adapter.high &&
        D3DKMTQueryAdapterInfo(&driver) == (LONG)0xc00000bb && value == 0;
    driver.type = 15;
    valid = valid && !D3DKMTQueryAdapterInfo(&driver) && value == 6;
    driver.type = 1;
    valid = valid && D3DKMTQueryAdapterInfo(&driver) < 0 && value == 6;
    if (D3DKMTCloseAdapter(&named.handle) || !valid) return FALSE;
    SV_DEVMODEW settings;
    settings.dmSize = sizeof(settings);
    if (!EnumDisplaySettingsW(NULL,(DWORD)-1,&settings) ||
        ChangeDisplaySettingsExW(NULL,&settings,NULL,2,NULL)) return FALSE;
    settings.dmPelsWidth++;
    if (ChangeDisplaySettingsExW(NULL,&settings,NULL,2,NULL) != -2) return FALSE;
    SV_OPEN_DISPLAY display = {SV_DISPLAY_NAME,{0}};
    if (D3DKMTOpenAdapterFromGdiDisplayName(&display)) return FALSE;
    HANDLE event = NULL;
    SV_OPEN_DC device;
    device.dc = GetDC(NULL);
    BOOL ok = !D3DKMTOpenAdapterFromHdc(&device);
    if (ok) ok = !D3DKMTCloseAdapter(&device.result.handle) &&
        device.result.adapter.low == display.result.adapter.low &&
        display.result.adapter.low == path.source.adapter.low &&
        display.result.adapter.high == path.source.adapter.high;
    static WORD ramp[3][256];
    for (int i=0; i<256; ++i) ramp[0][i] = ramp[1][i] = ramp[2][i] = i*257;
    ok = ok && !SetDeviceGammaRamp(NULL,ramp) && GetLastError()==6 &&
         !SetDeviceGammaRamp(device.dc,NULL) && GetLastError()==87 &&
         !SetDeviceGammaRamp(device.dc,ramp) && GetLastError()==50;
    ReleaseDC(NULL,device.dc);
    ok = ok && !D3DKMTGetPresentQueueEvent(display.result.handle,&event);
    if (D3DKMTCloseAdapter(&display.result.handle) ||
        !D3DKMTCloseAdapter(&display.result.handle)) ok = FALSE;
    if (event) {
        ok = ok && WaitForSingleObject(event,0) == 258;
        CloseHandle(event);
    } else ok = FALSE;
    return ok;
}

static BOOL check_window_policy(HWND hwnd)
{
    HANDLE api = LoadLibraryA("dwmapi.dll");
    LONG (*set)(HWND,DWORD,const void *,DWORD) = GetProcAddress(api,"DwmSetWindowAttribute");
    LONG (*get)(HWND,DWORD,void *,DWORD) = GetProcAddress(api,"DwmGetWindowAttribute");
    DWORD info[4] = {0,0,0,0xdeadbeef}, policy = 2, flag = 1, value = 0;
    if (!set || !get || set(hwnd,2,&policy,4) || set(hwnd,3,&flag,4) ||
        set(hwnd,8,&policy,4) || get(hwnd,3,&value,4) || !value ||
        !GetWindowCompositionInfo(hwnd,info) || !(info[0]&64) || info[1]!=2 ||
        info[2]!=2 || info[3]!=0xdeadbeef || GetWindowCompositionInfo(NULL,info)) return FALSE;
    RECT rect;
    if (!GetWindowRect(hwnd,&rect)) return FALSE;
    int width = rect.right-rect.left, height = rect.bottom-rect.top;
    HRGN src = CreateRectRgn(0,0,width,height), dst = CreateRectRgn(0,0,0,0);
    RECT edge = {width-1,height-1,width+1,height+1};
    BOOL ok = src && dst && SetWindowRgn(hwnd,src,FALSE) && GetWindowRgn(hwnd,dst)==2 &&
              PtInRegion(dst,0,0) && !PtInRegion(dst,width,0) && RectInRegion(dst,&edge) &&
              SetWindowRgn(hwnd,NULL,FALSE) && !GetWindowRgn(hwnd,dst);
    if (dst) DeleteObject(dst);
    return ok;
}

static BOOL check_signal_wait(void)
{
    HANDLE a = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE b = CreateEventW(NULL, FALSE, TRUE, NULL);
    DWORD flags = 0;
    BOOL ok = a && b && !SignalObjectAndWait(a, b, 0, FALSE) &&
              !WaitForSingleObject(a, 0) && SignalObjectAndWait(a, b, 0, FALSE) == 258 &&
              !WaitForSingleObject(a, 0) && !WerSetFlags(1) &&
              !WerGetFlags((HANDLE)-1, &flags) && flags == 1 && !WerSetFlags(0);
    if (a) CloseHandle(a);
    if (b) CloseHandle(b);
    return ok;
}

static DWORD alpc_worker(void *name)
{
    HANDLE client = NULL;
    test_message msg = {4,44}, reply;
    msg.value = 17;
    UINT_PTR size = 44;
    LONG status = NtAlpcConnectPort(&client, name, NULL, NULL, 0x20000, NULL,
                                    &msg, &size, NULL, NULL, NULL);
    if (!status && size == 44 && msg.value == 23 && ImmDisableIME(0)) {
        msg.value = 41;
        status = NtAlpcSendWaitReceivePort(client, 0x20000, &msg, NULL, &reply,
                                           &size, NULL, NULL);
        if (!status && (size != 44 || reply.value != 42 || reply.type != 2)) status = -1;
    } else status = -1;
    request_status = status;
    if (client) CloseHandle(client);
    return 0;
}

static DWORD connect_worker(void *name)
{
    HANDLE client = NULL;
    DWORD size = 4, limit = 0, value = 17;
    struct { DWORD size, level; BYTE tracking, effective; } qos = {sizeof(qos), 2, 0, 0};
    LONG status = NtConnectPort(&client, name, &qos, NULL, NULL, &limit, &value, &size);
    if (!status && size == 4 && value == 23 && limit == 512)
        request_worker(client);
    else request_status = status ? status : -1;
    if (client) CloseHandle(client);
    return 0;
}

static BOOL check_handshake(HANDLE listener, void *name, BOOL alpc)
{
    HANDLE server = NULL;
    request_status = -1;
    DWORD tid = 0;
    HANDLE thread = CreateThread(NULL, 0, alpc ? alpc_worker : connect_worker, name, 0, &tid);
    if (!thread) return FALSE;
    union { test_message msg; BYTE buffer[512]; } packet;
    void *context = NULL;
    BOOL ok = !WaitForSingleObject(listener, 3000) &&
              !NtReplyWaitReceivePort(listener, NULL, NULL, &packet) &&
              packet.msg.type == 10 && packet.msg.value == 17;
    packet.msg.value = 23;
    ok = ok && !NtAcceptConnectPort(&server, (void *)123, &packet, TRUE, NULL, NULL) &&
         !NtCompleteConnectPort(server) && NtCompleteConnectPort(server) < 0 &&
         !WaitForSingleObject(listener, 3000);
    if (ok && alpc) {
        long long now = 0;
        UINT_PTR size = 40;
        ok = NtAlpcSendWaitReceivePort(listener, 0, NULL, NULL, &packet, &size, NULL, &now)
                == (LONG)0xc0000023 && size == 44 &&
             !NtAlpcSendWaitReceivePort(listener, 0, NULL, NULL, &packet, &size, NULL, &now) &&
             NtAlpcSendWaitReceivePort(listener, 0, NULL, NULL, &packet, &size, NULL, &now) == 258;
    } else ok = ok && !NtReplyWaitReceivePort(listener, &context, NULL, &packet) &&
                     context == (void *)123;
    ok = ok && packet.msg.value == 41 && tid && packet.msg.thread == tid;
    packet.msg.value = 42;
    ok = ok && !(alpc ? NtAlpcSendWaitReceivePort(server, 1, &packet, NULL, NULL, NULL, NULL, NULL)
                       : NtReplyPort(server, &packet)) &&
         !WaitForSingleObject(thread, 3000) && GetThreadId(thread) == tid && !request_status;
    if (server) CloseHandle(server);
    CloseHandle(thread);
    return ok;
}

IMPORT BOOL RegisterSessionPort(HANDLE, HANDLE);
IMPORT BOOL UnregisterSessionPort(void);

IMPORT BOOL DwmStartRedirection(DWORD);
IMPORT BOOL DwmStopRedirection(void);

static BOOL check_redirection(void)
{
    HANDLE api = LoadLibraryA("dwmapi.dll"), theme = LoadLibraryA("uxtheme.dll");
    if (!api || !theme) return FALSE;
    LONG (*enabled)(BOOL *) = GetProcAddress(api, "DwmIsCompositionEnabled");
    LONG (*flush)(void) = GetProcAddress(api, "DwmFlush");
    BOOL (*active)(void) = GetProcAddress(theme, "IsCompositionActive");
    LONG (*extend)(HWND, const RECT *) = GetProcAddress(api, "DwmExtendFrameIntoClientArea");
    LONG (*blur)(HWND, const void *) = GetProcAddress(api, "DwmEnableBlurBehindWindow");
    RECT margins = {1,1,1,1};
    struct { DWORD flags; BOOL enabled; HANDLE region; BOOL transition; } request = {1,TRUE,NULL,FALSE};
    HWND window = GetShellWindow();
    BOOL state = TRUE;
    return enabled && flush && active && extend && blur && window &&
           !enabled(&state) && !state && !active() &&
           extend(window, &margins) == (LONG)0x80263001 &&
           blur(window, &request) == (LONG)0x80263001 &&
           flush() == (LONG)0x80263001 && DwmStartRedirection(1) && !DwmStartRedirection(1) &&
           !enabled(&state) && state && active() && !flush() &&
           extend(window, &margins) == (LONG)0x80004001 &&
           blur(window, &request) == (LONG)0x80004001 &&
           DwmStopRedirection() && !enabled(&state) && !state && !active() &&
           flush() == (LONG)0x80263001 && DwmStartRedirection(1);
}

static BOOL check_session_port(void)
{
    HANDLE port = NULL, duplicate = NULL;
    WCHAR name[] = L"\\BaseNamedObjects\\SessionPortTest";
    struct { WORD length, maximum; WCHAR *buffer; } str = {sizeof(name)-2, sizeof(name), name};
    struct { DWORD size; HANDLE root; void *name; DWORD flags; void *sd, *qos; }
        attrs = {sizeof(attrs), NULL, &str, 0, NULL, NULL};
    if (NtCreateWaitablePort(&port, &attrs, 64, 512, 0) < 0) return FALSE;
    BOOL handshake = check_handshake(port, &str, FALSE);
    BOOL alpc = handshake && check_handshake(port, &str, TRUE);
    NtDisplayString(alpc ? "PASS ALPC inline messages\n" : "FAIL ALPC inline messages\n");
    handshake = handshake && alpc;
    NtDisplayString(handshake ? "PASS LPC connection\n" : "FAIL LPC connection\n");
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    BOOL ok = handshake && event && !DwmStartRedirection(1) && WaitForSingleObject(port, 0) == 258 &&
        NtCreateWaitablePort(&duplicate, &attrs, 64, 512, 0) == (LONG)0xc0000035 &&
        !RegisterSessionPort(event, event) && !RegisterSessionPort(port, port) &&
        RegisterSessionPort(port, event) && !RegisterSessionPort(port, event);
    BOOL redirected = ok && check_redirection();
    NtDisplayString(redirected ? "PASS composition transitions\n" : "FAIL composition transitions\n");
    CloseHandle(port);
    if (event) CloseHandle(event);
    if (duplicate) CloseHandle(duplicate);
    BOOL released = UnregisterSessionPort();
    if (!redirected || !released || UnregisterSessionPort() || DwmStopRedirection()) return FALSE;
    if (NtCreateWaitablePort(&port, &attrs, 64, 512, 0) < 0) return FALSE;
    HANDLE server = NULL;
    request_status = -1;
    HANDLE thread = CreateThread(NULL, 0, connect_worker, &str, 0, NULL);
    union { test_message msg; BYTE buffer[512]; } packet;
    BOOL pending = thread && !WaitForSingleObject(port, 3000) &&
                   !NtReplyWaitReceivePort(port, NULL, NULL, &packet) &&
                   !NtAcceptConnectPort(&server, NULL, &packet, TRUE, NULL, NULL);
    CloseHandle(port);
    BOOL cancelled = pending && !WaitForSingleObject(thread, 3000) &&
                     request_status == (LONG)0xc0000037 && NtCompleteConnectPort(server) < 0;
    if (server) CloseHandle(server);
    if (thread) CloseHandle(thread);
    NtDisplayString(cancelled ? "PASS interrupted handshake\n" : "FAIL interrupted handshake\n");
    return cancelled;
}

IMPORT HANDLE RegisterPowerSettingNotification(HWND, const DWORD *, DWORD);
IMPORT BOOL UnregisterPowerSettingNotification(HANDLE);
static BOOL check_power(HWND client)
{
    static const DWORD ac[] = {0x5d3e9a59,0x4b00e9d5,0x34ffbda6,0x486551ff};
    static const DWORD plan[] = {0x245d8541,0x44223943,0xa71325b0,0xb779f684};
    HANDLE a = RegisterPowerSettingNotification(client, ac, 0);
    HANDLE b = RegisterPowerSettingNotification(client, plan, 0);
    return a && b && a != b && power_events == 3 &&
        UnregisterPowerSettingNotification(a) && !UnregisterPowerSettingNotification(a) &&
        UnregisterPowerSettingNotification(b);
}

IMPORT BOOL RegisterGhostWindow(HWND, HWND);
IMPORT BOOL RegisterFrostWindow(HWND, HWND);
IMPORT BOOL RegisterErrorReportingDialog(HWND, DWORD);
IMPORT HWND GhostWindowFromHungWindow(HWND);
IMPORT HWND HungWindowFromGhostWindow(HWND);
IMPORT HANDLE OpenThreadDesktop(DWORD, DWORD, BOOL, DWORD);
IMPORT BOOL CloseDesktop(HANDLE);

static BOOL check_window_relations(HWND client)
{
    HANDLE desktop = OpenThreadDesktop(GetCurrentThreadId(), 0, FALSE, 3);
    if (!desktop || !CloseDesktop(desktop) || OpenThreadDesktop(0, 0, FALSE, 3))
        return FALSE;
    HWND ghost = CreateWindowExW(0, L"Ghost", NULL, WS_POPUP,
                                  0, 0, 100, 100, NULL, NULL, NULL, NULL);
    if (!ghost) return FALSE;
    BOOL ok = RegisterGhostWindow(client, ghost) &&
              GhostWindowFromHungWindow(client) == ghost &&
              HungWindowFromGhostWindow(ghost) == client &&
              RegisterFrostWindow(client, ghost) &&
              RegisterErrorReportingDialog(ghost, 1);
    DestroyWindow(ghost);
    if (!ok || GhostWindowFromHungWindow(client) ||
        RegisterGhostWindow(client, ghost) || RegisterErrorReportingDialog(ghost, 0))
        return FALSE;
    HRGN region = CreateRectRgn(0, 0, 0, 0);
    if (!region) return FALSE;
    ok = InvalidateRect(client, NULL, FALSE) && GetUpdateRgn(client, region, FALSE) == 2 &&
         ValidateRect(client, NULL) && GetUpdateRgn(client, region, FALSE) == 1;
    DeleteObject(region);
    return ok;
}

typedef struct { DWORD share, local; } TEST_MUTEX_OPEN;
typedef struct { UINT_PTR key; TEST_MUTEX_OPEN handles; } TEST_MUTEX_CREATE;
typedef struct { DWORD local; UINT_PTR key; const long long *timeout; UINT_PTR fence; } TEST_MUTEX_WAIT;
typedef struct { DWORD local; UINT_PTR key, fence; } TEST_MUTEX_RELEASE;
IMPORT LONG D3DKMTCreateKeyedMutex(TEST_MUTEX_CREATE *);
IMPORT LONG D3DKMTOpenKeyedMutex(TEST_MUTEX_OPEN *);
IMPORT LONG D3DKMTDestroyKeyedMutex(const DWORD *);
IMPORT LONG D3DKMTAcquireKeyedMutex(TEST_MUTEX_WAIT *);
IMPORT LONG D3DKMTReleaseKeyedMutex(const TEST_MUTEX_RELEASE *);
typedef struct { HANDLE process, thread; DWORD pid, tid; } TEST_PROCESS_INFO;
IMPORT BOOL CreateProcessW(const WCHAR *,WCHAR *,void *,void *,BOOL,DWORD,void *,
                           const WCHAR *,void *,TEST_PROCESS_INFO *);
IMPORT WCHAR *GetCommandLineW(void);

IMPORT LONG NtCreateSection(HANDLE *,DWORD,void *,long long *,DWORD,DWORD,HANDLE);
IMPORT LONG NtMapViewOfSection(HANDLE,HANDLE,void **,UINT_PTR,UINT_PTR,long long *,UINT_PTR *,DWORD,DWORD,DWORD);
IMPORT LONG NtUnmapViewOfSection(HANDLE,void *);
IMPORT LONG D3DKMTQueryResourceInfo(void *);
IMPORT LONG D3DKMTGetRuntimeData(const void *);
IMPORT LONG D3DKMTOpenResource(void *);
IMPORT LONG D3DKMTOpenResource2(void *);

static BOOL open_shared_pixels(DWORD share)
{
    SV_OPEN_LUID adapter = {SV_DISPLAY_ADAPTER,0};
    if (D3DKMTOpenAdapterFromLuid(&adapter)) return FALSE;
    SV_CREATE_DEVICE d = {.adapter=adapter.handle};
    if (D3DKMTCreateDevice(&d)) return FALSE;
    struct { DWORD device, share; void *data; DWORD bytes,total,driver,count; }
        query = {d.device,share};
    DWORD tag = 0;
    struct { DWORD adapter, share; void *data; DWORD bytes; }
        runtime = {adapter.handle,share,&tag,sizeof(tag)};
    BOOL ok = !D3DKMTQueryResourceInfo(&query) && query.count==1 && query.bytes==4 &&
        !query.total && !query.driver && !D3DKMTGetRuntimeData(&runtime) && tag==0x13572468;
    for (int i=0; ok && i<2; ++i) {
        struct { DWORD allocation; void *driver; DWORD size; UINT_PTR gpu,reserved[6]; } info = {0};
        struct {
            DWORD device,share,count;
            void *info,*runtime;
            DWORD bytes;
            void *driver;
            DWORD driver_bytes;
            void *total;
            DWORD total_bytes,resource;
        } open = {d.device,share,1,&info,&tag,4};
        tag = 0;
        ok = !(i ? D3DKMTOpenResource2(&open) : D3DKMTOpenResource(&open)) && tag==0x13572468;
        SV_LOCK_ALLOCATION lock = {.device=d.device,.allocation=info.allocation,.flags=16};
        if (ok && !D3DKMTLock(&lock)) {
            volatile DWORD *pixels = lock.data;
            ok = pixels[0] == 0x11223344u + i;
            pixels[0]++;
            SV_UNLOCK_ALLOCATION unlock = {d.device,1,&info.allocation};
            SV_ALLOCATION_LIST list = {d.device,open.resource,NULL,0};
            ok = ok && !D3DKMTUnlock(&unlock) && !D3DKMTDestroyAllocation(&list);
        } else ok = FALSE;
    }
    return !D3DKMTDestroyDevice(&d.device) && !D3DKMTCloseAdapter(&adapter.handle) && ok;
}

static void keyed_mutex_child(void)
{
    const WCHAR *s = GetCommandLineW();
    if (!s) return;
    while (*s && *s != '#') ++s;
    if (!*s) return;
    TEST_MUTEX_OPEN opened = {0};
    for (++s; *s; ++s) {
        if (*s < '0' || *s > '9') ExitProcess(10);
        opened.share = opened.share*10 + (*s-'0');
    }
    if (D3DKMTOpenKeyedMutex(&opened)) ExitProcess(11);
    long long due = -50000000;
    TEST_MUTEX_WAIT wait = {opened.local,0x100000002ull,&due,0};
    if (D3DKMTAcquireKeyedMutex(&wait) || (wait.fence >> 32) != 2) ExitProcess(12);
    HWND other = FindWindowW(L"static",L"KmtShareOwner");
    if (!other || FindWindowExW(NULL,NULL,L"STATIC",L"kmtshareowner") != other ||
        FindWindowExW(NULL,other,L"STATIC",L"KmtShareOwner")) ExitProcess(14);
    NtDisplayString("PASS cross-process window lookup\n");
    if (!open_shared_pixels((DWORD)wait.fence)) ExitProcess(15);
    NtDisplayString("PASS KMT shared resource mapping\n");
    TEST_MUTEX_RELEASE release = {opened.local,0x300000004ull,0x400000005ull};
    if (D3DKMTReleaseKeyedMutex(&release) || D3DKMTDestroyKeyedMutex(&opened.local))
        ExitProcess(13);
    ExitProcess(0);
}

static BOOL check_keyed_mutex(void)
{
    TEST_MUTEX_CREATE create = {0x100000001ull};
    if (D3DKMTCreateKeyedMutex(&create)) return FALSE;
    TEST_MUTEX_OPEN alias = {create.handles.share,0};
    if (D3DKMTOpenKeyedMutex(&alias)) return FALSE;
    long long zero = 0, due = -50000000;
    TEST_MUTEX_WAIT wait = {create.handles.local,1,&zero,0};
    BOOL ok = D3DKMTAcquireKeyedMutex(&wait)==258;
    wait.key = create.key;
    ok = ok && !D3DKMTAcquireKeyedMutex(&wait) && !wait.fence;
    TEST_MUTEX_RELEASE release = {alias.local,0x100000002ull,0x200000003ull};
    ok = ok && D3DKMTReleaseKeyedMutex(&release)<0;
    release.local = create.handles.local;
    HWND owner = CreateWindowExW(0,L"STATIC",L"KmtShareOwner",WS_POPUP,0,0,8,8,NULL,NULL,NULL,NULL);
    SV_OPEN_LUID adapter = {SV_DISPLAY_ADAPTER,0};
    HANDLE section = NULL;
    long long length = 4096;
    UINT_PTR size = 0;
    void *view = NULL;
    if (!owner || D3DKMTOpenAdapterFromLuid(&adapter) ||
        NtCreateSection(&section,6,NULL,&length,4,0x8000000,NULL) ||
        NtMapViewOfSection(section,(HANDLE)-1,&view,0,0,NULL,&size,2,0,4)) return FALSE;
    CloseHandle(section);
    SV_CREATE_DEVICE d = {.adapter=adapter.handle};
    if (D3DKMTCreateDevice(&d)) return FALSE;
    DWORD tag = 0x13572468;
    *(volatile DWORD *)view = 0x11223344;
    SV_ALLOCATION_INFO info = {.memory=view};
    SV_CREATE_ALLOCATION allocation = {.device=d.device,.count=1,.info=&info,.flags=7,
                                        .runtime=&tag,.runtime_bytes=4};
    ok = ok && !D3DKMTCreateAllocation(&allocation) && allocation.share;
    release.fence = 0x200000000ull | allocation.share;
    WCHAR command[] = L"DESKTEST.EXE #0000000000";
    DWORD share = create.handles.share;
    for (int i=sizeof(command)/sizeof(*command)-2; command[i]!='#'; --i) {
        command[i] = '0'+share%10;
        share /= 10;
    }
    DWORD startup[26] = {104};
    TEST_PROCESS_INFO child = {0};
    if (ok && CreateProcessW(L"C:\\DESKTEST.EXE",command,NULL,NULL,FALSE,0,NULL,NULL,startup,&child)) {
        CloseHandle(child.thread);
        wait.timeout = &due;
        wait.key = 0x300000004ull;
        ok = !D3DKMTReleaseKeyedMutex(&release) && !D3DKMTAcquireKeyedMutex(&wait) &&
             wait.fence == 0x400000005ull && !WaitForSingleObject(child.process,5000);
        CloseHandle(child.process);
    } else ok = FALSE;
    if (*(volatile DWORD *)view != 0x11223346 || D3DKMTDestroyDevice(&d.device)) ok = FALSE;
    struct { DWORD adapter, share; void *data; DWORD bytes; }
        stale = {adapter.handle,allocation.share,&tag,4};
    if (D3DKMTGetRuntimeData(&stale)>=0 || D3DKMTCloseAdapter(&adapter.handle)) ok = FALSE;
    NtUnmapViewOfSection((HANDLE)-1,view);
    DestroyWindow(owner);
    if (D3DKMTDestroyKeyedMutex(&create.handles.local)) ok = FALSE;
    wait.local = alias.local;
    wait.timeout = &zero;
    ok = ok && D3DKMTAcquireKeyedMutex(&wait)==0x80;
    if (D3DKMTDestroyKeyedMutex(&alias.local)) ok = FALSE;
    return ok && D3DKMTDestroyKeyedMutex(&alias.local)<0 && D3DKMTOpenKeyedMutex(&alias)<0;
}

void start(void)
{
    keyed_mutex_child();
    BOOL buffers = check_variant_buffers();
    NtDisplayString(buffers ? "PASS VARIANT and PROPVARIANT byte buffers\n" : "FAIL VARIANT and PROPVARIANT byte buffers\n");
    BOOL pump = check_pump();
    NtDisplayString(pump ? "PASS USER message pump hook\n" : "FAIL USER message pump hook\n");
    BOOL apartments = check_apartment();
    NtDisplayString(apartments ? "PASS COM apartment lifecycle\n" : "FAIL COM apartment lifecycle\n");
    BOOL binding = check_folder_binding();
    NtDisplayString(binding ? "PASS IShellFolder binding and attributes\n" : "FAIL IShellFolder binding and attributes\n");
    BOOL default_show=check_default_show();
    NtDisplayString(default_show ? "PASS default coordinates and show command\n" :
                                   "FAIL default coordinates and show command\n");
    BOOL worker = check_shell_worker();
    NtDisplayString(worker ? "PASS shell worker startup\n" : "FAIL shell worker startup\n");
    BOOL records = check_structure_array();
    NtDisplayString(records ? "PASS DSA record ownership\n" : "FAIL DSA record ownership\n");
    BOOL pointers = check_pointer_array();
    NtDisplayString(pointers ? "PASS DPA ordinals and callbacks\n" : "FAIL DPA ordinals and callbacks\n");
    BOOL bags = check_view_bags();
    NtDisplayString(bags ? "PASS view property bags and 4K stream\n" : "FAIL view property bags and 4K stream\n");
    BOOL clsid_keys = check_clsid_registry();
    NtDisplayString(clsid_keys ? "PASS SHLWAPI ordinal 344 registry access\n" :
                                 "FAIL SHLWAPI ordinal 344 registry access\n");
    BOOL helpers = check_shell_helpers();
    NtDisplayString(helpers ? "PASS SHLWAPI URL, number and owner\n" : "FAIL SHLWAPI URL, number and owner\n");
    BOOL ansiRegistry = check_ansi_registry();
    NtDisplayString(ansiRegistry ? "PASS ANSI registry and privilege lookup\n" : "FAIL ANSI registry and privilege lookup\n");
    BOOL categoriesOk = check_categories();
    NtDisplayString(categoriesOk ? "PASS COM category filters\n" : "FAIL COM category filters\n");
    BOOL measurement = check_menu_measurement();
    NtDisplayString(measurement ? "PASS menu measurement\n" : "FAIL menu measurement\n");
    BOOL descriptions = check_descriptions();
    NtDisplayString(descriptions ? "PASS folder and view descriptions\n" : "FAIL folder and view descriptions\n");
    BOOL conditionOk = check_condition();
    NtDisplayString(conditionOk ? "PASS search condition clone\n" : "FAIL search condition clone\n");
    BOOL stack = check_stack();
    NtDisplayString(stack ? "PASS stack capture\n" : "FAIL stack capture\n");
    BOOL search = check_file_search();
    NtDisplayString(search ? "PASS file search masks\n" : "FAIL file search masks\n");
    BOOL selection = check_selection();
    NtDisplayString(selection ? "PASS shell selection round trip\n" : "FAIL shell selection round trip\n");
    BOOL resources = check_resource_icon();
    NtDisplayString(resources ? "PASS datafile icon extraction\n" : "FAIL datafile icon extraction\n");
    BOOL strip_ok = check_strip_alpha();
    NtDisplayString(strip_ok ? "PASS image strip transparency\n" : "FAIL image strip transparency\n");
    BOOL images = strip_ok && check_images() && check_image_interfaces() && check_stock_icons();
    NtDisplayString(images ? "PASS system image lists\n" : "FAIL system image lists\n");
    BOOL reporting = check_reporting();
    NtDisplayString(reporting ? "PASS event and version APIs\n" : "FAIL event and version APIs\n");
    BOOL keyed = check_keyed_mutex();
    NtDisplayString(keyed ? "PASS KMT cross-process keyed mutex\n" : "FAIL KMT cross-process keyed mutex\n");
    BOOL widths = check_event_argument_width();
    NtDisplayString(widths ? "PASS event argument widths\n" : "FAIL event argument widths\n");
    BOOL kmt_ok = check_kmt_device();
    NtDisplayString(kmt_ok ? "PASS KMT device lifetime\n" : "FAIL KMT device lifetime\n");
    BOOL memory_ok = check_memory_dc();
    NtDisplayString(memory_ok ? "PASS borrowed memory DC\n" : "FAIL borrowed memory DC\n");
    BOOL interface_ok = check_display_interface();
    NtDisplayString(interface_ok ? "PASS display interface\n" : "FAIL display interface\n");
    BOOL env_ok = check_ansi_environment();
    NtDisplayString(env_ok ? "PASS ANSI environment lookup\n" : "FAIL ANSI environment lookup\n");
    BOOL adapter_ok = check_adapter();
    NtDisplayString(adapter_ok ? "PASS display adapter\n" : "FAIL display adapter\n");
    BOOL display = check_display();
    NtDisplayString(display ? "PASS display enumeration\n" : "FAIL display enumeration\n");
    BOOL volume = check_volume();
    NtDisplayString(volume ? "PASS FAT volume geometry\n" : "FAIL FAT volume geometry\n");
    /* This guest exercises both sides of RegisterSessionPort itself.
     * Reserve the session for the test compositor before creating the shell. */
    HANDLE service_key = NULL;
    DWORD disabled = 4;
    if (RegOpenKeyExW((HANDLE)(UINT_PTR)0x80000002u,
                      L"SYSTEM\\CurrentControlSet\\Services\\UxSms", 0, 2, &service_key) ||
        RegSetValueExW(service_key, L"Start", 0, 4, (const BYTE *)&disabled, sizeof(disabled))) {
        NtDisplayString("FAIL isolate compositor session\n");
        ExitProcess(1);
    }
    RegCloseKey(service_key);
    tray taskbar = {&table};
    HWND desktop = SHCreateDesktop(&taskbar);
    BOOL drag = desktop && check_drag(desktop);
    NtDisplayString(drag ? "PASS drag image lifecycle\n" : "FAIL drag image lifecycle\n");
    int ok = drag && desktop && registered == desktop && GetShellWindow() == desktop;
    HWND view = GetDlgItem(desktop, 1), icons = GetDlgItem(view, 1);
    struct {
        UINT mask;
        int index, sub;
        UINT state, state_mask;
        WCHAR *text;
        int capacity, image;
        LPARAM path;
    } first = {0};
    WCHAR label[64];
    first.mask = 7;
    first.text = label;
    first.capacity = 64;
    BOOL files = view && icons && SendMessageW(icons, 0x1004, 0, 0) >= 1 &&
                 SendMessageW(icons, 0x104b, 0, (LPARAM)&first) && first.path &&
                 first.image >= 0 && label[0];
    if (files) {
        const WCHAR *target = (const WCHAR *)first.path;
        int length = 0;
        while (target[length]) ++length;
        files = length > 4 && target[length-4] == '.' && target[length-3] == 'e' &&
                target[length-2] == 'x' && target[length-1] == 'e';
    }
    NtDisplayString(files ? "PASS desktop folder and shortcut icons\n" : "FAIL desktop folder and shortcut icons\n");
    ok = ok && files;
    WNDCLASSEXW cls = {0};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = receive;
    cls.lpszClassName = L"NotifyGuest";
    RegisterClassExW(&cls);
    HWND client = CreateWindowExW(0, cls.lpszClassName, NULL, WS_POPUP | WS_VSCROLL,
                                    0, 0, 100, 100, NULL, NULL, NULL, NULL);
    ok = ok && !SetShellWindow(client) && GetShellWindow() == desktop;
    BOOL policy = check_window_policy(client), sync = check_named_sync();
    NtDisplayString(policy ? "PASS composition policy and regions\n" : "FAIL composition policy and regions\n");
    NtDisplayString(sync ? "PASS named sync and pulse\n" : "FAIL named sync and pulse\n");
    ok = ok && policy && sync;
    BOOL signal = check_signal_wait();
    NtDisplayString(signal ? "PASS signal wait and WER\n" : "FAIL signal wait and WER\n");
    ok = ok && signal;
    BOOL messages = check_port_messages();
    NtDisplayString(messages ? "PASS LPC request reply\n" : "FAIL LPC request reply\n");
    ok = ok && messages;
    BOOL port = check_session_port();
    NtDisplayString(port ? "PASS session port\n" : "FAIL session port\n");
    ok = ok && port;
    BOOL power = check_power(client);
    NtDisplayString(power ? "PASS power setting notifications\n" : "FAIL power setting notifications\n");
    ok = ok && power;
    BOOL relations = check_window_relations(client);
    NtDisplayString(relations ? "PASS window relations\n" : "FAIL window relations\n");
    ok = ok && relations;
    BOOL queue = check_queue(), input = check_input(client);
    BOOL transform = check_transform(), dispatch = check_dispatch();
    NtDisplayString(queue ? "PASS thread queue\n" : "FAIL thread queue\n");
    NtDisplayString(input ? "PASS input context\n" : "FAIL input context\n");
    NtDisplayString(transform ? "PASS world transform\n" : "FAIL world transform\n");
    NtDisplayString(dispatch ? "PASS dispatch and URL buffers\n" : "FAIL dispatch and URL buffers\n");
    HWND link = CreateWindowExW(0, L"SysLink", L"<A id=\"prefs\">Preferences</A>",
                                WS_CHILD, 0, 0, 100, 24, client, (HMENU)72, 0, 0);
    LONG ideal[2] = {0};
    BOOL link_ok = link && SendMessageW(link, 0x701, 100, (LPARAM)ideal) > 0 && ideal[0] > 0;
    if (link) {
        SendMessageW(link, WM_KEYDOWN, 13, 0);
        DestroyWindow(link);
    }
    link_ok = link_ok && link_activated;
    NtDisplayString(link_ok ? "PASS SysLink sizing and activation\n" : "FAIL SysLink sizing and activation\n");
    BOOL scheduler_ok=check_scheduler();
    NtDisplayString(scheduler_ok ? "PASS shell runnable task\n" : "FAIL shell runnable task\n");
    BOOL resolver_ok=check_resolver(client);
    NtDisplayString(resolver_ok ? "PASS application identity\n" : "FAIL application identity\n");
    BOOL site_ok=check_site();
    NtDisplayString(site_ok ? "PASS object site binding\n" : "FAIL object site binding\n");
    BOOL context_ok=check_context();
    NtDisplayString(context_ok ? "PASS isolated binding contexts\n" : "FAIL isolated binding contexts\n");
    BOOL registration_ok=check_class_registration();
    NtDisplayString(registration_ok ? "PASS registered COM factory\n" : "FAIL registered COM factory\n");
    BOOL font_ok = check_icon_font();
    NtDisplayString(font_ok ? "PASS icon font selection\n" : "FAIL icon font selection\n");
    BOOL list_ok = check_list(client);
    NtDisplayString(list_ok ? "PASS list view column layout\n" : "FAIL list view column layout\n");
    BOOL pager_ok = check_pager(client), tooltip_ok = check_tooltip(client);
    NtDisplayString(pager_ok ? "PASS pager child layout\n" : "FAIL pager child layout\n");
    NtDisplayString(tooltip_ok ? "PASS tooltip lifetime\n" : "FAIL tooltip lifetime\n");
    BOOL subscription = check_session_subscription(client);
    NtDisplayString(subscription ? "PASS session notification lifetime\n" : "FAIL session notification lifetime\n");
    BOOL split_ok=check_split(client);
    NtDisplayString(split_ok ? "PASS split button actions\n" : "FAIL split button actions\n");
    BOOL view_ok = check_folder_view(client);
    NtDisplayString(view_ok ? "PASS shell folder view lifecycle\n" : "FAIL shell folder view lifecycle\n");
    BOOL vm_ok = check_local_alloc();
    NtDisplayString(vm_ok ? "PASS local VirtualAllocEx and VirtualFreeEx\n" : "FAIL local VirtualAllocEx and VirtualFreeEx\n");
    BOOL cursor_ok = check_cursor_info();
    NtDisplayString(cursor_ok ? "PASS cursor state and coordinates\n" : "FAIL cursor state and coordinates\n");
    BOOL combo_ok = check_comboex(client);
    NtDisplayString(combo_ok ? "PASS ComboBoxEx children and items\n" : "FAIL ComboBoxEx children and items\n");
    BOOL toolbar_ok = check_toolbar_strings(client);
    NtDisplayString(toolbar_ok ? "PASS toolbar string ownership and indices\n" : "FAIL toolbar string ownership and indices\n");
    BOOL rebar_ok = check_rebar(client);
    NtDisplayString(rebar_ok ? "PASS rebar band geometry\n" : "FAIL rebar band geometry\n");
    BOOL bars = check_appbars(client);
    NtDisplayString(bars ? "PASS appbar work area\n" : "FAIL appbar work area\n");
    BOOL scroll = check_scroll(client);
    NtDisplayString(scroll ? "PASS drag autoscroll\n" : "FAIL drag autoscroll\n");
    BOOL properties = check_properties(client, desktop);
    BOOL formats = check_formats();
    NtDisplayString(properties ? "PASS window property stores\n" : "FAIL window property stores\n");
    NtDisplayString(formats ? "PASS FORMATETC enumerator\n" : "FAIL FORMATETC enumerator\n");
    watch entry = {NULL, TRUE};
    DWORD openWatch = SHChangeNotifyRegister(client, 2, 0x2000, 0x502, 1, &entry);
    void *openedId = ILCreateFromPathW(L"C:\\DESKTEST.EXE");
    BOOL signaled = openWatch && openedId && SignalFileOpen(openedId) && opened == 1 &&
        !SignalFileOpen(NULL) && SHChangeNotifyDeregister(openWatch);
    ILFree(openedId);
    NtDisplayString(signaled ? "PASS file open notification\n" : "FAIL file open notification\n");
    cookie = SHChangeNotifyRegister(client, 0x8002, 4, 0x501, 1, &entry);
    SHChangeNotify(2, 5, deleted, NULL);
    SHChangeNotify(4, 5, deleted, NULL);
    SHChangeNotify(4, 5, deleted, NULL);
    int notify = cookie && delivered == 1 && !SHChangeNotifyDeregister(cookie);
    NtDisplayString(notify ? "PASS shell notifications\n" : "FAIL shell notifications\n");
    ShellDDEInit(TRUE);
    HWND server = FindWindowW(L"SvShellDDE", NULL);
    ATOM name = GlobalAddAtomW(L"Progman");
    SendMessageW(server, 0x3e0, (WPARAM)client, name | ((LPARAM)name << 16));
    GlobalDeleteAtom(name);
    ShellDDEInit(FALSE);
    NtDisplayString(connected ? "PASS shell DDE initiation\n" : "FAIL shell DDE initiation\n");
    destroy_target = client;
    BOOL destroy = !IsWindowInDestroy(client);
    DestroyWindow(client);
    destroy = destroy && seen_destroy && !IsWindowInDestroy(client);
    NtDisplayString(destroy ? "PASS destruction state\n" : "FAIL destruction state\n");
    ok = ok && destroy;
    DWORD initial = 0, value = 0, readback = 0x42;
    SHGetSetSettings(&initial, 0x4000, FALSE);
    value = initial ^ 0x1000;
    SHGetSetSettings(&value, 0x4000, TRUE);
    SHGetSetSettings(&readback, 0x4000, FALSE);
    SHGetSetSettings(&initial, 0x4000, TRUE);
    cabinet original, changed, check;
    BOOL cabinetOk = ReadCabinetState(&original, sizeof(original));
    if (cabinetOk) {
        changed = original;
        changed.flags ^= 0x20;
        check = original;
        cabinetOk = WriteCabinetState(&changed)
            && !ReadCabinetState(&check, sizeof(check) - 1)
            && check.flags == original.flags
            && ReadCabinetState(&check, sizeof(check))
            && check.flags == changed.flags && check.filter == original.filter;
        cabinetOk = WriteCabinetState(&original) && cabinetOk;
    }
    NtDisplayString(cabinetOk ? "PASS cabinet state\n" : "FAIL cabinet state\n");
    BOOL settings = cabinetOk && readback == (value | 0x42);
    NtDisplayString(settings ? "PASS shell settings\n" : "FAIL shell settings\n");
    ok = ok && PostMessageW(desktop, WM_CLOSE, 0, 0) &&
         SHDesktopMessageLoop(desktop) && !GetShellWindow();
    HWND again = SHCreateDesktop(&taskbar);
    ok = ok && again && again != desktop && GetShellWindow() == again &&
         DestroyWindow(again) && !GetShellWindow();
    NtDisplayString(ok ? "PASS shell desktop lifecycle\n" : "FAIL shell desktop lifecycle\n");
    ExitProcess(!(buffers && pump && apartments && binding && clsid_keys && default_show && subscription && scheduler_ok && resolver_ok && site_ok && context_ok && registration_ok && split_ok && font_ok && list_ok && view_ok && vm_ok && cursor_ok && combo_ok && toolbar_ok && rebar_ok && pager_ok && tooltip_ok && link_ok && records && worker && pointers && queue && input && transform && dispatch && bags && helpers && measurement && ansiRegistry && categoriesOk && descriptions && conditionOk && stack && bars && scroll && search && selection && resources && images && properties && formats && reporting && keyed && widths && kmt_ok && memory_ok && interface_ok && env_ok && adapter_ok && display && volume && ok && notify && signaled && connected && settings));
}
