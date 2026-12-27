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

static LONG image_unsupported(HANDLE list,...)
{ (void)list; return 0x80004001u; }

static const void *const image_methods[44] = {
    ImageList_QueryInterface, image_addref, image_release, image_add,
    image_replace_icon, image_overlay, image_unsupported, image_unsupported,
    image_unsupported, image_remove, image_unsupported, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_get_rect,
    image_get_size, image_set_size, image_get_count, image_unsupported,
    image_set_color, image_get_color, image_unsupported, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_unsupported,
    image_resize, image_unsupported, image_unsupported, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_unsupported,
    image_unsupported, image_unsupported, image_unsupported, image_unsupported
};
