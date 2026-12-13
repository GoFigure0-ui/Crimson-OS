/* webp.h — WebP pictures, Crimson OS's own decoder (Edition 10 V6): webp.c
   (the container, lossless VP8L, alpha) and vp8.c (lossy VP8). */
#ifndef WEBP_H
#define WEBP_H

struct web_image;
int webp_is_webp(const unsigned char *data, long len);
/* NULL if it can't be read (why says so). Pixels 0xAARRGGBB. */
struct web_image *webp_decode(const unsigned char *data, long len, char *why, int whymax);
/* (vp8.c) A VP8 key frame -> pixels (solid), or NULL. */
unsigned *vp8_decode(const unsigned char *data, long len, int *w, int *h);

#endif
