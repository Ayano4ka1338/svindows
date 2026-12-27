/* Current Svindows machine profile: AC supply, no battery, no sleep
 * or hibernation service. Do not advertise unsupported power actions. */
typedef unsigned long DWORD;
__declspec(dllimport) void SetLastError(DWORD);
__declspec(dllexport) long CallNtPowerInformation(DWORD level, void *input, DWORD in_bytes,
                                                  void *output, DWORD out_bytes)
{
    if (input || in_bytes || !output) return (long)0xc000000du;
    unsigned required;
    switch (level) {
    case 4: required = 76; break; /* SYSTEM_POWER_CAPABILITIES */
    case 5: required = 32; break; /* SYSTEM_BATTERY_STATE */
    case 16: required = 4; break; /* SystemExecutionState */
    default: return (long)0xc00000bbu;
    }
    if (out_bytes < required) return (long)0xc0000023u;
    unsigned char *data = output;
    for (unsigned i = 0; i < required; ++i) data[i] = 0;
    if (level == 5) {
        data[0] = 1; /* AcOnLine */
        ((DWORD *)data)[5] = 0xffffffffu; /* EstimatedTime unknown */
    }
    return 0;
}
__declspec(dllexport) unsigned char GetPwrCapabilities(void *caps)
{
    long status = CallNtPowerInformation(4, 0, 0, caps, 76);
    SetLastError(status ? 87 : 0);
    return !status;
}
__declspec(dllexport) int PowerDeterminePlatformRole(void)
{
    unsigned char caps[76];
    return GetPwrCapabilities(caps) && caps[30] ? 2 : 1;
}
