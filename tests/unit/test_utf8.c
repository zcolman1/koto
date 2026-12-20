#include "src/core/utf8.h"
#include "test.h"

#include <string.h>

static void test_utf8_sanitize(void) {
	char out[64];
	/* An invalid byte becomes U+FFFD; valid text passes through. */
	CHECK(utf8_sanitize("a\xff" "b", 3, out, sizeof out) == 5);
	CHECK(strcmp(out, "a\xEF\xBF\xBD" "b") == 0);
	CHECK(utf8_sanitize("D\xC3\xA9j\xC3\xA0 Vu", 9, out, sizeof out) == 9);
	CHECK(strcmp(out, "D\xC3\xA9j\xC3\xA0 Vu") == 0);
	/* Leading and trailing whitespace go. */
	CHECK(utf8_sanitize(" \t x y \r\n", 9, out, sizeof out) == 3);
	CHECK(strcmp(out, "x y") == 0);
	CHECK(utf8_sanitize("   ", 3, out, sizeof out) == 0 && out[0] == '\0');
	/* A cut never splits a character: "ab\xC3\xA9" in 4 bytes (3 + NUL)
	 * keeps "ab". */
	CHECK(utf8_sanitize("ab\xC3\xA9", 4, out, 4) == 2);
	CHECK(strcmp(out, "ab") == 0);
	CHECK(utf8_sanitize("ab\xC3\xA9", 4, out, 5) == 4);
	CHECK(strcmp(out, "ab\xC3\xA9") == 0);
	/* A cut that leaves whitespace at the end is trimmed too. */
	CHECK(utf8_sanitize("ab \xC3\xA9", 5, out, 5) == 2);
	CHECK(strcmp(out, "ab") == 0);
	/* Truncated, overlong and surrogate sequences: every byte is replaced. */
	CHECK(utf8_sanitize("\xE2\x82" "a", 3, out, sizeof out) == 7);
	CHECK(strcmp(out, "\xEF\xBF\xBD\xEF\xBF\xBD" "a") == 0);
	CHECK(utf8_sanitize("\xC0\xAF", 2, out, sizeof out) == 6);
	CHECK(utf8_sanitize("\xED\xA0\x80", 3, out, sizeof out) == 9);
	CHECK(utf8_sanitize("\xF4\x90\x80\x80", 4, out, sizeof out) == 12);
	CHECK(utf8_sanitize("\xF0\x9F\x98\x80", 4, out, sizeof out) == 4);
	/* The text ends at a NUL; a zero capacity writes nothing. */
	CHECK(utf8_sanitize("ab\0cd", 5, out, sizeof out) == 2);
	CHECK(strcmp(out, "ab") == 0);
	out[0] = 'x';
	CHECK(utf8_sanitize("ab", 2, out, 0) == 0 && out[0] == 'x');
	CHECK(utf8_sanitize("ab", 2, out, 1) == 0 && out[0] == '\0');
}

static void test_utf8_from_latin1(void) {
	char out[64];
	const uint8_t in[] = {' ', 'B', 'e', 'y', 'o', 'n', 'c', 0xE9, ' '};
	CHECK(utf8_from_latin1(in, sizeof in, out, sizeof out) == 8);
	CHECK(strcmp(out, "Beyonc\xC3\xA9") == 0);
	/* (7 + NUL: the two-byte é does not fit after "Beyonc") */
	CHECK(utf8_from_latin1(in, sizeof in, out, 8) == 6);
	CHECK(strcmp(out, "Beyonc") == 0);
}

static void test_utf8_valid(void) {
	CHECK(utf8_valid((const uint8_t *)"", 0));
	CHECK(utf8_valid((const uint8_t *)"plain", 5));
	CHECK(utf8_valid((const uint8_t *)"D\xC3\xA9j\xC3\xA0", 7));
	CHECK(!utf8_valid((const uint8_t *)"Beyonc\xE9", 7));        /* Latin-1 */
	CHECK(!utf8_valid((const uint8_t *)"\xC0\xAF", 2));         /* overlong */
	CHECK(!utf8_valid((const uint8_t *)"\xED\xA0\x80", 3));     /* surrogate */
	CHECK(!utf8_valid((const uint8_t *)"\xC3", 1));             /* cut short */
	CHECK(utf8_valid((const uint8_t *)"ok\0\xFF", 4));          /* ends at the NUL */
	CHECK(utf8_valid((const uint8_t *)"ok\xC3\xA9", 2));         /* ends at inlen */
}

static void test_utf8_from_utf16(void) {
	char out[64];
	/* A BOM'd little-endian "日本" (U+65E5 U+672C). */
	const uint8_t le[] = {0xFF, 0xFE, 0xE5, 0x65, 0x2C, 0x67};
	CHECK(utf8_from_utf16(le, sizeof le, 0, out, sizeof out) == 6);
	CHECK(strcmp(out, "\xE6\x97\xA5\xE6\x9C\xAC") == 0);
	/* The same in big-endian, by BOM and by the caller's word. */
	const uint8_t be_bom[] = {0xFE, 0xFF, 0x65, 0xE5, 0x67, 0x2C};
	CHECK(utf8_from_utf16(be_bom, sizeof be_bom, 0, out, sizeof out) == 6);
	CHECK(strcmp(out, "\xE6\x97\xA5\xE6\x9C\xAC") == 0);
	CHECK(utf8_from_utf16(be_bom + 2, 4, 1, out, sizeof out) == 6);
	CHECK(strcmp(out, "\xE6\x97\xA5\xE6\x9C\xAC") == 0);
	CHECK(utf8_from_utf16(le + 2, 4, 2, out, sizeof out) == 6);
	CHECK(strcmp(out, "\xE6\x97\xA5\xE6\x9C\xAC") == 0);
	/* A surrogate pair: U+1F600 (D83D DE00), little-endian. */
	const uint8_t pair[] = {0x3D, 0xD8, 0x00, 0xDE};
	CHECK(utf8_from_utf16(pair, sizeof pair, 2, out, sizeof out) == 4);
	CHECK(strcmp(out, "\xF0\x9F\x98\x80") == 0);
	/* Lone surrogates (a high one before 'a', a low one alone) become U+FFFD. */
	const uint8_t lone[] = {0xD8, 0x3D, 0x00, 'a', 0xDE, 0x00};
	CHECK(utf8_from_utf16(lone, sizeof lone, 1, out, sizeof out) == 7);
	CHECK(strcmp(out, "\xEF\xBF\xBD" "a\xEF\xBF\xBD") == 0);
	/* Trimmed, ended by U+0000, and cut on a character boundary. */
	const uint8_t sp[] = {0, ' ', 0, 'x', 0, ' ', 0, 0, 0, 'y'};
	CHECK(utf8_from_utf16(sp, sizeof sp, 1, out, sizeof out) == 1);
	CHECK(strcmp(out, "x") == 0);
	CHECK(utf8_from_utf16(le, sizeof le, 0, out, 6) == 3);
	CHECK(strcmp(out, "\xE6\x97\xA5") == 0);
}

static void test_utf8_nfc(void) {
	char out[64];
	/* Decomposed accents (as macOS writes them) compose. */
	CHECK(utf8_sanitize("Poznan\xCC\x81", 8, out, sizeof out) == 7);
	CHECK(strcmp(out, "Pozna\xC5\x84") == 0);
	CHECK(utf8_sanitize("Kuc\xCC\x8Cka", 8, out, sizeof out) == 6);
	CHECK(strcmp(out, "Ku\xC4\x8Dka") == 0);
	/* Only the first mark composes; the second stays. */
	CHECK(utf8_sanitize("e\xCC\x81\xCC\x81", 5, out, sizeof out) == 4);
	CHECK(strcmp(out, "\xC3\xA9\xCC\x81") == 0);
	/* Marks stack onto a composed result when Unicode has the pair:
	 * a + circumflex + acute = U+1EA5. */
	CHECK(utf8_sanitize("a\xCC\x82\xCC\x81", 5, out, sizeof out) == 3);
	CHECK(strcmp(out, "\xE1\xBA\xA5") == 0);
	/* No precomposed form (x + acute), a lone mark and a mark after a space stay. */
	CHECK(utf8_sanitize("x\xCC\x81", 3, out, sizeof out) == 3);
	CHECK(strcmp(out, "x\xCC\x81") == 0);
	CHECK(utf8_sanitize("\xCC\x81" "e", 3, out, sizeof out) == 3);
	CHECK(strcmp(out, "\xCC\x81" "e") == 0);
	/* A base above U+FFFF never composes (U+10041 + grave is not A-grave). */
	CHECK(utf8_sanitize("\xF0\x90\x81\x81\xCC\x80", 6, out, sizeof out) == 6);
	CHECK(strcmp(out, "\xF0\x90\x81\x81\xCC\x80") == 0);
	/* Already composed text and the other converters. */
	CHECK(utf8_sanitize("\xC3\xA9", 2, out, sizeof out) == 2);
	const uint8_t l1[] = {'e', 0xCC};
	CHECK(utf8_from_latin1(l1, 2, out, sizeof out) == 3); /* e + U+00CC: not a mark */
	const uint8_t u16[] = {'e', 0, 0x01, 0x03}; /* e, U+0301 (LE) */
	CHECK(utf8_from_utf16(u16, 4, 2, out, sizeof out) == 2);
	CHECK(strcmp(out, "\xC3\xA9") == 0);
	/* A cut never splits a composed character: "ab" + e-acute needs 2 bytes. */
	CHECK(utf8_sanitize("abe\xCC\x81", 5, out, 4) == 2);
	CHECK(strcmp(out, "ab") == 0);
	CHECK(utf8_sanitize("abe\xCC\x81", 5, out, 5) == 4);
	CHECK(strcmp(out, "ab\xC3\xA9") == 0);
	/* Trailing whitespace after a held character is still trimmed. */
	CHECK(utf8_sanitize("e\xCC\x81 ", 4, out, sizeof out) == 2);
}

/* The fixed buffers' cuts: between characters, never inside one. */
static void test_utf8_cut(void) {
	char out[8];
	CHECK(utf8_copy(out, sizeof out, "abc") == 3 && strcmp(out, "abc") == 0);
	CHECK(utf8_copy(out, 6, "ab\xE6\x97\xA5\xE6\x9C\xAC") == 5 && strcmp(out, "ab\xE6\x97\xA5") == 0);
	CHECK(utf8_copy(out, 5, "ab\xE6\x97\xA5") == 2 && strcmp(out, "ab") == 0); /* 3 of 4 bytes fit: the ideograph goes */
	CHECK(utf8_copy(out, 1, "abc") == 0 && out[0] == 0);
	char s[16];
	strcpy(s, "ab\xE6\x97"); /* "ab" and 2 of an ideograph's 3 bytes, as a cut leaves them */
	CHECK(utf8_cut_end(s) == 2 && strcmp(s, "ab") == 0);
	strcpy(s, "ab\xE6\x97\xA5");
	CHECK(utf8_cut_end(s) == 5); /* whole: kept */
	strcpy(s, "a\xF0\x9F\x8E");
	CHECK(utf8_cut_end(s) == 1 && strcmp(s, "a") == 0);
	strcpy(s, "a\xC3");
	CHECK(utf8_cut_end(s) == 1);
	strcpy(s, "");
	CHECK(utf8_cut_end(s) == 0);
}

void run_utf8_tests(void) {
	RUN(test_utf8_cut);
	RUN(test_utf8_nfc);
	RUN(test_utf8_sanitize);
	RUN(test_utf8_from_latin1);
	RUN(test_utf8_valid);
	RUN(test_utf8_from_utf16);
}
