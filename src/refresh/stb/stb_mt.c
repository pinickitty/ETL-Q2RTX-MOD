/*
Copyright (C) 2026 Q2RTX rerelease port

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

/* stb_image for worker threads (images.c pt_image_prefetch): a second, private
   copy of the decoder whose memory is the C library's (malloc - thread-safe)
   and not the zone's (stb.c: Z_Malloc keeps one unlocked list for the whole
   program). The same source, the same options: the pixels are bit for bit
   what stb.c's copy gives for the same file. */

#include <stdlib.h>
#include <stdbool.h>

#define STBI_MALLOC(sz)           malloc(sz)
#define STBI_REALLOC(p,newsz)     realloc(p,newsz)
#define STBI_FREE(p)              free(p)
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb_image.h"

unsigned char *IMG_DecodeSTB_MT(const unsigned char *raw, int len, bool allow16,
                                int *w, int *h, int *channels, bool *is16);
void IMG_FreeSTB_MT(void *p);

/* images.c IMG_LoadSTB's decode, on any thread: a one-channel 16-bit file as
   16-bit grey when (allow16) (the path tracers' PF_R16_UNORM), anything else
   as 8-bit RGBA. *channels is the file's own count (3 = opaque). The pixels
   are malloc'd; NULL when the file does not decode. */
unsigned char *IMG_DecodeSTB_MT(const unsigned char *raw, int len, bool allow16,
                                int *w, int *h, int *channels, bool *is16)
{
    unsigned char *data = NULL;

    *is16 = false;
    if (allow16) {
        int comp = 0;
        stbi_info_from_memory(raw, len, NULL, NULL, &comp);
        if (comp == 1 && stbi_is_16_bit_from_memory(raw, len)) {
            data = (unsigned char *)stbi_load_16_from_memory(raw, len, w, h, channels, 1);
            *is16 = data != NULL;   // as IMG_LoadSTB: a failed 16-bit load tries the 8-bit one
        }
    }
    if (!data)
        data = stbi_load_from_memory(raw, len, w, h, channels, 4);
    return data;
}

void IMG_FreeSTB_MT(void *p)
{
    free(p);
}
