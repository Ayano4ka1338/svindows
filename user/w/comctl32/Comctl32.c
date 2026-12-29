#include "Internal.h"

__declspec(dllimport) HANDLE GetProcessHeap(void);
__declspec(dllimport) void *HeapAlloc(HANDLE, DWORD, ULONG_PTR);
__declspec(dllimport) BOOL HeapFree(HANDLE, DWORD, void *);

void *SvComctlAlloc(ULONG_PTR bytes)
{ return HeapAlloc(GetProcessHeap(), 8, bytes ? bytes : 1); }
void SvComctlFree(void *memory)
{ if (memory) HeapFree(GetProcessHeap(), 0, memory); }
#include "PointerArray.inc"
#include "StructureArray.inc"
#include "SysLink.inc"
#include "Pager.inc"
#include "Tooltip.inc"
#include "Rebar.inc"
#include "ComboEx.inc"
#include "ClientRect.inc"
#include "MenuHelp.inc"

void SvComctlFill(HDC dc, const RECT *rect, COLORREF color)
{
    if (!dc || !rect || rect->right <= rect->left || rect->bottom <= rect->top) return;
    HBRUSH brush = CreateSolidBrush(color);
    if (!brush) return;
    HGDIOBJ old = SelectObject(dc, brush);
    PatBlt(dc, rect->left, rect->top, rect->right - rect->left,
           rect->bottom - rect->top, PATCOPY);
    SelectObject(dc, old);
    DeleteObject(brush);
}

static BOOL date_registered,updown_registered,tree_registered;
static BOOL progress_registered, status_registered, trackbar_registered, tab_registered, listview_registered, toolbar_registered;
COMCTL32_API BOOL InitCommonControlsEx(const INITCOMMONCONTROLSEX *controls)
{
    if (!controls || controls->dwSize != sizeof(*controls)) return FALSE;
    DWORD flags = controls->dwICC;
    if (flags & ICC_USEREX_CLASSES) {
        WNDCLASSEXW wc = {0};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = comboex_proc;
        wc.lpszClassName = L"ComboBoxEx32";
        if (!RegisterClassExW(&wc)) return FALSE;
    }
    static BOOL link_registered, pager_registered, tooltip_registered;
    if ((flags & (ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | 2)) && !tooltip_registered) {
        WNDCLASSEXW wc = {0};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = tooltip_proc;
        wc.lpszClassName = L"tooltips_class32";
        if (!RegisterClassExW(&wc)) return FALSE;
        tooltip_registered = TRUE;
    }
    if ((flags & 0x1000) && !pager_registered) {
        WNDCLASSEXW wc = {0};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = pager_proc;
        wc.lpszClassName = L"SysPager";
        if (!RegisterClassExW(&wc)) return FALSE;
        pager_registered = TRUE;
    }
    if ((flags & 0x8000) && !link_registered) {
        if (!register_link()) return FALSE;
        link_registered = TRUE;
    }
    if ((flags & 2) && !tree_registered) {
        if (!SvRegisterTreeView()) return FALSE;
        tree_registered = TRUE;
    }
    if((flags&ICC_DATE_CLASSES)&&!date_registered){if(!SvRegisterDateTime())return FALSE;date_registered=TRUE;}
    if((flags&ICC_UPDOWN_CLASS)&&!updown_registered){if(!SvRegisterUpDown())return FALSE;updown_registered=TRUE;}
    if ((flags & ICC_PROGRESS_CLASS) && !progress_registered) {
        if (!SvRegisterProgress()) return FALSE;
        progress_registered = TRUE;
    }
    if ((flags & ICC_BAR_CLASSES) && !status_registered) {
        if (!SvRegisterStatus()) return FALSE;
        status_registered = TRUE;
    }
    if ((flags & ICC_BAR_CLASSES) && !trackbar_registered) {
        if (!SvRegisterTrackbar()) return FALSE;
        trackbar_registered = TRUE;
    }
    if ((flags & ICC_TAB_CLASSES) && !tab_registered) {
        if (!SvRegisterTab()) return FALSE;
        tab_registered = TRUE;
    }
    if ((flags & ICC_LISTVIEW_CLASSES) && !listview_registered) {
        if (!SvRegisterListView()) return FALSE;
        listview_registered = TRUE;
    }
    if ((flags & ICC_COOL_CLASSES) && !toolbar_registered) {
        if (!SvRegisterToolbar()) return FALSE;
        WNDCLASSEXW wc = {0};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = rebar_proc;
        wc.lpszClassName = L"ReBarWindow32";
        if (!RegisterClassExW(&wc)) return FALSE;
        toolbar_registered = TRUE;
    }
    return TRUE;
}

COMCTL32_API void InitCommonControls(void)
{
    INITCOMMONCONTROLSEX controls = { sizeof(controls), 2 | ICC_PROGRESS_CLASS | ICC_BAR_CLASSES | ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES | ICC_COOL_CLASSES };
    (void)InitCommonControlsEx(&controls);
}

COMCTL32_API HWND CreateStatusWindowW(LONG style, const WCHAR *text,
                                      HWND parent, UINT id)
{
    INITCOMMONCONTROLSEX controls = { sizeof(controls), ICC_BAR_CLASSES };
    if (!parent || !InitCommonControlsEx(&controls)) return NULL;
    return CreateWindowExW(0, STATUSCLASSNAMEW, text ? text : L"",
                           WS_CHILD | WS_VISIBLE | (DWORD)style,
                           0, 0, 0, 0, parent, (HMENU)(UINT_PTR)id, NULL, NULL);
}

#include <SvImageList.h>
static const void *const image_methods[44];
static UINT image_release(SV_IMAGELIST *list);
static SV_IMAGELIST g_image_lists[256];
static void sv_image_list_clear(SV_IMAGELIST *list)
{ volatile unsigned char *p=(volatile unsigned char*)list; for(UINT i=0;i<sizeof(*list);i++)p[i]=0; }
__declspec(dllexport) HANDLE ImageList_Create(int width,int height,UINT flags,int initial,int grow)
{
    if(width<=0||height<=0||initial<0||grow<0)return 0;
    for(UINT i=0;i<256;i++)if(!g_image_lists[i].Magic){
        SV_IMAGELIST *list=&g_image_lists[i];sv_image_list_clear(list);
        list->Methods=image_methods;list->References=1;
        list->Magic=SV_IMAGE_LIST_MAGIC;list->Width=width;list->Height=height;
        list->Background=0xffffffffu;
        list->Flags=flags;list->Capacity=SV_IMAGE_LIST_MAX;return list;
    }
    return 0;
}
__declspec(dllexport) int ImageList_Add(HANDLE handle,HBITMAP image,HBITMAP mask)
{
    (void)mask;SV_IMAGELIST *list=(SV_IMAGELIST*)handle;
    if(!list||list->Magic!=SV_IMAGE_LIST_MAGIC||!image){return -1;}
    BITMAP bm={0};if(!GetObjectW(image,sizeof(bm),&bm)){return -1;}
    int count=bm.bmWidth/list->Width;
    if(count<1||list->Count+count>SV_IMAGE_LIST_MAX){return -1;}
    /* A 32-bit image strip can carry per-pixel alpha. SRCCOPY to a
     * compatible bitmap loses that channel on a display DC. */
    if (!mask && (list->Flags & 0xfe) == 0x20 && bm.bmBits &&
        bm.bmBitsPixel == 32 && bm.bmHeight >= list->Height) {
        DWORD header[10] = {40, (DWORD)list->Width, (DWORD)-list->Height, 0x00200001};
        int first = list->Count;
        for (int i=0; i<count; ++i) {
            void *bits = NULL;
            HBITMAP image_copy = CreateDIBSection(NULL,header,0,&bits,NULL,0);
            if (!image_copy) break;
            DWORD *dst = bits;
            BOOL alpha = FALSE, straight = FALSE;
            for (int y=0; y<list->Height; ++y) {
                const DWORD *row = (const DWORD *)((const BYTE *)bm.bmBits + y*bm.bmWidthBytes);
                for (int x=0; x<list->Width; ++x) {
                    DWORD pixel = row[i*list->Width+x];
                    DWORD a = pixel >> 24;
                    if (a) alpha = TRUE;
                    if (a && ((pixel&255)>a || ((pixel>>8)&255)>a || ((pixel>>16)&255)>a))
                        straight = TRUE;
                    *dst++ = pixel;
                }
            }
            /* GdiAlphaBlend takes premultiplied BGRA. Resource DIBs may
             * instead store unassociated RGB, unlike rendered icon DIBs. */
            if (straight) {
                DWORD *pixels = bits;
                for (int j=0; j<list->Width*list->Height; ++j) {
                    DWORD p = pixels[j], a = p >> 24;
                    DWORD r = (((p>>16)&255)*a+127)/255;
                    DWORD g = (((p>>8)&255)*a+127)/255;
                    DWORD b = ((p&255)*a+127)/255;
                    pixels[j] = (a<<24)|(r<<16)|(g<<8)|b;
                }
            }
            list->HasAlpha[list->Count] = alpha;
            list->Images[list->Count++] = image_copy;
        }
        return list->Count>first ? first : -1;
    }
    HDC src=CreateCompatibleDC(0),dst=CreateCompatibleDC(0);
    if(!src||!dst){if(src)DeleteDC(src);if(dst)DeleteDC(dst);return -1;}
    HGDIOBJ oldsrc=SelectObject(src,image),olddst=0;
    int first=list->Count;
    for(int i=0;i<count;i++){
        HBITMAP copy=CreateCompatibleBitmap(src,list->Width,list->Height);
        if(!copy)break;
        HGDIOBJ old=SelectObject(dst,copy);if(!olddst)olddst=old;
        BitBlt(dst,0,0,list->Width,list->Height,src,i*list->Width,0,SRCCOPY);
        list->HasAlpha[list->Count]=FALSE;
        list->Images[list->Count++]=copy;
    }
    if(oldsrc)SelectObject(src,oldsrc);if(olddst)SelectObject(dst,olddst);
    DeleteDC(src);DeleteDC(dst);return list->Count>first?first:-1;
}
__declspec(dllexport) BOOL ImageList_Destroy(HANDLE handle)
{
    SV_IMAGELIST *list=(SV_IMAGELIST*)handle;
    if(!list||list->Magic!=SV_IMAGE_LIST_MAGIC)return FALSE;
    image_release(list);
    return TRUE;
}

__declspec(dllexport) BOOL ImageList_GetIconSize(HANDLE handle, int *width, int *height)
{
    if (!width || !height) return FALSE;
    for (unsigned i = 0; i < sizeof(g_image_lists) / sizeof(*g_image_lists); ++i) {
        SV_IMAGELIST *list = &g_image_lists[i];
        if (handle != list || list->Magic != SV_IMAGE_LIST_MAGIC) continue;
        *width = list->Width;
        *height = list->Height;
        return TRUE;
    }
    return FALSE;
}

__declspec(dllexport) UINT ImageList_GetFlags(HANDLE handle)
{
    int width,height;
    return ImageList_GetIconSize(handle,&width,&height) ? ((SV_IMAGELIST *)handle)->Flags : 0;
}

__declspec(dllexport) int ImageList_GetImageCount(HANDLE handle)
{
    SV_IMAGELIST *list=(SV_IMAGELIST*)handle;
    return list&&list->Magic==SV_IMAGE_LIST_MAGIC?list->Count:0;
}

__declspec(dllimport) BOOL GdiTransparentBlt(HDC,int,int,int,int,HDC,int,int,int,int,COLORREF);

__declspec(dllexport) BOOL ImageList_SetOverlayImage(HANDLE handle, int index, int overlay)
{
    if (overlay < 1 || overlay > 15) return FALSE;
    for (unsigned i = 0; i < sizeof(g_image_lists) / sizeof(*g_image_lists); ++i) {
        SV_IMAGELIST *list = &g_image_lists[i];
        if (handle != list || list->Magic != SV_IMAGE_LIST_MAGIC) continue;
        if (index < -1 || index >= list->Count) return FALSE;
        list->Overlay[overlay - 1] = index + 1;
        return TRUE;
    }
    return FALSE;
}

__declspec(dllexport) BOOL ImageList_Draw(HANDLE handle,int index,HDC target,
                                           int x,int y,UINT style)
{
    SV_IMAGELIST *list=(SV_IMAGELIST*)handle;
    if(!list||list->Magic!=SV_IMAGE_LIST_MAGIC||index<0||index>=list->Count||!target)
        return FALSE;
    HDC source=CreateCompatibleDC(target);
    if(!source)return FALSE;
    HGDIOBJ previous=SelectObject(source,list->Images[index]);
    BOOL result = list->HasAlpha[index] ?
        GdiAlphaBlend(target,x,y,list->Width,list->Height,source,0,0,
                      list->Width,list->Height,0x01ff0000) :
        BitBlt(target,x,y,list->Width,list->Height,source,0,0,SRCCOPY);
    UINT overlay = (style >> 8) & 15;
    if (result && overlay && list->Overlay[overlay - 1]) {
        int image = list->Overlay[overlay - 1] - 1;
        SelectObject(source, list->Images[image]);
        COLORREF key = list->Background == 0xffffffffu ? GetSysColor(5) : list->Background;
        result = list->HasAlpha[image] ?
            GdiAlphaBlend(target,x,y,list->Width,list->Height,source,0,0,
                          list->Width,list->Height,0x01ff0000) :
            GdiTransparentBlt(target, x, y, list->Width, list->Height,
                                   source, 0, 0, list->Width, list->Height, key);
    }
    if(previous)SelectObject(source,previous);
    DeleteDC(source);
    return result;
}

__declspec(dllexport) LONG LoadIconWithScaleDown(HANDLE instance,
    const WCHAR *resource,int width,int height,HICON *icon)
{
    __declspec(dllimport) HANDLE LoadImageW(HINSTANCE,const WCHAR *,UINT,int,int,UINT);
    if (!icon) return 0x80004003u;
    *icon = NULL;
    if (!resource || width <= 0 || height <= 0) return 0x80070057u;
    *icon = LoadImageW(instance,resource,1,width,height,0);
    return *icon ? 0 : (LONG)0x80070715u;
}

__declspec(dllexport) BOOL ImageList_Remove(HANDLE handle, int index)
{
    SV_IMAGELIST *list = 0;
    for (UINT i = 0; i < 256; ++i)
        if (handle == &g_image_lists[i] && g_image_lists[i].Magic == SV_IMAGE_LIST_MAGIC)
            list = &g_image_lists[i];
    if (!list || index < -1 || index >= list->Count) return FALSE;
    for (int i = 0; i < 15; ++i) {
        if (index == -1 || list->Overlay[i] == index + 1) list->Overlay[i] = 0;
        else if (list->Overlay[i] > index + 1) --list->Overlay[i];
    }
    if (index == -1) {
        while (list->Count) {
            DeleteObject(list->Images[--list->Count]);
            list->Images[list->Count] = 0;
        }
    } else {
        DeleteObject(list->Images[index]);
        for (int i = index + 1; i < list->Count; ++i) {
            list->Images[i - 1] = list->Images[i];
            list->HasAlpha[i - 1] = list->HasAlpha[i];
        }
        list->Images[--list->Count] = 0;
    }
    return TRUE;
}

__declspec(dllexport) BOOL ImageList_SetIconSize(HANDLE handle, int width, int height)
{
    if (width <= 0 || height <= 0 || !ImageList_Remove(handle, -1)) return FALSE;
    SV_IMAGELIST *list = handle;
    list->Width = width; list->Height = height;
    return TRUE;
}

typedef LRESULT (*SV_SUBCLASSPROC)(HWND, UINT, WPARAM, LPARAM,
                                   UINT_PTR, ULONG_PTR);
__declspec(dllimport) LONG_PTR SetWindowLongPtrW(HWND, int, LONG_PTR);
typedef struct {
    HWND Window;
    WNDPROC Original;
    UINT Count;
    struct { SV_SUBCLASSPROC Proc; UINT_PTR Id; ULONG_PTR Ref; } Items[8];
} SV_SUBCLASS_WINDOW;
static SV_SUBCLASS_WINDOW g_subclass_windows[128];
/* Each synchronous call keeps its own continuation, including nested sends. */
static struct { SV_SUBCLASS_WINDOW *Window; int Index; } g_subclass_calls[32];
static UINT g_subclass_depth;
static LRESULT sv_subclass_call(SV_SUBCLASS_WINDOW *w, int index,
                                UINT message, WPARAM wp, LPARAM lp)
{
    if (index < 0)
        return w->Original ? w->Original(w->Window,message,wp,lp) :
                            DefWindowProcW(w->Window,message,wp,lp);
    if (g_subclass_depth >= 32) return 0;
    UINT depth=g_subclass_depth++;
    g_subclass_calls[depth].Window=w;
    g_subclass_calls[depth].Index=index;
    LRESULT result=w->Items[index].Proc(w->Window,message,wp,lp,
                        w->Items[index].Id,w->Items[index].Ref);
    g_subclass_depth=depth;
    return result;
}
static LRESULT sv_subclass_dispatch(HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
{
    for (UINT i=0;i<128;i++) {
        SV_SUBCLASS_WINDOW *w=&g_subclass_windows[i];
        if (w->Window != hwnd) continue;
        LRESULT result=sv_subclass_call(w,(int)w->Count-1,message,wp,lp);
        if (message==0x82 || (!w->Count && !g_subclass_depth))
            *w=(SV_SUBCLASS_WINDOW){0};
        return result;
    }
    return DefWindowProcW(hwnd,message,wp,lp);
}
__declspec(dllexport) BOOL SetWindowSubclass(HWND hwnd,
        SV_SUBCLASSPROC callback, UINT_PTR id, ULONG_PTR reference)
{
    if (!hwnd || !callback) return FALSE;
    SV_SUBCLASS_WINDOW *w=0;
    for (UINT i=0;i<128;i++)
        if (g_subclass_windows[i].Window==hwnd) {w=&g_subclass_windows[i];break;}
    if (!w) {
        for (UINT i=0;i<128;i++) if (!g_subclass_windows[i].Window) {
            w=&g_subclass_windows[i];w->Window=hwnd;
            w->Original=(WNDPROC)SetWindowLongPtrW(hwnd,-4,(LONG_PTR)sv_subclass_dispatch);
            break;
        }
    }
    if (!w) return FALSE;
    for (UINT i=0;i<w->Count;i++) if (w->Items[i].Proc==callback && w->Items[i].Id==id) {
        w->Items[i].Ref=reference;return TRUE;
    }
    if(w->Count==8)return FALSE;
    UINT i=w->Count++; w->Items[i].Proc=callback;
    w->Items[i].Id=id;w->Items[i].Ref=reference;return TRUE;
}
__declspec(dllexport) BOOL GetWindowSubclass(HWND hwnd, SV_SUBCLASSPROC callback,
                                           UINT_PTR id, ULONG_PTR *ref)
{
    for (UINT i = 0; i < 128; ++i) {
        SV_SUBCLASS_WINDOW *w = &g_subclass_windows[i];
        if (w->Window != hwnd) continue;
        for (UINT j = 0; j < w->Count; ++j) {
            if (w->Items[j].Proc != callback || w->Items[j].Id != id) continue;
            if (ref) *ref = w->Items[j].Ref;
            return TRUE;
        }
    }
    return FALSE;
}

__declspec(dllexport) BOOL RemoveWindowSubclass(HWND hwnd, SV_SUBCLASSPROC callback,
                                              UINT_PTR id)
{
    for (UINT i = 0; i < 128; ++i) {
        SV_SUBCLASS_WINDOW *w = &g_subclass_windows[i];
        if (w->Window != hwnd) continue;
        for (UINT j = 0; j < w->Count; ++j) {
            if (w->Items[j].Proc != callback || w->Items[j].Id != id) continue;
            for (UINT k = j + 1; k < w->Count; ++k) w->Items[k - 1] = w->Items[k];
            --w->Count;
            for (UINT k = 0; k < g_subclass_depth; ++k)
                if (g_subclass_calls[k].Window == w && g_subclass_calls[k].Index > (int)j)
                    --g_subclass_calls[k].Index;
            if (!w->Count && (WNDPROC)GetWindowLongPtrW(hwnd,-4) == sv_subclass_dispatch) {
                SetWindowLongPtrW(hwnd, -4, (LONG_PTR)w->Original);
                if (!g_subclass_depth) *w = (SV_SUBCLASS_WINDOW){0};
            }
            return TRUE;
        }
    }
    return FALSE;
}

__declspec(dllexport) LRESULT DefSubclassProc(HWND hwnd, UINT message,
                                               WPARAM wp, LPARAM lp)
{
    if (g_subclass_depth) {
        UINT depth=g_subclass_depth-1;
        SV_SUBCLASS_WINDOW *w=g_subclass_calls[depth].Window;
        if(w->Window==hwnd) return sv_subclass_call(w,g_subclass_calls[depth].Index-1,message,wp,lp);
    }
    return DefWindowProcW(hwnd,message,wp,lp);
}

/* Property sheets are not implemented yet. Export the entry points so the
 * calculator can bind its optional options/about pages and handle failure. */
__declspec(dllexport) HANDLE CreatePropertySheetPageW(const void *page)
{ (void)page; return NULL; }
__declspec(dllexport) int PropertySheetW(const void *header)
{ (void)header; return -1; }

LONG LoadIconMetric(HINSTANCE instance, const WCHAR *resource, int metric, HICON *icon)
{
    if (!icon) return 0x80004003u;
    *icon = NULL;
    if (metric != 0 && metric != 1) return 0x80070057u;
    return LoadIconWithScaleDown(instance,resource,
        GetSystemMetrics(metric ? SM_CXICON : SM_CXSMICON),
        GetSystemMetrics(metric ? SM_CYICON : SM_CYSMICON),icon);
}

/* The Windows 7 calculator uses ordinal 392 with flags zero to copy a
 * resource bitmap, then deletes the original before sending STM_SETIMAGE. */
HBITMAP SvOrdinal392(HBITMAP bitmap, UINT flags)
{
    BITMAP info;
    if (flags || GetObjectW(bitmap, sizeof(info), &info) != sizeof(info))
        return NULL;
    HDC src = CreateCompatibleDC(NULL);
    HDC dst = CreateCompatibleDC(NULL);
    HBITMAP copy = src && dst ?
        CreateCompatibleBitmap(src, info.bmWidth, info.bmHeight) : NULL;
    BOOL copied = FALSE;
    if (copy) {
        SelectObject(src, bitmap);
        SelectObject(dst, copy);
        copied = BitBlt(dst, 0, 0, info.bmWidth, info.bmHeight,
                        src, 0, 0, SRCCOPY);
    }
    if (dst) DeleteDC(dst);
    if (src) DeleteDC(src);
    if (!copied && copy) DeleteObject(copy);
    return copied ? copy : NULL;
}


__declspec(dllexport) COLORREF ImageList_SetBkColor(HANDLE handle, COLORREF color)
{
    SV_IMAGELIST *list = 0;
    for (UINT i = 0; i < 256; i++)
        if (handle == &g_image_lists[i] && g_image_lists[i].Magic == SV_IMAGE_LIST_MAGIC)
            list = &g_image_lists[i];
    if (!list) return (COLORREF)-1;
    COLORREF previous = list->Background;
    list->Background = color;
    return previous;
}

__declspec(dllimport) BOOL SvUserIconHasAlpha(HICON);
__declspec(dllimport) HBITMAP SvUserIconToBitmap(HICON, int, int, COLORREF);
__declspec(dllexport) int ImageList_ReplaceIcon(HANDLE handle, int index, HICON icon)
{
    SV_IMAGELIST *list = 0;
    for (UINT i = 0; i < 256; ++i)
        if (handle == &g_image_lists[i] && g_image_lists[i].Magic == SV_IMAGE_LIST_MAGIC)
            list = &g_image_lists[i];
    if (!list || !icon || index < -1 || index >= list->Count ||
        (index == -1 && list->Count == SV_IMAGE_LIST_MAX)) return -1;
    COLORREF background = list->Background == 0xffffffffu ? GetSysColor(5) : list->Background;
    BOOL alpha = SvUserIconHasAlpha(icon);
    HBITMAP bitmap = SvUserIconToBitmap(icon, list->Width, list->Height,
                                        alpha ? 0xffffffffu : background);
    if (!bitmap) return -1;
    if (index == -1) index = list->Count++;
    else DeleteObject(list->Images[index]);
    list->HasAlpha[index] = alpha;
    list->Images[index] = bitmap;
    return index;
}

/* LoadImageW returns a top-down 32-bit DIB for bitmap resources. Split it
 * into independently owned images and convert a colour key to alpha. */
__declspec(dllimport) HANDLE LoadImageW(HINSTANCE,const WCHAR *,UINT,int,int,UINT);
__declspec(dllimport) BOOL DestroyIcon(HICON);

__declspec(dllexport) HANDLE ImageList_LoadImageW(HINSTANCE module, const WCHAR *resource,
    int width, int grow, COLORREF mask, UINT type, UINT flags)
{
    if (!resource || width < 0 || grow < 0 || type > 2) return NULL;
    /* Keep the resource alpha until we have separated the strip. */
    HANDLE source = LoadImageW(module, resource, type, 0, 0, type ? flags : flags | 0x2000);
    if (!source) return NULL;
    SV_IMAGELIST *list = NULL;
    if (type) {
        int cx = GetSystemMetrics(SM_CXICON), cy = GetSystemMetrics(SM_CYICON);
        list = ImageList_Create(cx, cy, 0x21, 1, grow);
        if (list && ImageList_ReplaceIcon(list, -1, source) < 0) {
            ImageList_Destroy(list);
            list = NULL;
        }
        if (!(flags & 0x8000)) DestroyIcon(source);
        return list;
    }
    BITMAP bm;
    if (GetObjectW(source, sizeof(bm), &bm) != sizeof(bm) ||
        !bm.bmBits || bm.bmBitsPixel != 32 || bm.bmHeight <= 0) goto done;
    if (!width) width = (flags & 0x40) ? GetSystemMetrics(SM_CXICON) : bm.bmHeight;
    if (width <= 0 || width > bm.bmWidth) goto done;
    int count = bm.bmWidth / width;
    if (count > SV_IMAGE_LIST_MAX) goto done;
    BOOL keyed = mask != 0xffffffffu;
    DWORD key = mask == 0xff000000u ? (*(const DWORD *)bm.bmBits & 0xffffffu) :
        ((mask & 255) << 16) | (mask & 0xff00) | ((mask >> 16) & 255);
    list = ImageList_Create(width, bm.bmHeight, 0x20 | keyed, count, grow);
    if (!list) goto done;
    if (ImageList_Add(list,source,NULL) != 0 || list->Count != count) {
        ImageList_Destroy(list);
        list = NULL;
        goto done;
    }
    if (keyed) {
        for (int i=0; i<count; ++i) {
            BITMAP part;
            if (GetObjectW(list->Images[i],sizeof(part),&part) != sizeof(part) || !part.bmBits)
                continue;
            DWORD *pixels = part.bmBits;
            for (int j=0; j<width*bm.bmHeight; ++j) {
                int y = j/width;
                const DWORD *row = (const DWORD *)((const BYTE *)bm.bmBits + y*bm.bmWidthBytes);
                if ((row[i*width+j%width]&0xffffffu)==key) pixels[j]=0;
                else if (!list->HasAlpha[i]) pixels[j]|=0xff000000u;
            }
            list->HasAlpha[i]=TRUE;
        }
    }
done:
    DeleteObject(source);
    return list;
}

#include "ImageListCom.inc"
