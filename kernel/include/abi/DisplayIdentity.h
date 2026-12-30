#ifndef SV_DISPLAY_IDENTITY_H
#define SV_DISPLAY_IDENTITY_H

/* Stable video ID for the built-in framebuffer. The adapter LUID, the
 * device interface class GUID and this registry identity are distinct. */
#define SV_VIDEO_ID "{504EBB81-B758-41B2-BFC4-D0F02B424638}"
#define SV_MONITOR_CLASS_ID "{4D36E96E-E325-11CE-BFC1-08002BE10318}"
#define SV_CONTROL_PATH "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\"
#define SV_VIDEO_KEY SV_CONTROL_PATH "Video\\" SV_VIDEO_ID "\\0000"
#define SV_MONITOR_KEY SV_CONTROL_PATH "Class\\" SV_MONITOR_CLASS_ID "\\0000"
#define SV_FRAMEBUFFER_DESCRIPTION "Svindows Framebuffer"
#define SV_MONITOR_DESCRIPTION "Generic Monitor"

#endif
