typedef unsigned short WCHAR;
typedef unsigned long DWORD;
__declspec(dllimport) int SvQueryAccountName(WCHAR *, DWORD *, int);
__declspec(dllexport) unsigned char GetUserNameExW(int format, WCHAR *buffer, DWORD *count)
{
    return SvQueryAccountName(buffer, count, format);
}
