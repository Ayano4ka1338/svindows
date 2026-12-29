/* The HIMAGELIST itself is the COM identity. List-view controls can use
 * the handle directly even when the owner obtained it through COM. */
static UINT image_addref(SV_IMAGELIST *list)
{
    return __atomic_add_fetch(&list->References, 1, __ATOMIC_RELAXED);
}

static UINT image_release(SV_IMAGELIST *list)
{
    UINT refs = __atomic_sub_fetch(&list->References, 1, __ATOMIC_ACQ_REL);
    if (!refs) {
        ImageList_Remove(list, -1);
        sv_image_list_clear(list);
    }
    return refs;
}

__declspec(dllexport) LONG ImageList_QueryInterface(HANDLE handle, const void *iid, void **out)
{
    static const BYTE interfaces[][16] = {
        {0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46},
        {0x26,0x59,0xeb,0x46,0x2e,0x58,0x17,0x40,0x9f,0xdf,0xe8,0x99,0x8d,0xaa,0x09,0x50},
        {0x83,0x9d,0x2b,0x19,0xfc,0x50,0x7b,0x45,0x90,0xa0,0x2b,0x82,0xa8,0xb5,0xda,0xe1}
    };
    if (!out) return 0x80004003u;
    *out = NULL;
    int w,h;
    if (!iid || !ImageList_GetIconSize(handle,&w,&h)) return 0x80070057u;
    for (unsigned i=0; i<3; ++i) {
        unsigned n=0;
        while (n<16 && ((const BYTE *)iid)[n]==interfaces[i][n]) ++n;
        if (n==16) {
            image_addref(handle);
            *out=handle;
            return 0;
        }
    }
    return 0x80004002u;
}

static LONG image_add(HANDLE list,HBITMAP image,HBITMAP mask,int *index)
{
    if (!index) return 0x80004003u;
    *index=ImageList_Add(list,image,mask);
    return *index<0 ? 0x80004005u : 0;
}

static LONG image_replace_icon(HANDLE list,int i,HICON icon,int *index)
{
    if (!index) return 0x80004003u;
    *index=ImageList_ReplaceIcon(list,i,icon);
    return *index<0 ? 0x80004005u : 0;
}

static LONG image_overlay(HANDLE list,int index,int overlay)
{ return ImageList_SetOverlayImage(list,index,overlay) ? 0 : 0x80070057u; }

static LONG image_remove(HANDLE list,int index)
{ return ImageList_Remove(list,index) ? 0 : 0x80070057u; }

static LONG image_get_size(HANDLE list,int *width,int *height)
{ return ImageList_GetIconSize(list,width,height) ? 0 : 0x80070057u; }

static LONG image_set_size(HANDLE list,int width,int height)
{ return ImageList_SetIconSize(list,width,height) ? 0 : 0x80070057u; }

static LONG image_get_count(SV_IMAGELIST *list,int *count)
{
    if (!count) return 0x80004003u;
    *count=list->Count;
    return 0;
}

static LONG image_get_rect(SV_IMAGELIST *list,int index,RECT *r)
{
    if (!r || index<0 || index>=list->Count) return 0x80070057u;
    *r=(RECT){0,0,list->Width,list->Height};
    return 0;
}

static LONG image_set_color(SV_IMAGELIST *list,COLORREF color,COLORREF *previous)
{
    COLORREF old=ImageList_SetBkColor(list,color);
    if (previous) *previous=old;
    return 0;
}

static LONG image_get_color(SV_IMAGELIST *list,COLORREF *out)
{
    if (!out) return 0x80004003u;
    *out=list->Background;
    return 0;
}

static LONG image_resize(SV_IMAGELIST *list,int width,int height)
{
    if (width<=0 || height<=0) return 0x80070057u;
    if (width==list->Width && height==list->Height) return 0;
    if (!list->Count) return image_set_size(list,width,height);
    HBITMAP scaled[SV_IMAGE_LIST_MAX];
    HDC src=CreateCompatibleDC(NULL), dst=CreateCompatibleDC(NULL);
    int i=0; BOOL failed=FALSE;
    if (src && dst) {
        for (; i<list->Count; ++i) {
            scaled[i]=CreateCompatibleBitmap(src,width,height);
            if (!scaled[i]) break;
            SelectObject(src,list->Images[i]);
            SelectObject(dst,scaled[i]);
            if (!StretchBlt(dst,0,0,width,height,src,0,0,list->Width,list->Height,SRCCOPY)) { failed=TRUE; ++i; break; }
        }
    }
    if (src) DeleteDC(src);
    if (dst) DeleteDC(dst);
    if (failed || i!=list->Count) {
        for (int j=0; j<i; ++j) if (scaled[j]) DeleteObject(scaled[j]);
        return 0x80004005u;
    }
    for (i=0; i<list->Count; ++i) {
        DeleteObject(list->Images[i]);
        list->Images[i]=scaled[i];
    }
    list->Width=width;
    list->Height=height;
    return 0;
}

__declspec(dllimport) HANDLE CopyImage(HANDLE,UINT,int,int,UINT);

/* S_FALSE indicates a borrowed icon. Only a new copy belongs to the caller. */
LONG CreateSmallerIcon(HICON icon, int width, int height, HICON *out)
{
    if (!out) return 0x80004003u;
    *out = NULL;
    if (!icon || width <= 0 || height <= 0) return 0x80070057u;
    *out = CopyImage(icon, 1, width, height, 4 /* LR_COPYRETURNORG */);
    if (*out == icon) return 1;
    return *out ? 0 : (LONG)0x80004005u;
}

typedef struct {
    DWORD size;
    HANDLE list;
    int index;
    HDC dc;
    int x,y,cx,cy,src_x,src_y;
    COLORREF background, foreground;
    UINT style;
    DWORD rop, state, frame;
    COLORREF effect;
} SV_IMAGE_DRAW;

static LONG image_draw(SV_IMAGELIST *list, const SV_IMAGE_DRAW *p)
{
    if (!p || p->size < __builtin_offsetof(SV_IMAGE_DRAW,state) ||
        !list || list->Magic != SV_IMAGE_LIST_MAGIC || !p->dc ||
        p->index < 0 || p->index >= list->Count) return 0x80070057u;
    if (!p->src_x && !p->src_y && (!p->cx || p->cx == list->Width) &&
        (!p->cy || p->cy == list->Height) && !(p->style & 0x40))
        return ImageList_Draw(list,p->index,p->dc,p->x,p->y,p->style) ? 0 : 0x80004005u;
    HDC source=CreateCompatibleDC(p->dc);
    if (!source) return 0x8007000eu;
    HGDIOBJ old=SelectObject(source,list->Images[p->index]);
    int w=p->cx ? p->cx : list->Width, h=p->cy ? p->cy : list->Height;
    BOOL scale=(p->style & 0x2000) != 0;
    BOOL ok=StretchBlt(p->dc,p->x,p->y,w,h,source,p->src_x,p->src_y,
                       scale ? list->Width : w,scale ? list->Height : h,
                       p->style & 0x40 ? p->rop : SRCCOPY);
    if (old) SelectObject(source,old);
    DeleteDC(source);
    return ok ? 0 : 0x80004005u;
}

BOOL ImageList_DrawIndirect(const SV_IMAGE_DRAW *p)
{
    return p && p->size >= __builtin_offsetof(SV_IMAGE_DRAW,state) &&
           image_draw(p->list,p)==0;
}

typedef struct {
    BOOL icon;
    DWORD x,y;
    HBITMAP mask,color;
} SV_IMAGE_ICON_INFO;
__declspec(dllimport) HICON CreateIconIndirect(const SV_IMAGE_ICON_INFO *);

HICON ImageList_GetIcon(HANDLE list, int index, UINT style)
{
    int w,h;
    if (!ImageList_GetIconSize(list,&w,&h) || index<0 ||
        index>=((SV_IMAGELIST *)list)->Count) return NULL;
    HDC dc=CreateCompatibleDC(NULL);
    if (!dc) return NULL;
    SV_IMAGE_ICON_INFO info={TRUE,0,0,CreateBitmap(w,h,1,1,NULL),
                              CreateCompatibleBitmap(dc,w,h)};
    HICON result=NULL;
    if (info.mask && info.color) {
        HGDIOBJ old=SelectObject(dc,info.mask);
        PatBlt(dc,0,0,w,h,BLACKNESS);
        SelectObject(dc,info.color);
        if (ImageList_Draw(list,index,dc,0,0,style))
            result=CreateIconIndirect(&info);
        if (old) SelectObject(dc,old);
    }
    DeleteDC(dc);
    if (info.mask) DeleteObject(info.mask);
    if (info.color) DeleteObject(info.color);
    return result;
}

static LONG image_get_icon(HANDLE list,int index,UINT style,HICON *out)
{
    if (!out) return 0x80004003u;
    *out=ImageList_GetIcon(list,index,style);
    return *out ? 0 : (LONG)0x80004005u;
}

/* Images are materialized at insertion. A cache-only probe must succeed
 * for a resident bitmap, without scheduling another extraction. */
static LONG image_force_present(SV_IMAGELIST *list, int index, DWORD flags)
{
    (void)flags;
    if (!list || list->Magic != SV_IMAGE_LIST_MAGIC || index < 0 || index >= list->Count)
        return 0x80070057u;
    return list->Images[index] ? 0 : (LONG)0x80004005u;
}

static LONG image_unsupported(HANDLE list,...)
{ (void)list; return 0x80004001u; }

static const void *const image_methods[44] = {
    ImageList_QueryInterface, image_addref, image_release, image_add,
    image_replace_icon, image_overlay, image_unsupported, image_unsupported,
    image_draw, image_remove, image_get_icon, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_get_rect,
    image_get_size, image_set_size, image_get_count, image_unsupported,
    image_set_color, image_get_color, image_unsupported, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_unsupported,
    image_resize, image_unsupported, image_unsupported, image_unsupported,
    image_unsupported, image_force_present, image_unsupported, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_unsupported
};
