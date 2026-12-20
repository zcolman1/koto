/* stb_image's implementation, for the tests alone: the reference that
 * thumb_jpeg's scaled JPEGs and thumb_png's PNGs are compared with. Built
 * like sqlite3.c, without -Wall -Wextra (see the Makefile). JPEG and PNG,
 * from memory only, with no memory limit. */
#define STBI_ASSERT(x) ((void)0)
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "third_party/stb/stb_image.h"
