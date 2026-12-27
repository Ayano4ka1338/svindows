/* Exercise the actual USER menu implementation without a guest boot.
 * Build with clang, function sections and --gc-sections; unreferenced native
 * UI/loader entry points are discarded, leaving the menu model/parser. */
#include <stdio.h>
#include <stdlib.h>
#include "../../user/w/user32/User32.c"

HANDLE GetProcessHeap(void) { return (HANDLE)1; }
BOOL HeapFree(HANDLE heap, DWORD flags, void *memory)
{
    (void)heap;
    (void)flags;
    free(memory);
    return TRUE;
}

UINT64 NtUserGetSystemMetrics(int index)
{
    return index == SM_CXSCREEN ? 1024 : 768;
}

void SetLastError(DWORD error) { (void)error; }

#define CHECK(x) do { if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);exit(1);} } while(0)
int main(void)
{
    HMENU root=CreateMenu(),sub=CreatePopupMenu();
    CHECK(root&&sub&&!sv_menu((HMENU)1));
    CHECK(AppendMenuW(sub,0,100,L"&One"));
    CHECK(AppendMenuW(sub,0,101,L"&Two"));
    CHECK(AppendMenuW(root,MF_POP,(UINT_PTR)sub,L"&View"));
    CHECK(GetSubMenu(root,0)==sub&&GetMenuItemCount(root)==1);
    SV_MENU_PROPERTIES props = {sizeof(props), 0x8000001f, 0x4000000, 217,
                                (HBRUSH)3, 73, 0x1234567887654321ull};
    CHECK(SetMenuInfo(root, &props));
    SV_MENU_PROPERTIES child = {sizeof(child), 0x1f};
    CHECK(GetMenuInfo(sub, &child) && child.background == props.background &&
          child.style == props.style && child.max_height == 217 &&
          child.help == 73 && child.data == props.data);
    child.mask = 4;
    child.help = 99;
    CHECK(SetMenuInfo(sub, &child));
    CHECK(GetMenuInfo(root, &child) && child.help == 73);
    child.size = 0;
    CHECK(!SetMenuInfo(root, &child) && !GetMenuInfo(sub, &child));
    CHECK(GetMenuState(root,100,0)==0);
    CHECK(CheckMenuRadioItem(root,100,101,101,0));
    CHECK(!(GetMenuState(root,100,0)&8));CHECK(GetMenuState(root,101,0)&8);
    CHECK(EnableMenuItem(root,100,3)==0);CHECK((GetMenuState(root,100,0)&3)==3);
    CHECK(EnableMenuItem(root,100,0)==3);
    SV_MENU_INFO info={0};info.cbSize=sizeof(info);info.fMask=0x42;info.wID=102;info.dwTypeData=L"Inserted";
    CHECK(InsertMenuItemW(sub,1,TRUE,&info));CHECK(GetMenuItemID(sub,1)==102);
    info.fMask=4;info.hSubMenu=(HMENU)1;
    CHECK(!InsertMenuItemW(sub,0,TRUE,&info));CHECK(GetMenuItemCount(sub)==3);
    CHECK(!AppendMenuW(sub,MF_POP,1,L"bad"));CHECK(GetMenuItemCount(sub)==3);
    CHECK(RemoveMenu(root,102,0));CHECK(GetMenuItemCount(sub)==2);
    CHECK(RemoveMenu(root,0,MF_BY_POS));CHECK(GetMenuItemCount(root)==0);
    CHECK(GetMenuItemCount(sub)==2);CHECK(DestroyMenu(sub));CHECK(GetMenuItemCount(sub)==-1);
    CHECK(DestroyMenu(root));CHECK(!DestroyMenu(root));
    /* Popup has no command WORD; its children terminate at their own END. */
    static const WORD resource[]={0x10,'V',0,0,200,'A',0,0,0,0,0x80,201,'B',0,0x80,300,'E',0};
    root=CreateMenu();const unsigned char *cursor=(const unsigned char*)resource;
    CHECK(sv_menu_parse(root,&cursor,(const unsigned char*)(resource+sizeof(resource)/2),0));
    CHECK(GetMenuItemCount(root)==2);sub=GetSubMenu(root,0);CHECK(sub);
    CHECK(GetMenuItemCount(sub)==3);CHECK(GetMenuState(sub,1,MF_BY_POS)&MF_SEPARATOR_);
    CHECK(GetMenuItemID(root,1)==300);
    CHECK(DestroyMenu(root));CHECK(GetMenuItemCount(sub)==-1);
    root=CreateMenu();cursor=(const unsigned char*)resource;
    CHECK(!sv_menu_parse(root,&cursor,(const unsigned char*)resource+3,0));CHECK(DestroyMenu(root));
    /* Extended menu with one popup, a help ID, and a checked command. */
    static const DWORD extended[] = {
        0, 0, 99, 0x00560081, 0, 123,
        0, 8, 401, 0x00410080, 0
    };
    root = CreateMenu();
    cursor = (const unsigned char *)extended;
    CHECK(sv_menu_parse_ex(root, &cursor, (const unsigned char *)(extended + 11), 0));
    sub = GetSubMenu(root, 0);
    CHECK(sub && GetMenuItemCount(sub) == 1);
    CHECK(GetMenuItemID(sub, 0) == 401 && (GetMenuState(sub, 401, 0) & 8));
    CHECK(DestroyMenu(root));
    root = CreateMenu();
    cursor = (const unsigned char *)extended;
    CHECK(!sv_menu_parse_ex(root, &cursor, (const unsigned char *)extended + 22, 0));
    CHECK(DestroyMenu(root));
    SV_USER_WINDOW_STATE *old=sv_user_state((HWND)0x10011);CHECK(old);
    old->Longs[0]=42;old->Menu=CreateMenu();HMENU stale=old->Menu;
    SV_USER_WINDOW_STATE *fresh=sv_user_state((HWND)0x20011);CHECK(fresh&&fresh->Longs[0]==0);
    CHECK(!sv_menu(stale));
    POINT anchor = {1000, 750};
    SIZE popup = {100, 80};
    RECT position;
    CHECK(CalculatePopupWindowPosition(&anchor, &popup, 0, NULL, &position));
    CHECK(position.left == 924 && position.top == 688);
    CHECK(position.right == 1024 && position.bottom == 768);
    anchor = (POINT){100, 100};
    RECT exclude = {100, 100, 180, 130};
    CHECK(CalculatePopupWindowPosition(&anchor, &popup, 0, &exclude, &position));
    CHECK(position.left == 100 && position.top == 130);
    CHECK(CalculatePopupWindowPosition(&anchor, &popup, 0x40, &exclude, &position));
    CHECK(position.left == 180 && position.top == 100);
    puts("USER menus: resources, menu state, invalid handles and popup placement passed");
    return 0;
}
