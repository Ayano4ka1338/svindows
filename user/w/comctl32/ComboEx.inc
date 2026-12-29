/* ComboBoxEx owns a combo box and, for editable styles, an edit control.
 * The combo owns item text and selection. Its item data points at the
 * extended attributes, never at the caller's COMBOBOXEXITEMW buffer. */
typedef struct {
    UINT mask;
    INT_PTR index;
    WCHAR *text;
    int capacity, image, selected, overlay, indent;
    LPARAM data;
} SV_COMBO_ITEM;
_Static_assert(sizeof(SV_COMBO_ITEM)==56, "COMBOBOXEXITEMW x64");

typedef struct {
    HWND combo, edit;
    HANDLE images;
    DWORD extended;
    BOOL changed, syncing;
    SV_COMBO_ITEM edit_item;
} SV_COMBO_EX;

static SV_COMBO_ITEM *comboex_item(HWND combo, INT_PTR index)
{
    LRESULT value = SendMessageW(combo,0x150,index,0); /* CB_GETITEMDATA */
    return value == -1 ? NULL : (SV_COMBO_ITEM *)value;
}

static void comboex_clear(HWND combo)
{
    int count = (int)SendMessageW(combo,0x146,0,0);
    for (int i=0; i<count; ++i) {
        SV_COMBO_ITEM *item = comboex_item(combo,i);
        SendMessageW(combo,0x151,i,0);
        SvComctlFree(item);
    }
    SendMessageW(combo,0x14b,0,0);
}

static void comboex_sync(SV_COMBO_EX *s)
{
    if (!s->edit) return;
    int n = (int)SendMessageW(s->combo,WM_GETTEXTLENGTH,0,0);
    if (n<0 || n>32767) return;
    WCHAR *text = SvComctlAlloc((n+1)*sizeof(WCHAR));
    if (!text) return;
    GetWindowTextW(s->combo,text,n+1);
    s->syncing = TRUE;
    SetWindowTextW(s->edit,text);
    s->syncing = s->changed = FALSE;
    SvComctlFree(text);
}

static LRESULT comboex_update(SV_COMBO_EX *s, SV_COMBO_ITEM *in, BOOL insert)
{
    if (!in) return insert ? -1 : FALSE;
    HWND combo = s->combo;
    INT_PTR index = in->index;
    if (insert && (index < -1 || index > SendMessageW(combo,0x146,0,0))) return -1;
    BOOL editing = !insert && index==-1 && s->edit;
    SV_COMBO_ITEM *item = insert ? SvComctlAlloc(sizeof(*item)) :
                          editing ? &s->edit_item : comboex_item(combo,index);
    if (!item) return insert ? -1 : FALSE;
    if (insert || (in->mask&1)) {
        const WCHAR *text = (in->mask&1) && (UINT_PTR)in->text>0xffff &&
                            (INT_PTR)in->text!=-1 ? in->text : L"";
        if (editing) {
            s->syncing=TRUE;
            SetWindowTextW(s->edit,text);
            s->syncing=s->changed=FALSE;
        } else {
            int old = (int)SendMessageW(combo,0x147,0,0);
            LRESULT added = SendMessageW(combo,0x14a,index,(LPARAM)text);
            if (added<0) {
                if (insert) SvComctlFree(item);
                return insert ? -1 : FALSE;
            }
            if (!insert) SendMessageW(combo,0x144,index+1,0);
            index = added;
            SendMessageW(combo,0x151,index,(LPARAM)item);
            if (!insert && old==index) {
                SendMessageW(combo,0x14e,index,0);
                comboex_sync(s);
            }
        }
    }
    if (in->mask&2) item->image=in->image;
    if (in->mask&4) item->selected=in->selected;
    if (in->mask&8) item->overlay=in->overlay;
    if (in->mask&16) item->indent=in->indent;
    if (in->mask&32) item->data=in->data;
    return insert ? index : TRUE;
}

static BOOL comboex_get(SV_COMBO_EX *s, SV_COMBO_ITEM *out)
{
    if (!out) return FALSE;
    BOOL editing = out->index==-1 && s->edit;
    SV_COMBO_ITEM *item = editing ? &s->edit_item : comboex_item(s->combo,out->index);
    if (!item) return FALSE;
    if (editing && (out->mask&1) && out->text && out->capacity>0)
        GetWindowTextW(s->edit,out->text,out->capacity);
    else if ((out->mask&1) && out->text && out->capacity>0) {
        int n=(int)SendMessageW(s->combo,0x149,out->index,0);
        if (n<0 || n>32767) return FALSE;
        WCHAR *text=SvComctlAlloc((n+1)*sizeof(WCHAR));
        if (!text) return FALSE;
        SendMessageW(s->combo,0x148,out->index,(LPARAM)text);
        if (n>=out->capacity) n=out->capacity-1;
        for (int i=0;i<n;++i) out->text[i]=text[i];
        out->text[n]=0;
        SvComctlFree(text);
    }
    if (out->mask&2) out->image=item->image;
    if (out->mask&4) out->selected=item->selected;
    if (out->mask&8) out->overlay=item->overlay;
    if (out->mask&16) out->indent=item->indent;
    if (out->mask&32) out->data=item->data;
    return TRUE;
}

static LRESULT comboex_proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp)
{
    if (msg==WM_NCCREATE) {
        SV_COMBO_EX *s=SvComctlAlloc(sizeof(*s));
        if (!s) return FALSE;
        SetWindowLongPtrW(hwnd,-21,(LONG_PTR)s);
        return TRUE;
    }
    SV_COMBO_EX *s=(SV_COMBO_EX *)GetWindowLongPtrW(hwnd,-21);
    if (!s) return DefWindowProcW(hwnd,msg,wp,lp);
    HWND combo=s->combo, field=s->edit?s->edit:combo;
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTW *cs=(CREATESTRUCTW *)lp;
        RECT r;
        GetClientRect(hwnd,&r);
        s->combo=CreateWindowExW(0,L"COMBOBOX",NULL,WS_CHILD|WS_VISIBLE|3,
                                0,0,r.right,r.bottom,hwnd,cs->hMenu,cs->hInstance,NULL);
        if (!s->combo) return -1;
        if ((cs->style&3)!=3) {
            s->edit=CreateWindowExW(0,L"EDIT",cs->lpszName,WS_CHILD|WS_VISIBLE|0x80,
                      3,2,r.right>23?r.right-23:0,r.bottom>4?r.bottom-4:0,
                      s->combo,(HMENU)1001,cs->hInstance,NULL);
            if (!s->edit) return -1;
        }
        return 0;
    }
    case WM_SIZE: {
        int w=LOWORD(lp), h=HIWORD(lp);
        if (combo) SetWindowPos(combo,NULL,0,0,w,h,SWP_NOZORDER|SWP_NOACTIVATE);
        if (s->edit) {
            RECT r;
            GetClientRect(combo,&r);
            SetWindowPos(s->edit,NULL,3,2,w>23?w-23:0,r.bottom>4?r.bottom-4:0,SWP_NOZORDER|SWP_NOACTIVATE);
        }
        return 0;
    }
    case WM_SETFOCUS: if (field) SetFocus(field); return 0;
    case WM_SETFONT:
        if (s->edit) SendMessageW(s->edit,msg,wp,lp);
        return SendMessageW(combo,msg,wp,lp);
    case WM_GETFONT: case WM_GETTEXT: case WM_GETTEXTLENGTH: case WM_SETTEXT:
        return field ? SendMessageW(field,msg,wp,lp) : 0;
    case WM_COMMAND:
        if ((HWND)lp==combo || (HWND)lp==s->edit) {
            UINT code=HIWORD(wp);
            if ((HWND)lp==s->edit) {
                if (s->syncing || code!=0x300) return 0;
                s->changed=TRUE;
                code=5; /* CBN_EDITCHANGE */
            } else if (code==1) comboex_sync(s);
            return SendMessageW(GetParent(hwnd),WM_COMMAND,
                MAKELONG((WORD)GetWindowLongPtrW(hwnd,-12),code),(LPARAM)hwnd);
        }
        break;
    case 0x402: { HANDLE old=s->images; s->images=(HANDLE)lp; return (LRESULT)old; }
    case 0x403: return (LRESULT)s->images;
    case 0x406: return (LRESULT)combo;
    case 0x407: return (LRESULT)s->edit;
    case 0x408: case 0x40e: {
        DWORD old=s->extended, mask=msg==0x408 || !wp ? ~0u : (DWORD)wp;
        s->extended=(old&~mask)|((DWORD)lp&mask);
        return old;
    }
    case 0x409: return s->extended;
    case 0x40a: return s->changed;
    case 0x40b: case 0x40c: return comboex_update(s,(SV_COMBO_ITEM *)lp,msg==0x40b);
    case 0x40d: return comboex_get(s,(SV_COMBO_ITEM *)lp);
    case 0x14e: case 0x14d: {
        LRESULT result=SendMessageW(combo,msg,wp,lp);
        comboex_sync(s);
        return result;
    }
    case 0x150: case 0x151: {
        SV_COMBO_ITEM *item=comboex_item(combo,wp);
        if (!item) return -1;
        if (msg==0x150) return item->data;
        item->data=lp;
        return 0;
    }
    case 0x144: {
        SV_COMBO_ITEM *item=comboex_item(combo,wp);
        LRESULT result=SendMessageW(combo,msg,wp,lp);
        if (result>=0) SvComctlFree(item);
        return result;
    }
    case 0x14b: comboex_clear(combo); comboex_sync(s); return 0;
    case WM_DESTROY: if (combo) comboex_clear(combo); return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd,-21,0);
        SvComctlFree(s);
        break;
    default:
        if (msg>=0x140 && msg<=0x164 && combo) return SendMessageW(combo,msg,wp,lp);
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
