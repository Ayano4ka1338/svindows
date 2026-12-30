#include <stdarg.h>

extern int RtlFormatV(char *, SIZE_T, const char *, va_list);

SIZE_T strlen(const char *text)
{
    const char *end = text;
    while (*end) ++end;
    return (SIZE_T)(end - text);
}

ULONG DbgPrintEx(ULONG component, ULONG level, const char *format, ...)
{
    (void)component;
    (void)level;
    if (!format) return STATUS_INVALID_PARAMETER;
    char buffer[513];
    va_list args;
    va_start(args, format);
    RtlFormatV(buffer, sizeof(buffer), format, args);
    va_end(args);
    NtDisplayString(buffer);
    return STATUS_SUCCESS;
}

/* The serial debugger is output-only. Never consume keyboard input from
 * the shell or wait for a debugger that is not attached. */
ULONG DbgPrompt(const char *prompt, char *response, ULONG capacity)
{
    if (prompt) NtDisplayString(prompt);
    if (response && capacity) response[0] = 0;
    return 0;
}
