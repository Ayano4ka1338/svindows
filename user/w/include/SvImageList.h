#ifndef SV_IMAGE_LIST_H
#define SV_IMAGE_LIST_H
/* Shared in-process image-list representation consumed by standard controls. */
#define SV_IMAGE_LIST_MAGIC 0x53494c31u
#define SV_IMAGE_LIST_MAX 64
typedef struct {
    const void *const *Methods;
    unsigned int References;
    unsigned int Magic;
    int Width, Height, Flags, Count, Capacity;
    HBITMAP Images[SV_IMAGE_LIST_MAX];
    unsigned char HasAlpha[SV_IMAGE_LIST_MAX];
    unsigned int Background;
    unsigned char Overlay[15]; /* one-based image indices, zero if unset */
} SV_IMAGELIST;
#endif
