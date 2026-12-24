#include "src/device/keys.h"

#include <linux/input.h>
#include <stdlib.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tests/unit/test.h"

static void test_keys_map(void) {
	CHECK(keys_map(114) == KEY_ACT_VOL_DOWN);
	CHECK(keys_map(115) == KEY_ACT_VOL_UP);
	CHECK(keys_map(163) == KEY_ACT_NEXT);
	CHECK(keys_map(164) == KEY_ACT_PLAYPAUSE);
	CHECK(keys_map(165) == KEY_ACT_PREV);
	CHECK(keys_map(116) == KEY_ACT_POWER);
	CHECK(keys_map(30) == KEY_ACT_NONE);
	CHECK(keys_map(0) == KEY_ACT_NONE);
}

static void test_keys_source_by_name(void) {
	CHECK(keys_source_for("earpods_adc") == KEY_SRC_REMOTE);
	CHECK(keys_source_for("sa_earpods_adc") == KEY_SRC_REMOTE);
	CHECK(keys_source_for("md-gpio-keys") == KEY_SRC_BUTTONS);
	CHECK(keys_source_for("jz adc keyboard") == KEY_SRC_BUTTONS);
	CHECK(keys_source_for("") == KEY_SRC_BUTTONS);
	CHECK(keys_source_for(NULL) == KEY_SRC_BUTTONS);
}

static int got_n;
static key_event_t got[4];

static void on_key_log(const key_event_t *k, void *ud) {
	(void)ud;
	if (got_n < 4) got[got_n++] = *k;
}

static void test_keys_eof_releases(void) {
	char dir[] = "/tmp/r1keysXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char path[64];
	snprintf(path, sizeof path, "%s/ev", dir);
	CHECK(mkfifo(path, 0600) == 0);
	int hold = open(path, O_RDONLY | O_NONBLOCK); /* so the writer can open */
	int w = open(path, O_WRONLY | O_NONBLOCK);
	CHECK(hold >= 0 && w >= 0);
	setenv("R1_KEYS", path, 1);
	loop_t *l = loop_create();
	got_n = 0;
	CHECK(keys_open(l, on_key_log, NULL));
	close(hold);
	struct input_event ev;
	memset(&ev, 0, sizeof ev);
	ev.type = EV_KEY;
	ev.code = KEY_VOLUMEUP;
	ev.value = 1;
	CHECK(write(w, &ev, sizeof ev) == (ssize_t)sizeof ev);
	loop_run_once(l, 100);
	CHECK(got_n == 1 && got[0].action == KEY_ACT_VOL_UP && got[0].pressed);
	close(w);
	loop_run_once(l, 100);
	CHECK(got_n == 2 && got[1].action == KEY_ACT_VOL_UP && !got[1].pressed);
	loop_destroy(l);
	unsetenv("R1_KEYS");
	unlink(path);
	rmdir(dir);
}

static void test_keys_event_time(void) {
	CHECK(keys_event_ms(5, 250999, 9000) == 5250); /* its own */
	CHECK(keys_event_ms(0, 0, 9000) == 9000);      /* none */
	CHECK(keys_event_ms(9, 1000, 9000) == 9000);   /* never later than now */
	CHECK(keys_event_ms(-1, 0, 9000) == 9000);
}

void run_keys_tests(void) {
	RUN(test_keys_event_time);
	RUN(test_keys_source_by_name);
	RUN(test_keys_map);
	RUN(test_keys_eof_releases);
}
