#include <stdint.h>

typedef struct {
    uint16_t flags;
    uint16_t state;
} SCRIPT_ANALYSIS;

typedef struct {
    int position;
    SCRIPT_ANALYSIS analysis;
} SCRIPT_ITEM;

_Static_assert(sizeof(SCRIPT_ANALYSIS) == 4, "SCRIPT_ANALYSIS ABI");
_Static_assert(sizeof(SCRIPT_ITEM) == 8, "SCRIPT_ITEM ABI");

#define E_INVALIDARG ((int32_t)0x80070057)
#define E_NOTIMPL ((int32_t)0x80004001)

static int simple_text(uint16_t ch)
{
    /* Latin, Greek and Cyrillic use the same simple layout path here.
     * Directional controls and joiners require a separate text engine. */
    return ch <= 0x052f || (ch >= 0x2000 && ch <= 0x200b) ||
           (ch >= 0x2010 && ch <= 0x2029) ||
           (ch >= 0x202f && ch <= 0x205f);
}

__declspec(dllexport) int32_t ScriptItemize(const uint16_t *text, int length,
    int capacity, const uint32_t *control, const uint16_t *state,
    SCRIPT_ITEM *items, int *count)
{
    if (!text || length <= 0 || !items || !count || capacity < 2)
        return E_INVALIDARG;
    if ((control && (*control & 0x07ff0000u)) || (state && *state))
        return E_NOTIMPL;
    for (int i = 0; i < length; ++i)
        if (!simple_text(text[i]))
            return E_NOTIMPL;

    /* The default simple script uses a single run and a terminal item.
     * Callers derive the run length from the next item's position. */
    items[0] = (SCRIPT_ITEM){0};
    items[1] = (SCRIPT_ITEM){.position = length};
    *count = 1;
    return 0;
}

static int is_whitespace(uint16_t ch)
{
    return ch == ' ' || (ch >= '\t' && ch <= '\r') || ch == 0x00a0 ||
           (ch >= 0x2000 && ch <= 0x200a) || ch == 0x202f || ch == 0x205f;
}

__declspec(dllexport) int32_t ScriptBreak(const uint16_t *text, int length,
    const SCRIPT_ANALYSIS *analysis, uint8_t *attributes)
{
    if (!text || length < 0 || !analysis || !attributes)
        return E_INVALIDARG;
    for (int i = 0; i < length; ++i) {
        uint16_t ch = text[i];
        uint16_t previous = i ? text[i - 1] : 0;
        int whitespace = is_whitespace(ch);
        int previous_space = is_whitespace(previous);
        int breakable_space = previous_space && previous != 0x00a0 &&
                             previous != 0x202f && previous != 0x2007;
        int combining = ch >= 0x0300 && ch <= 0x036f;
        int low_surrogate = ch >= 0xdc00 && ch <= 0xdfff;
        int high_surrogate = ch >= 0xd800 && ch <= 0xdbff;
        int paired_low = low_surrogate && previous >= 0xd800 && previous <= 0xdbff;
        int paired_high = high_surrogate && i + 1 < length &&
                          text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff;
        int char_stop = !combining && !paired_low && !(previous == '\r' && ch == '\n');
        int soft_break = char_stop && !whitespace &&
                         (breakable_space || previous == '-' || previous == 0x200b);
        int word_stop = char_stop && (!i || whitespace != previous_space || soft_break);
        int invalid = (low_surrogate && !paired_low) || (high_surrogate && !paired_high);
        attributes[i] = (uint8_t)(soft_break | whitespace << 1 | char_stop << 2 |
                                  word_stop << 3 | invalid << 4);
    }
    return 0;
}
