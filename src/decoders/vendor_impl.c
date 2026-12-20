/* stb_vorbis's implementation, alone in this file so that it is built like
 * sqlite3.c: without -Wall -Wextra (see the Makefile). The pull API over a
 * FILE only; dec_vorbis.c includes the declarations (STB_VORBIS_HEADER_ONLY)
 * with the same configuration. */
#define STB_VORBIS_NO_PUSHDATA_API
#include "third_party/stb/stb_vorbis.c"
