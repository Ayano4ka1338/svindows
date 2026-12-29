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

static LRESULT receive(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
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

void start(void)
{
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
    BOOL volume = check_volume();
    NtDisplayString(volume ? "PASS FAT volume geometry\n" : "FAIL FAT volume geometry\n");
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
    DestroyWindow(client);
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
    ExitProcess(!(buffers && pump && apartments && binding && clsid_keys && default_show && subscription && scheduler_ok && resolver_ok && site_ok && context_ok && registration_ok && split_ok && font_ok && list_ok && view_ok && vm_ok && cursor_ok && combo_ok && toolbar_ok && rebar_ok && pager_ok && tooltip_ok && link_ok && records && worker && pointers && queue && input && transform && dispatch && bags && helpers && measurement && ansiRegistry && categoriesOk && descriptions && conditionOk && stack && bars && scroll && search && selection && resources && images && properties && formats && volume && ok && notify && signaled && connected && settings));
}
