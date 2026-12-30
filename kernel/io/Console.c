#include <abi/ConsoleHost.h>
/*
 * io/Console.c - process-visible character console.
 *
 * This is deliberately above HAL: it owns the screen buffer, cursor,
 * attributes, modes and input events.  HAL is only a serial/framebuffer
 * renderer, so KeLog never modifies this state.
 */
#include <svindows/Console.h>
#include <svindows/Ex.h>
#include <svindows/Gfx.h>
#include <svindows/Hal.h>
#include <svindows/Ke.h>
#include <svindows/Ob.h>
#include <svindows/Ps.h>
#include <svindows/Rtl.h>
#include <nt/Ntstatus.h>

#define CONSOLE_INPUT_CAPACITY 256
#define CONSOLE_CURSOR_BLINK_TICKS 50 /* 500 ms at the 100-Hz system clock */

typedef struct _CONSOLE_INPUT_EVENT {
    UINT8 Character;
    UINT8 KeyDown;
    UINT16 VirtualKey;
    UINT32 ControlState;
} CONSOLE_INPUT_EVENT;

typedef struct _CONSOLE_STATE {
    CONSOLE_CELL *Cells;
    UINT32 Width;
    UINT32 Height;
    UINT32 CursorX;
    UINT32 CursorY;
    UINT8 Attribute;
    UINT32 InputMode;
    UINT32 OutputMode;
    UINT32 CursorSize;
    BOOLEAN CursorVisible;
    BOOLEAN CursorBlinkShown;
    UINT64 CursorBlinkTick;
    CONSOLE_INPUT_EVENT Input[CONSOLE_INPUT_CAPACITY];
    volatile UINT32 InputHead;
    volatile UINT32 InputTail;
    POBJECT ForegroundProcess; /* referenced while a console child is active */
    KSPIN_LOCK ScreenLock, InputLock;
    PKEVENT Changed;
    UINT32 HostPid;
    UINT16 Title[32768];
    UINT32 TitleLength;
    KSPIN_LOCK TitleLock;
    UINT32 BatchDepth;
    UINT64 Window;
    volatile UINT32 OutputActive;
    KEVENT InputReady;
    UINT8 AnsiState;
    UINT16 Parameters[8];
    UINT8 ParameterCount;
    BOOLEAN HaveParameter;
    UINT32 SavedX, SavedY;
} CONSOLE_STATE;

static CONSOLE_STATE boot_console;
static void con_fill(CONSOLE_STATE *c, UINT32 first, UINT32 count, UINT8 character,
                     UINT8 attribute, BOOLEAN fill_character,
                     BOOLEAN fill_attribute);
static void con_restart_cursor_blink(CONSOLE_STATE *c);

static void con_ansi_csi(CONSOLE_STATE *c, UINT8 final)
{
    UINT32 p[8] = {0};
    UINT32 count = c->ParameterCount;
    if (c->HaveParameter && count < 8) count++;
    for (UINT32 i = 0; i < count; i++) p[i] = c->Parameters[i];
    UINT32 n = p[0] ? p[0] : 1;
    switch (final) {
    case 'A': c->CursorY = n > c->CursorY ? 0 : c->CursorY - n; break;
    case 'B': c->CursorY = n + c->CursorY >= c->Height ? c->Height - 1 : c->CursorY + n; break;
    case 'C': c->CursorX = n + c->CursorX >= c->Width ? c->Width - 1 : c->CursorX + n; break;
    case 'D': c->CursorX = n > c->CursorX ? 0 : c->CursorX - n; break;
    case 'H': case 'f':
        c->CursorY = p[0] ? p[0] - 1 : 0;
        c->CursorX = p[1] ? p[1] - 1 : 0;
        if (c->CursorY >= c->Height) c->CursorY = c->Height - 1;
        if (c->CursorX >= c->Width) c->CursorX = c->Width - 1;
        break;
    case 'J':
        if (p[0] == 2 || p[0] == 3) con_fill(c, 0, c->Width * c->Height, ' ', c->Attribute, TRUE, TRUE);
        else if (p[0] == 0) con_fill(c, c->CursorY * c->Width + c->CursorX,
                                      c->Width * c->Height - (c->CursorY * c->Width + c->CursorX), ' ', c->Attribute, TRUE, TRUE);
        else if (p[0] == 1) con_fill(c, 0, c->CursorY * c->Width + c->CursorX + 1, ' ', c->Attribute, TRUE, TRUE);
        if (p[0] == 2 || p[0] == 3) c->CursorX = c->CursorY = 0;
        break;
    case 'K': {
        UINT32 first = c->CursorY * c->Width;
        if (p[0] == 1) con_fill(c, first, c->CursorX + 1, ' ', c->Attribute, TRUE, TRUE);
        else if (p[0] == 2) con_fill(c, first, c->Width, ' ', c->Attribute, TRUE, TRUE);
        else con_fill(c, first + c->CursorX, c->Width - c->CursorX, ' ', c->Attribute, TRUE, TRUE);
        break;
    }
    case 'm':
        if (!count || (count == 1 && p[0] == 0)) c->Attribute = 0x07;
        for (UINT32 i = 0; i < count; i++) {
            UINT32 v = p[i];
            if (v == 0) c->Attribute = 0x07;
            else if (v == 1) c->Attribute |= 0x08;
            else if (v == 22) c->Attribute &= 0x07;
            else if (v >= 30 && v <= 37) c->Attribute = (c->Attribute & 0xf0) | (UINT8)(v - 30);
            else if (v >= 90 && v <= 97) c->Attribute = (c->Attribute & 0xf0) | (UINT8)(v - 90 + 8);
            else if (v >= 40 && v <= 47) c->Attribute = (c->Attribute & 0x0f) | (UINT8)((v - 40) << 4);
            else if (v >= 100 && v <= 107) c->Attribute = (c->Attribute & 0x0f) | (UINT8)((v - 100 + 8) << 4);
            else if (v == 39) c->Attribute = (c->Attribute & 0xf0) | 7;
            else if (v == 49) c->Attribute &= 0x0f;
        }
        break;
    case 's': c->SavedX = c->CursorX; c->SavedY = c->CursorY; break;
    case 'u': c->CursorX = c->SavedX; c->CursorY = c->SavedY; break;
    }
    con_restart_cursor_blink(c);
}

static void con_restore_cursor_cell(CONSOLE_STATE *c)
{
    if (!c->Cells || c->CursorX >= c->Width ||
        c->CursorY >= c->Height) return;
    CONSOLE_CELL *cell = &c->Cells[
        c->CursorY * c->Width + c->CursorX];
    if (c == &boot_console) HalConsoleRenderCell(c->CursorX, c->CursorY,
                         (char)cell->Character, cell->Attribute);
}

static void con_restart_cursor_blink(CONSOLE_STATE *c)
{
    c->CursorBlinkTick = KeGetTickCount();
    c->CursorBlinkShown = c->CursorVisible;
    if (c == &boot_console) HalConsoleSetUserCursor(c->CursorX, c->CursorY,
                            c->CursorBlinkShown, c->CursorSize,
                            c->Attribute);
}

static void con_render_all(CONSOLE_STATE *c)
{
    if (c != &boot_console) return;
    for (UINT32 y = 0; y < c->Height; y++) {
        for (UINT32 x = 0; x < c->Width; x++) {
            CONSOLE_CELL *cell = &c->Cells[y * c->Width + x];
            HalConsoleRenderCell(x, y, (char)cell->Character, cell->Attribute);
        }
    }
}

void ConRedraw(void)
{
    CONSOLE_STATE *c = &boot_console;
    if (!c->Cells) return;
    con_render_all(c);
    con_restart_cursor_blink(c);
}

static void con_fill(CONSOLE_STATE *c, UINT32 first, UINT32 count, UINT8 character,
                     UINT8 attribute, BOOLEAN fill_character,
                     BOOLEAN fill_attribute)
{
    UINT32 total = c->Width * c->Height;
    if (first >= total) return;
    if (count > total - first) count = total - first;
    for (UINT32 i = 0; i < count; i++) {
        CONSOLE_CELL *cell = &c->Cells[first + i];
        if (fill_character) cell->Character = character;
        if (fill_attribute) cell->Attribute = attribute;
        if (c == &boot_console) HalConsoleRenderCell((first + i) % c->Width,
                             (first + i) / c->Width,
                             (char)cell->Character, cell->Attribute);
    }
}

static void con_scroll(CONSOLE_STATE *c)
{
    UINT32 row = c->Width;
    UINT32 total = c->Width * c->Height;
    for (UINT32 i = row; i < total; i++)
        c->Cells[i - row] = c->Cells[i];
    for (UINT32 i = total - row; i < total; i++) {
        c->Cells[i].Character = ' ';
        c->Cells[i].Attribute = c->Attribute;
    }
    c->CursorY = c->Height - 1;
    con_render_all(c);
}

static void con_put_character(CONSOLE_STATE *c, char character, BOOLEAN write_stream)
{
    if (write_stream && c == &boot_console)
        HalConsolePutUserChar(character, c->Attribute);
    if ((c->OutputMode & CON_OUTPUT_PROCESSED) != 0) {
        if (character == '\r') {
            c->CursorX = 0;
            return;
        }
        if (character == '\n') {
            c->CursorX = 0;
            c->CursorY++;
            if (c->CursorY >= c->Height) con_scroll(c);
            return;
        }
        if (character == '\b') {
            if (c->CursorX) c->CursorX--;
            UINT32 index = c->CursorY * c->Width + c->CursorX;
            c->Cells[index].Character = ' ';
            c->Cells[index].Attribute = c->Attribute;
            if (c == &boot_console) HalConsoleRenderCell(c->CursorX, c->CursorY,
                                 ' ', c->Attribute);
            return;
        }
        if (character == '\t') {
            UINT32 spaces = 8 - (c->CursorX & 7);
            while (spaces--) con_put_character(c, ' ', FALSE);
            return;
        }
        if (character == '\f') {
            con_fill(c, 0, c->Width * c->Height, ' ',
                     c->Attribute, TRUE, TRUE);
            c->CursorX = c->CursorY = 0;
            return;
        }
        if ((UINT8)character < 32) return;
    }

    UINT32 index = c->CursorY * c->Width + c->CursorX;
    c->Cells[index].Character = (UINT8)character;
    c->Cells[index].Attribute = c->Attribute;
    if (c == &boot_console) HalConsoleRenderCell(c->CursorX, c->CursorY,
                         character, c->Attribute);
    c->CursorX++;
    if (c->CursorX >= c->Width) {
        if (c->OutputMode & CON_OUTPUT_WRAP) {
            c->CursorX = 0;
            c->CursorY++;
            if (c->CursorY >= c->Height) con_scroll(c);
        } else {
            c->CursorX = c->Width - 1;
        }
    }
}

static BOOLEAN con_initialize(CONSOLE_STATE *c)
{
    KeInitializeEvent(&c->InputReady, TRUE, FALSE);
    c->Width = c == &boot_console && GfxAvailable() ? GfxFramebuffer.Width / GFX_FONT_W : 80;
    c->Height = c == &boot_console && GfxAvailable() ? GfxFramebuffer.Height / GFX_FONT_H : 25;
    if (!c->Width) c->Width = 80;
    if (!c->Height) c->Height = 25;
    SIZE_T bytes = c->Width * c->Height * sizeof(CONSOLE_CELL);
    c->Cells = ExAllocatePoolWithTag(NonPagedPool, bytes, 'noCC');
    if (!c->Cells)
        return FALSE;
    c->Attribute = 0x07;
    c->InputMode = CON_INPUT_PROCESSED | CON_INPUT_LINE;
    c->OutputMode = CON_OUTPUT_PROCESSED | CON_OUTPUT_WRAP;
    c->CursorSize = 20;
    c->CursorVisible = TRUE;
    for (UINT32 i = 0; i < c->Width * c->Height; i++) {
        c->Cells[i].Character = ' ';
        c->Cells[i].Attribute = c->Attribute;
    }
    if (c != &boot_console) c->InputMode |= CON_INPUT_ECHO;
    return TRUE;
}

static void con_queue_input_character(CONSOLE_STATE *c, char character)
{
    if ((UINT8)character == 3) {
        POBJECT foreground = NULL;
        UINT64 flags = KiIrqSave();
        foreground = c->ForegroundProcess;
        if (foreground) c->ForegroundProcess = NULL;
        KiIrqRestore(flags);

        if (foreground) {
            PKPROCESS process = PsGetProcessFromObject(foreground);
            PKTHREAD main_thread = NULL;
            BOOLEAN terminated = FALSE;
            if (process) {
                flags = KiIrqSave();
                for (PLIST_ENTRY entry = process->ThreadListHead.Flink;
                     entry != &process->ThreadListHead; entry = entry->Flink) {
                    PKTHREAD thread = CONTAINING_RECORD(entry, KTHREAD, ProcessEntry);
                    if (thread->ProcessMainThread) {
                        main_thread = thread;
                        break;
                    }
                }
                if (main_thread)
                    terminated = NT_SUCCESS(KeTerminateThreadByPointer(
                        main_thread, STATUS_CONTROL_C_EXIT));
                KiIrqRestore(flags);
            }
            ObDereferenceObject(foreground);
            if (terminated) return;
        }
    }

    UINT64 irq = KiAcquireRawSpinLock(&c->InputLock);
    UINT32 next = (c->InputHead + 1) % CONSOLE_INPUT_CAPACITY;
    if (next != c->InputTail) {
        CONSOLE_INPUT_EVENT *event = &c->Input[c->InputHead];
        event->Character = (UINT8)character;
        event->KeyDown = TRUE;
        event->VirtualKey = (UINT8)character;
        event->ControlState = 0;
        c->InputHead = next;
        KeSetEvent(&c->InputReady);
    }
    KiReleaseRawSpinLock(&c->InputLock, irq);
}

static char con_pop_input(CONSOLE_STATE *c)
{
    UINT64 irq = KiAcquireRawSpinLock(&c->InputLock);
    char character = 0;
    if (c->InputHead != c->InputTail) {
        character = (char)c->Input[c->InputTail].Character;
        c->InputTail = (c->InputTail + 1) % CONSOLE_INPUT_CAPACITY;
    }
    if (c->InputHead == c->InputTail)
        KeResetEvent(&c->InputReady);
    KiReleaseRawSpinLock(&c->InputLock, irq);
    return character;
}

static void con_flush_input(CONSOLE_STATE *c)
{
    /* The keyboard worker may enqueue input asynchronously. Disable local
     * interrupts while moving the consumer to the producer's current head so
     * no partially published event can survive the flush. */
    UINT64 irq = KiAcquireRawSpinLock(&c->InputLock);
    c->InputTail = c->InputHead;
    KeResetEvent(&c->InputReady);
    KiReleaseRawSpinLock(&c->InputLock, irq);
}

static SIZE_T con_write(CONSOLE_STATE *c, const void *buffer, SIZE_T length);

static SIZE_T con_read(CONSOLE_STATE *c, void *buffer, SIZE_T length)
{
    char *output = (char *)buffer;
    SIZE_T count = 0;
    while (count < length) {
        char character;
        while (!(character = con_pop_input(c))) {
            PKTHREAD thread = KeGetCurrentThread();
            if (thread && thread->SynchronousIoStatus) {
                PDISPATCHER_HEADER events[] = {&thread->SynchronousCancel.Header,
                                               &c->InputReady.Header};
                if (KeWaitForMultipleObjects(2, events, FALSE, ~(UINT64)0) != 1)
                    return count;
            } else if (!NT_SUCCESS(KeWaitForSingleObject(&c->InputReady.Header)))
                return count;
        }
        if ((c->InputMode & CON_INPUT_PROCESSED) && character == '\r')
            character = '\n';
        if (c != &boot_console && (c->InputMode & CON_INPUT_LINE) && character == '\b') {
            if (count) {
                --count;
                if (c->InputMode & CON_INPUT_ECHO) con_write(c, &character, 1);
            }
            continue;
        }
        output[count++] = character;
        if (c->InputMode & CON_INPUT_ECHO) con_write(c, &character, 1);
        if ((c->InputMode & CON_INPUT_LINE) && character == '\n') break;
        if (!(c->InputMode & CON_INPUT_LINE) &&
            c->InputHead == c->InputTail) break;
    }
    return count;
}

static SIZE_T con_try_read(CONSOLE_STATE *c, void *buffer, SIZE_T length)
{
    if (!length) return 0;
    char character = con_pop_input(c);
    if (!character) return 0;
    if ((c->InputMode & CON_INPUT_PROCESSED) && character == '\r')
        character = '\n';
    *(char *)buffer = character;
    if (c->InputMode & CON_INPUT_ECHO) con_write(c, &character, 1);
    return 1;
}

static BOOLEAN con_input_available(CONSOLE_STATE *c)
{
    return c->InputHead != c->InputTail;
}

static SIZE_T con_write(CONSOLE_STATE *c, const void *buffer, SIZE_T length)
{
    __atomic_add_fetch(&c->OutputActive, 1, __ATOMIC_ACQUIRE);
    UINT64 flags = c == &boot_console ? 0 : KiAcquireRawSpinLock(&c->ScreenLock);
    const char *characters = (const char *)buffer;
    /* Remove the cursor by restoring the actual buffered cell.  Painting a
     * blank here corrupts column zero for the common "\r\n" sequence: after
     * '\r' the cursor sits on top of the first character of the old line. */
    if (length && c->CursorX < c->Width &&
        c->CursorY < c->Height) {
        CONSOLE_CELL *cell = &c->Cells[
            c->CursorY * c->Width + c->CursorX];
        if (c == &boot_console) HalConsoleRenderCell(c->CursorX, c->CursorY,
                             (char)cell->Character, cell->Attribute);
    }
    for (SIZE_T i = 0; i < length; i++) {
        UINT8 ch = (UINT8)characters[i];
        if (c->AnsiState == 1) {
            c->AnsiState = ch == '[' ? 2 : 0;
            if (ch == 'c') {
                c->Attribute = 0x07;
                c->CursorX = c->CursorY = 0;
                con_fill(c, 0, c->Width * c->Height, ' ', 0x07, TRUE, TRUE);
            }
            continue;
        }
        if (c->AnsiState == 2) {
            if (ch >= '0' && ch <= '9') {
                UINT32 index = c->ParameterCount;
                if (index < 8) {
                    c->Parameters[index] = (UINT16)(c->Parameters[index] * 10 + ch - '0');
                    if (c->Parameters[index] > 999) c->Parameters[index] = 999;
                    c->HaveParameter = TRUE;
                }
            } else if (ch == ';') {
                if (c->ParameterCount < 7) c->ParameterCount++;
                c->HaveParameter = FALSE;
            } else if (ch >= 0x40 && ch <= 0x7e) {
                con_ansi_csi(c, ch);
                c->AnsiState = 0;
                c->ParameterCount = 0;
                c->HaveParameter = FALSE;
                memset(c->Parameters, 0, sizeof(c->Parameters));
            } else if (ch == 0x1b) {
                c->AnsiState = 1;
            }
            continue;
        }
        if (ch == 0x1b) {
            c->AnsiState = 1;
            continue;
        }
        con_put_character(c, (char)ch, TRUE);
    }
    con_restart_cursor_blink(c);
    __atomic_sub_fetch(&c->OutputActive, 1, __ATOMIC_RELEASE);
    if (c != &boot_console) {
        if (c->Changed) KeSetEvent(c->Changed);
        KiReleaseRawSpinLock(&c->ScreenLock, flags);
    }
    return length;
}

void ConAppendKernelTextWithAttribute(const char *text, SIZE_T length,
                                      UINT8 attribute)
{
    CONSOLE_STATE *c = &boot_console;
    if (!c->Cells) return;

    /* Kernel boot output is appended in several differently coloured pieces.
     * Erase the previous caret before every piece, just as ConWrite does;
     * otherwise every intermediate caret remains painted as a stray underline
     * after the text has moved on. */
    if (length && c->CursorX < c->Width &&
        c->CursorY < c->Height) {
        CONSOLE_CELL *cell = &c->Cells[
            c->CursorY * c->Width + c->CursorX];
        if (c == &boot_console) HalConsoleRenderCell(c->CursorX, c->CursorY,
                             (char)cell->Character, cell->Attribute);
    }
    UINT8 previous_attribute = c->Attribute;
    c->Attribute = attribute;
    for (SIZE_T i = 0; i < length; i++) con_put_character(c, text[i], FALSE);
    c->Attribute = previous_attribute;
    con_restart_cursor_blink(c);
}

void ConAppendKernelText(const char *text, SIZE_T length)
{
    CONSOLE_STATE *c = &boot_console;
    ConAppendKernelTextWithAttribute(text, length, c->Attribute);
}

/* Walk in memmove order. Only destinations are clipped, since a source
 * outside the clipping rectangle may still move into the visible area. */
static NTSTATUS con_scroll_region(CONSOLE_STATE *c, CONSOLE_SCROLL r)
{
    if (r.Left > r.Right || r.Top > r.Bottom || !c->Cells)
        return STATUS_INVALID_PARAMETER;
    INT32 dx = r.X - r.Left, dy = r.Y - r.Top;
    INT32 width = c->Width, height = c->Height;
    CONSOLE_CELL fill = {r.Character, r.Attribute};
    for (INT32 row = 0; row < height; ++row) {
        INT32 y = dy > 0 ? height-1-row : row;
        if (y < r.ClipTop || y > r.ClipBottom) continue;
        for (INT32 col = 0; col < width; ++col) {
            INT32 x = dx > 0 ? width-1-col : col;
            if (x < r.ClipLeft || x > r.ClipRight) continue;
            INT32 sx = x-dx, sy = y-dy;
            if (sx >= r.Left && sx <= r.Right && sy >= r.Top && sy <= r.Bottom &&
                sx >= 0 && sx < width && sy >= 0 && sy < height)
                c->Cells[y*width+x] = c->Cells[sy*width+sx];
            else if (x >= r.Left && x <= r.Right && y >= r.Top && y <= r.Bottom)
                c->Cells[y*width+x] = fill;
        }
    }
    con_render_all(c);
    con_restart_cursor_blink(c);
    return STATUS_SUCCESS;
}

static NTSTATUS con_control(CONSOLE_STATE *c, UINT32 operation, UINT64 argument1, UINT64 argument2,
                    UINT64 argument3, UINT64 *result)
{
    __atomic_add_fetch(&c->OutputActive, 1, __ATOMIC_ACQUIRE);
    NTSTATUS status = STATUS_SUCCESS;
    if (result) *result = 0;
    switch (operation) {
    case ConsoleControlScroll:
        status = con_scroll_region(c, *(CONSOLE_SCROLL *)argument1);
        break;
    case ConsoleControlSetTitle:
    case ConsoleControlGetTitle: {
        if (argument2 > 32767) { status = STATUS_INVALID_PARAMETER; break; }
        UINT64 flags = KiAcquireRawSpinLock(&c->TitleLock);
        UINT16 *text = (UINT16 *)argument1;
        if (operation == ConsoleControlSetTitle) {
            c->TitleLength = (UINT32)argument2;
            if (argument2) memcpy(c->Title, text, argument2 * 2);
            c->Title[argument2] = 0;
        } else if (argument2) {
            UINT32 count = c->TitleLength;
            if (count >= argument2) count = (UINT32)argument2 - 1;
            memcpy(text, c->Title, count * 2);
            text[count] = 0;
            if (result) *result = count;
        }
        KiReleaseRawSpinLock(&c->TitleLock, flags);
        break;
    }
    case ConsoleControlGetWindow:
        if (result) *result = c->Window;
        break;
    case ConsoleControlBatch:
        if (argument1) ++c->BatchDepth;
        else if (c->BatchDepth) --c->BatchDepth;
        else status = STATUS_INVALID_PARAMETER;
        break;
    case ConsoleControlGetMode:
        if (result) *result = c->InputMode | c->OutputMode;
        break;
    case ConsoleControlSetMode:
        c->InputMode = (UINT32)argument1 & 0xffff;
        c->OutputMode = (UINT32)argument1 & 0xffff;
        break;
    case ConsoleControlSetInputMode:
        c->InputMode = (UINT32)argument1 &
            (CON_INPUT_PROCESSED | CON_INPUT_LINE | CON_INPUT_ECHO);
        break;
    case ConsoleControlRedraw:
        con_render_all(c);
        con_restart_cursor_blink(c);
        break;
    case ConsoleControlSetForegroundProcess: {
        POBJECT replacement = NULL;
        if (argument1) {
            status = ObReferenceObjectByHandle((HANDLE)(UINT_PTR)argument1,
                                               0, NULL, &replacement);
            if (!NT_SUCCESS(status)) break;
            if (!PsGetProcessFromObject(replacement)) {
                ObDereferenceObject(replacement);
                status = STATUS_INVALID_HANDLE;
                break;
            }
        }
        UINT64 flags = KiIrqSave();
        POBJECT previous = c->ForegroundProcess;
        c->ForegroundProcess = replacement;
        KiIrqRestore(flags);
        if (previous) ObDereferenceObject(previous);
        break;
    }
    case ConsoleControlGetScreenInfo: {
        CONSOLE_SCREEN_INFO *info = (CONSOLE_SCREEN_INFO *)(UINT_PTR)argument1;
        info->Width = (INT16)c->Width;
        info->Height = (INT16)c->Height;
        info->CursorX = (INT16)c->CursorX;
        info->CursorY = (INT16)c->CursorY;
        info->Attribute = c->Attribute;
        info->WindowLeft = info->WindowTop = 0;
        info->WindowRight = (INT16)(c->Width - 1);
        info->WindowBottom = (INT16)(c->Height - 1);
        info->MaximumWidth = info->Width;
        info->MaximumHeight = info->Height;
        break;
    }
    case ConsoleControlSetAttribute:
        con_restore_cursor_cell(c);
        c->Attribute = (UINT8)argument1;
        con_restart_cursor_blink(c);
        break;
    case ConsoleControlSetCursorPosition: {
        UINT32 x = (UINT16)argument1;
        UINT32 y = (UINT16)(argument1 >> 16);
        if (x >= c->Width || y >= c->Height) status = STATUS_INVALID_PARAMETER;
        else {
            con_restore_cursor_cell(c);
            c->CursorX = x; c->CursorY = y;
            con_restart_cursor_blink(c);
        }
        break;
    }
    case ConsoleControlStreamControl: {
        if (c != &boot_console) break;
        /* The serial log is also a live terminal stream. Mirror the shell's
         * line-editor cursor actions there without feeding escape bytes into
         * the native screen buffer. */
        const char *sequence = NULL;
        switch ((UINT32)argument1) {
        case 1: sequence = "\x1b[s"; break; /* save input-line origin */
        case 2: sequence = "\x1b[u"; break; /* restore input-line origin */
        case 3: sequence = "\x1b[J"; break; /* clear stale rendered tail */
        case 4: {
            UINT32 count = (UINT32)argument2;
            if (count) {
                char digits[10];
                UINT32 used = 0;
                do {
                    digits[used++] = (char)('0' + count % 10u);
                    count /= 10u;
                } while (count && used < sizeof(digits));
                HalSerialPutChar('\x1b');
                HalSerialPutChar('[');
                while (used) HalSerialPutChar(digits[--used]);
                HalSerialPutChar('D'); /* move left to the insertion point */
            }
            break;
        }
        default: status = STATUS_INVALID_PARAMETER; break;
        }
        if (sequence)
            while (*sequence) HalSerialPutChar(*sequence++);
        break;
    }
    case ConsoleControlGetCursorInfo: {
        CONSOLE_CURSOR_INFO *info = (CONSOLE_CURSOR_INFO *)(UINT_PTR)argument1;
        info->Size = c->CursorSize;
        info->Visible = c->CursorVisible;
        break;
    }
    case ConsoleControlSetCursorInfo: {
        CONSOLE_CURSOR_INFO *info = (CONSOLE_CURSOR_INFO *)(UINT_PTR)argument1;
        if (!info->Size || info->Size > 100) status = STATUS_INVALID_PARAMETER;
        else {
            con_restore_cursor_cell(c);
            c->CursorSize = info->Size;
            c->CursorVisible = info->Visible != 0;
            con_restart_cursor_blink(c);
        }
        break;
    }
    case ConsoleControlFillCharacter:
    case ConsoleControlFillAttribute: {
        UINT32 x = (UINT16)argument3;
        UINT32 y = (UINT16)(argument3 >> 16);
        if (x >= c->Width || y >= c->Height) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        UINT32 total = c->Width * c->Height;
        UINT32 first = y * c->Width + x;
        UINT32 count = (UINT32)argument2;
        if (count > total - first) count = total - first;
        con_fill(c, first, count, (UINT8)argument1, (UINT8)argument1,
                 operation == ConsoleControlFillCharacter,
                 operation == ConsoleControlFillAttribute);
        if (result) *result = count;
        break;
    }
    default:
        status = STATUS_INVALID_PARAMETER;
        break;
    }
    __atomic_sub_fetch(&c->OutputActive, 1, __ATOMIC_RELEASE);
    return status;
}

void ConUpdateCursor(UINT64 tick)
{
    CONSOLE_STATE *c = &boot_console;
    UINT64 irq = KiIrqSave();
    if (__atomic_load_n(&c->OutputActive, __ATOMIC_ACQUIRE) ||
        !c->Cells || !c->CursorVisible) {
        KiIrqRestore(irq);
        return;
    }
    UINT64 phases = (tick - c->CursorBlinkTick) / CONSOLE_CURSOR_BLINK_TICKS;
    if (!phases) {
        KiIrqRestore(irq);
        return;
    }
    c->CursorBlinkTick += phases * CONSOLE_CURSOR_BLINK_TICKS;
    if (!(phases & 1)) {
        KiIrqRestore(irq);
        return;
    }
    con_restore_cursor_cell(c);
    c->CursorBlinkShown = !c->CursorBlinkShown;
    if (c == &boot_console) HalConsoleSetUserCursor(c->CursorX, c->CursorY,
                            c->CursorBlinkShown, c->CursorSize,
                            c->Attribute);
    KiIrqRestore(irq);
}

void ConInitialize(void)
{
    if (!con_initialize(&boot_console))
        KeBugCheck(KE_PHASE0_INITIALIZATION_FAILED, "console screen buffer");
}

void ConQueueInputCharacter(char ch) { con_queue_input_character(&boot_console, ch); }
void ConFlushInput(void) { con_flush_input(&boot_console); }
BOOLEAN ConInputAvailable(void) { return con_input_available(&boot_console); }
SIZE_T ConRead(void *b, SIZE_T n) { return con_read(&boot_console, b, n); }
SIZE_T ConTryRead(void *b, SIZE_T n) { return con_try_read(&boot_console, b, n); }
SIZE_T ConWrite(const void *b, SIZE_T n) { return con_write(&boot_console, b, n); }
NTSTATUS ConControl(UINT32 op, UINT64 a, UINT64 b, UINT64 d, UINT64 *out)
{
    return con_control(&boot_console, op, a, b, d, out);
}

void *ConCreateScreen(void)
{
    CONSOLE_STATE *c = ExAllocatePoolWithTag(NonPagedPool, sizeof(*c), 'noCC');
    if (!c) return NULL;
    memset(c, 0, sizeof(*c));
    if (con_initialize(c)) return c;
    ExFreePool(c);
    return NULL;
}

void ConDeleteScreen(void *screen)
{
    CONSOLE_STATE *c = screen;
    if (c->Changed) ObDereferenceObject((POBJECT)c->Changed);
    if (c->ForegroundProcess) ObDereferenceObject(c->ForegroundProcess);
    ExFreePool(c->Cells);
    ExFreePool(c);
}

SIZE_T ConScreenRead(void *screen, void *b, SIZE_T n, BOOLEAN wait)
{
    CONSOLE_STATE *c = screen ? screen : &boot_console;
    return wait ? con_read(c, b, n) : con_try_read(c, b, n);
}
SIZE_T ConScreenWrite(void *screen, const void *b, SIZE_T n)
{
    return con_write(screen ? screen : &boot_console, b, n);
}
void ConScreenFlush(void *screen) { con_flush_input(screen ? screen : &boot_console); }
BOOLEAN ConScreenAvailable(void *screen)
{
    return con_input_available(screen ? screen : &boot_console);
}

NTSTATUS ConScreenControl(void *screen, UINT32 op, UINT64 a, UINT64 b,
                          UINT64 d, UINT64 *out)
{
    CONSOLE_STATE *c = screen;
    if (!c) return ConControl(op, a, b, d, out);
    UINT32 pid = KeGetCurrentThread()->Process->ProcessId;
    if (op == CON_HOST_ATTACH) {
        if (!out || !a) return STATUS_INVALID_PARAMETER;
        UINT32 expected = 0;
        if (!__atomic_compare_exchange_n(&c->HostPid, &expected, pid, FALSE,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return STATUS_ACCESS_DENIED;
        PKEVENT event;
        HANDLE handle;
        NTSTATUS status = PsCreateNotificationEvent(&event, &handle);
        if (!NT_SUCCESS(status)) {
            __atomic_store_n(&c->HostPid, 0, __ATOMIC_RELEASE);
            return status;
        }
        UINT64 flags = KiAcquireRawSpinLock(&c->ScreenLock);
        c->Window = a;
        c->Changed = event;
        KeSetEvent(event);
        KiReleaseRawSpinLock(&c->ScreenLock, flags);
        *out = (UINT64)handle;
        return STATUS_SUCCESS;
    }
    if ((op == CON_HOST_INPUT || op == CON_HOST_SNAPSHOT) &&
        __atomic_load_n(&c->HostPid, __ATOMIC_ACQUIRE) != pid)
        return STATUS_ACCESS_DENIED;
    if (op == CON_HOST_INPUT) {
        if (!a || a > 255) return STATUS_INVALID_PARAMETER;
        con_queue_input_character(c, (char)a);
        return STATUS_SUCCESS;
    }
    UINT64 flags = KiAcquireRawSpinLock(&c->ScreenLock);
    NTSTATUS status = STATUS_SUCCESS;
    if (op == CON_HOST_SNAPSHOT && c->Changed) {
        CON_HOST_FRAME *frame = (CON_HOST_FRAME *)a;
        frame->x = c->CursorX;
        frame->y = c->CursorY;
        frame->cursor_height = c->CursorVisible ? c->CursorSize : 0;
        UINT32 n = c->TitleLength < 259 ? c->TitleLength : 259;
        memcpy(frame->title, c->Title, n * 2);
        frame->title[n] = 0;
        memcpy(frame->cells, c->Cells, sizeof(frame->cells));
        KeResetEvent(c->Changed);
    } else {
        status = con_control(c, op, a, b, d, out);
        if (c->Changed && NT_SUCCESS(status) && op != ConsoleControlGetMode &&
            op != ConsoleControlGetTitle && op != ConsoleControlGetWindow &&
            op != ConsoleControlGetScreenInfo && op != ConsoleControlGetCursorInfo)
            KeSetEvent(c->Changed);
    }
    KiReleaseRawSpinLock(&c->ScreenLock, flags);
    return status;
}
