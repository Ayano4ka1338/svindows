#ifndef SVINDOWS_CONSOLE_HOST_H
#define SVINDOWS_CONSOLE_HOST_H
/* ConsoleFlags in RTL_USER_PROCESS_PARAMETERS, consumed at process startup. */
#define CON_START_HOST 1
#define CON_DETACHED 2
#define CON_HOST_ATTACH 20
#define CON_HOST_SNAPSHOT 21
#define CON_HOST_INPUT 22
#define CON_HOST_COLUMNS 80
#define CON_HOST_ROWS 25
typedef struct {
    unsigned short title[260];
    unsigned short x, y, cursor_height;
    struct { unsigned char ch, attr; } cells[CON_HOST_COLUMNS * CON_HOST_ROWS];
} CON_HOST_FRAME;
#endif
