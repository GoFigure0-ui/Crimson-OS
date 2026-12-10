/* image.h — pictures for web pages (Edition 8 V8): PNG and GIF decoded by
   Crimson OS's own code (image.c), JPEG by stb_image (third_party/stb).

   Pixels are 0xAARRGGBB: AA is how solid it is (255 = solid, 0 = see-through). */
#ifndef IMAGE_H
#define IMAGE_H

struct web_image { int width, height; unsigned *pixels; };

#define IMAGE_MAX_SIDE   4096          /* bigger pictures aren't decoded */
#define IMAGE_MAX_PIXELS (4096 * 2048)

/* NULL if it isn't a picture we can decode (why says so). */
struct web_image *image_decode(const unsigned char *data, long len, char *why, int whymax);
void image_free(struct web_image *im);

/* (exposed for testing) inflate: zlib-wrapped deflate data into out; bytes made, or -1. */
long image_inflate(const unsigned char *in, long inlen, unsigned char *out, long outmax, int zlib);

#endif
