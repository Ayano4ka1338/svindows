#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define __declspec(x)
typedef uint16_t WCHAR;
#include "../../user/w/shlwapi/PathText.inc"
static int equal(const WCHAR *a, const WCHAR *b)
{ while (*a && *a == *b) { ++a; ++b; } return *a == *b; }
int main(void)
{
    WCHAR path[260] = L"C:\\dir.ext\\file";
    assert(equal(PathFindFileNameW(path), L"file"));
    assert(!*PathFindExtensionW(path));
    assert(PathAddExtensionW(path, L".exe") && equal(path, L"C:\\dir.ext\\file.exe"));
    assert(equal(PathFindExtensionW(path), L".exe"));
    assert(!PathAddExtensionW(path, L".txt"));
    PathRemoveExtensionW(path);
    assert(equal(path, L"C:\\dir.ext\\file"));
    assert(PathAppendW(path, L"\\more") && equal(path, L"C:\\dir.ext\\file\\more"));
    WCHAR root[260] = L"C:\\one\\two";
    assert(PathRemoveFileSpecW(root) && equal(root, L"C:\\one"));
    assert(PathRemoveFileSpecW(root) && equal(root, L"C:\\"));
    assert(!PathRemoveFileSpecW(root));
    WCHAR unc[260] = L"\\\\server\\share";
    assert(PathRemoveFileSpecW(unc) && equal(unc, L"\\\\server"));
    WCHAR share[260] = L"\\\\server\\share\\dir";
    assert(PathIsUNCW(share) && PathStripToRootW(share));
    assert(equal(share, L"\\\\server\\share") && PathIsRootW(share));
    WCHAR drive[260] = L"C:\\dir\\file";
    assert(PathStripToRootW(drive) && equal(drive, L"C:\\"));
    assert(PathCombineW(drive, L"C:\\one\\two", L"..\\app.exe") == drive);
    assert(equal(drive, L"C:\\one\\app.exe"));
    assert(PathCombineW(drive, drive, L"\\other.exe") == drive);
    assert(equal(drive, L"C:\\other.exe"));
    WCHAR command[260] = L"\"C:\\Program Files\\tool.exe\" /open";
    assert(equal(PathGetArgsW(command), L"/open"));
    PathRemoveArgsW(command);
    assert(equal(command, L"\"C:\\Program Files\\tool.exe\""));
    WCHAR spaces[260] = L"  two words  ";
    PathRemoveBlanksW(spaces);
    assert(equal(spaces, L"two words"));
    WCHAR trimmed[] = L" ;value; ";
    assert(StrTrimW(trimmed, L" ;") && equal(trimmed, L"value"));
    assert(!StrTrimW(trimmed, L" ;"));
    assert(StrTrimW(trimmed, L"value") && !trimmed[0]);
    for (unsigned i = 0; i < 258; ++i) path[i] = 'x'; path[258] = 0;
    assert(!PathAppendW(path, L"x") && path[258] == 0);
    const WCHAR text[] = L"abcdef";
    assert(StrStrW(text, L"cde") == text + 2 && !StrStrW(text, L"zzz"));
    WCHAR number[48];
    assert(StrFormatByteSizeW(1536, number, 48) && equal(number, L"1.50 KB"));
    assert(StrFormatByteSizeW(INT64_MAX, number, 48) && equal(number, L"7.99 EB"));
    assert(StrFormatByteSizeW(100, number, 48) && equal(number, L"100 bytes"));
    assert(!StrFormatByteSizeW(100, number, 2) && !number[0]);
    puts("PASS shell path boundaries, extension handling and byte-size formatting");
}
