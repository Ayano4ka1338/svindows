#ifndef SVINDOWS_TASK_DIALOG_H
#define SVINDOWS_TASK_DIALOG_H

#include "Comctl32.h"

#define TDF_ALLOW_DIALOG_CANCELLATION 0x0008
#define TDF_USE_HICON_MAIN 0x0002
#define TDCBF_OK_BUTTON 0x0001

#pragma pack(push, 1)
typedef struct {
    int Id;
    const WCHAR *Text;
} SV_TASK_BUTTON;

typedef struct {
    UINT Size;
    HWND Owner;
    HINSTANCE Instance;
    UINT Flags, CommonButtons;
    const WCHAR *Title;
    union { const WCHAR *Icon; HICON MainIcon; };
    const WCHAR *Instruction, *Content;
    UINT ButtonCount;
    const SV_TASK_BUTTON *Buttons;
    int DefaultButton;
    UINT RadioCount;
    const SV_TASK_BUTTON *Radio;
    int DefaultRadio;
    const WCHAR *Verification, *Expanded, *ExpandedLabel, *CollapsedLabel;
    const WCHAR *FooterIcon, *Footer;
    LONG (*Callback)(HWND, UINT, WPARAM, LPARAM, LONG_PTR);
    LONG_PTR Data;
    UINT Width;
} SV_TASK_CONFIG;
#pragma pack(pop)
_Static_assert(sizeof(SV_TASK_CONFIG) == 160, "TASKDIALOGCONFIG x64");

COMCTL32_API LONG TaskDialogIndirect(const SV_TASK_CONFIG *config, int *button,
    int *radio, BOOL *verification);

#endif
