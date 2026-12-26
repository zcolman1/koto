#include "src/device/aap.h"
#include "src/device/btstack_impl.h"
#include "test.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CAR "00:11:22:33:44:55"
#define BUDS "AA:BB:CC:DD:EE:01"
#define PHONE "AA:BB:CC:DD:EE:10"
#define LAPTOP "BB:CC:DD:EE:FF:20"

/* A real Track a{sv}, including the duration-only update captured from the vivo. */
static DBusMessage *track_message(const char *title, const char *artist, dbus_uint32_t duration) {
	DBusMessage *m = dbus_message_new_signal("/org/bluez/test", "org.bluez.MediaPlayer1", "Track");
	DBusMessageIter it, dict, entry, var;
	dbus_message_iter_init_append(m, &it);
	dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	const char *keys[] = {"Title", "Artist", "Duration"};
	const char *strings[] = {title, artist};
	for (int i = 0; i < 3; i++) {
		if (i < 2 && !strings[i]) continue; /* absent, not an explicit empty string */
		dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
		dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &keys[i]);
		dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, i < 2 ? "s" : "u", &var);
		if (i < 2) dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &strings[i]);
		else dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &duration);
		dbus_message_iter_close_container(&entry, &var);
		dbus_message_iter_close_container(&dict, &entry);
	}
	dbus_message_iter_close_container(&it, &dict);
	return m;
}

static bool update_track(bts_track_t *track, const char *title, const char *artist, dbus_uint32_t duration) {
	DBusMessage *m = track_message(title, artist, duration);
	DBusMessageIter it;
	dbus_message_iter_init(m, &it);
	bool changed = bts_track_update(track, &it);
	dbus_message_unref(m);
	return changed;
}

static void test_bts_track_duration_update_keeps_title(void) {
	bts_track_t track = {0};
	CHECK(update_track(&track, "Shine, Glow, Glisten", "Emma Louise, Flume", 190219));
	CHECK(!update_track(&track, NULL, NULL, 190220));
	CHECK(strcmp(track.title, "Shine, Glow, Glisten") == 0);
	CHECK(strcmp(track.artist, "Emma Louise, Flume") == 0);
	CHECK(update_track(&track, "Next song", "Next artist", 200000));
	CHECK(!update_track(&track, NULL, NULL, 200001));
	CHECK(strcmp(track.title, "Next song") == 0);
	CHECK(strcmp(track.artist, "Next artist") == 0);
}

static void test_bts_track_updates_present_fields(void) {
	bts_track_t track = {0};
	CHECK(!update_track(&track, NULL, NULL, 1));
	CHECK(update_track(&track, "Song", "Artist", 2));
	CHECK(!update_track(&track, "Song", "Artist", 2));
	CHECK(update_track(&track, NULL, "New artist", 3));
	CHECK(strcmp(track.title, "Song") == 0);
	CHECK(strcmp(track.artist, "New artist") == 0);
	CHECK(update_track(&track, "", "", 4)); /* explicit clearing still works */
	CHECK(track.title[0] == '\0' && track.artist[0] == '\0');
}

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The next event, running the loop for up to ms meanwhile. */
static bool next_event(loop_t *l, bt_event_t *ev, int ms) {
	long long end = now_ms() + ms;
	for (;;) {
		if (btstack_poll_event(ev)) return true;
		long long left = end - now_ms();
		if (left <= 0) return false;
		loop_run_once(l, left < 20 ? (int)left : 20);
	}
}

/* The AVRCP player's title and album, from its Metadata as bluez reads them. */
static void player_texts(char title[256], char album[256]) {
	DBusMessage *m = dbus_message_new_signal("/org/r1player/test", "org.r1player.Test", "Player");
	DBusMessageIter it, dict;
	dbus_message_iter_init_append(m, &it);
	bts_player_append(&it);
	title[0] = album[0] = '\0';
	CHECK(dbus_message_iter_init(m, &it));
	dbus_message_iter_recurse(&it, &dict);
	for (; dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&dict)) {
		DBusMessageIter e, v, meta;
		const char *key, *text;
		dbus_message_iter_recurse(&dict, &e);
		dbus_message_iter_get_basic(&e, &key);
		if (strcmp(key, "Metadata") != 0) continue;
		dbus_message_iter_next(&e);
		dbus_message_iter_recurse(&e, &v);
		for (dbus_message_iter_recurse(&v, &meta); dbus_message_iter_get_arg_type(&meta) == DBUS_TYPE_DICT_ENTRY;
			 dbus_message_iter_next(&meta)) {
			dbus_message_iter_recurse(&meta, &e);
			dbus_message_iter_get_basic(&e, &key);
			dbus_message_iter_next(&e);
			dbus_message_iter_recurse(&e, &v);
			char *to = strcmp(key, "xesam:title") == 0 ? title : strcmp(key, "xesam:album") == 0 ? album : NULL;
			if (!to) continue;
			dbus_message_iter_get_basic(&v, &text);
			snprintf(to, 256, "%s", text);
		}
	}
	dbus_message_unref(m);
}

/* libdbus aborts the process on a text that is not UTF-8: a long title cut inside a character, a file's name. */
static void test_btstack_player_text(void) {
	char longest[151] = "", cut[128], title[256], album[256];
	for (int i = 0; i < 50; i++) strcat(longest, "\xe3\x81\x82"); /* 3 bytes each: 127 is inside the 43rd */
	bts_real.player_update(longest, "a", "bad\xff.mp3", 1000, true);
	player_texts(title, album);
	CHECK(strlen(title) == 126 && strncmp(title, longest, 126) == 0);
	CHECK(strcmp(album, "bad\xef\xbf\xbd.mp3") == 0);
	/* As bt.c gives it: cut to the same size already. */
	snprintf(cut, sizeof cut, "x%.126s", longest);
	cut[126] = '\0';
	bts_real.player_update(cut, "a", "b", 1000, true);
	player_texts(title, album);
	CHECK(strlen(title) == 124 && strncmp(title, cut, 124) == 0);
	bts_real.player_update("", "", "", 0, false);
}

static void test_btstack_volume_map(void) {
	CHECK(btstack_volume_raw(0) == 0 && btstack_volume_raw(100) == 127 && btstack_volume_raw(50) == 64);
	CHECK(btstack_volume_raw(-5) == 0 && btstack_volume_raw(200) == 127);
	CHECK(btstack_volume_step(127) == 100 && btstack_volume_step(0) == 0);
	bool round_trip = true;
	for (int s = 0; s <= 100; s++) round_trip &= btstack_volume_step(btstack_volume_raw(s)) == s;
	CHECK(round_trip);
}

/* The leftover check reads /proc/<pid>/cmdline: whole arguments only. */
static bool has_arg(const char *const *argv, const char *arg) {
	for (; *argv; argv++)
		if (strcmp(*argv, arg) == 0) return true;
	return false;
}

static void test_bts_receiver_argv(void) {
	const char *argv[BTS_RECEIVER_ARGV];
	bts_receiver_argv(false, argv);
	CHECK(strcmp(argv[0], "/usr/bin/bluealsa") == 0);
	CHECK(has_arg(argv, "a2dp-sink") && has_arg(argv, "a2dp-source") && has_arg(argv, "--a2dp-volume"));
	CHECK(has_arg(argv, "--codec=-LDAC") && has_arg(argv, "--codec=-aptX") && has_arg(argv, "--codec=-aptX-HD"));
	CHECK(has_arg(argv, "--codec=-UAT"));
	bts_receiver_argv(true, argv);
	CHECK(!has_arg(argv, "--codec=-LDAC") && has_arg(argv, "--codec=-aptX"));
}

static void test_bts_cmdline_receiver(void) {
	static const char rx[] = "/usr/bin/bluealsa\0-p\0a2dp-source\0-p\0a2dp-sink\0";
	static const char src[] = "/usr/bin/bluealsa\0-p\0a2dp-source\0--a2dp-volume\0--keep-alive=0\0";
	static const char ish[] = "x\0a2dp-sinkish\0";
	static const char last[] = "x\0a2dp-sink"; /* no NUL after the last argument */
	CHECK(bts_cmdline_receiver(rx, sizeof rx - 1));
	CHECK(!bts_cmdline_receiver(src, sizeof src - 1));
	CHECK(!bts_cmdline_receiver(ish, sizeof ish - 1));
	CHECK(bts_cmdline_receiver(last, sizeof last - 1));
	CHECK(!bts_cmdline_receiver(rx, 20)); /* cut before the sink */
	CHECK(!bts_cmdline_receiver("", 0));
	CHECK(!bts_cmdline_receiver(NULL, 0));
}

/* Our Volume writes in flight: each echo, in order, is ours; anything else is
 * the sender's. */
static void test_bts_echo(void) {
	bts_echo_t e = {0};
	CHECK(!bts_echo_take(&e, 80));
	bts_echo_wrote(&e, 80);
	bts_echo_wrote(&e, 88);
	CHECK(!bts_echo_take(&e, 70)); /* the sender's, between them */
	CHECK(bts_echo_take(&e, 80) && bts_echo_take(&e, 88));
	CHECK(!bts_echo_take(&e, 88) && e.n == 0);
	bts_echo_wrote(&e, 80);
	bts_echo_wrote(&e, 64);
	CHECK(bts_echo_take(&e, 64) && e.n == 0); /* 80's echo never came: forgotten with it */
	for (int i = 0; i < BTS_ECHOES + 3; i++) bts_echo_wrote(&e, i);
	CHECK(e.n == BTS_ECHOES && !bts_echo_take(&e, 0) && bts_echo_take(&e, BTS_ECHOES + 2));
}

/* The pre-pair check: a device bluez lists with an RSSI is in this discovery
 * (bluez sends RSSI changes of 8 dBm or more only). */
static void test_btstack_seen(void) {
	int64_t now = 1000000;
	CHECK(bts_seen_recently(true, -70, 0, now)); /* still, never changed: seen */
	CHECK(bts_seen_recently(true, -70, now - 60000, now));
	CHECK(!bts_seen_recently(true, 0, 0, now)); /* bluez's cache: no RSSI */
	CHECK(bts_seen_recently(true, 0, now - 5000, now)); /* RSSI just dropped */
	CHECK(!bts_seen_recently(true, 0, now - BTS_SEEN_MS, now));
	CHECK(!bts_seen_recently(false, -70, now, now)); /* bluez has no object */
}

static bool leftover_asked;

static bool leftover_found(void) {
	leftover_asked = true;
	return true;
}

static void put_file(const char *path, const char *text) {
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (!f) return;
	fputs(text, f);
	fclose(f);
}

static bool file_is(const char *path, const char *text) {
	char buf[1024];
	FILE *f = fopen(path, "r");
	if (!f) return false;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = '\0';
	return strcmp(buf, text) == 0;
}

/* Every cached [Endpoints] section goes before bluetoothd starts. A newer
 * BlueZ's form (another player's, on the same /usr/data) crashes 5.54 when the
 * device connects; 5.54's own form goes stale when headphones change the codecs
 * they offer (an EarFun after its app's LDAC switch dropped aptX, LastUsed's
 * SEP: 5.54 asks for it anyway and never gets audio). The entries are the R1's:
 * the iPhone's after the compas firmware, the vivo's from 5.54. */
static void test_bts_scrub_endpoints(void) {
	char root[] = "/tmp/r1_btcache_XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	char dir[96], iphone[160], vivo[160], odd[160];
	snprintf(dir, sizeof dir, "%s/02:00:00:00:00:B1", root);
	CHECK(mkdir(dir, 0700) == 0);
	snprintf(dir, sizeof dir, "%s/02:00:00:00:00:B1/cache", root);
	CHECK(mkdir(dir, 0700) == 0);
	snprintf(iphone, sizeof iphone, "%s/02:00:00:00:00:D2", dir);
	snprintf(vivo, sizeof vivo, "%s/02:00:00:00:00:D1", dir);
	snprintf(odd, sizeof odd, "%s/AA:BB:CC:DD:EE:FF", dir);
	put_file(iphone, "[General]\nName=Tester's iPhone\n\n[Endpoints]\n01=00:00:01:211502fa\n"
					 "03=00:02:01:80010483e800\nLastUsed=01:01\n\n[Attributes]\n[1]\n");
	chmod(iphone, 0600);
	put_file(vivo, "[General]\nName=Test Phone 200 Pro\n\n[Endpoints]\n01=00:00:29f50235\n"
				   "02=00:02:800104028488\nLastUsed=01:02\n");
	put_file(odd, "[Endpoints]\n01=00:00:29f5zz35\n"); /* any caps 5.54 can't read */
	CHECK(bts_scrub_endpoints(root) == 3);
	CHECK(file_is(iphone, "[General]\nName=Tester's iPhone\n\n[Attributes]\n[1]\n"));
	struct stat st;
	CHECK(stat(iphone, &st) == 0 && (st.st_mode & 0777) == 0600);
	CHECK(file_is(vivo, "[General]\nName=Test Phone 200 Pro\n\n"));
	CHECK(file_is(odd, ""));
	CHECK(bts_scrub_endpoints(root) == 0);
	CHECK(bts_scrub_endpoints("/nonexistent/r1_btcache") == 0);
	unlink(iphone);
	unlink(vivo);
	unlink(odd);
	rmdir(dir);
	snprintf(dir, sizeof dir, "%s/02:00:00:00:00:B1", root);
	rmdir(dir);
	rmdir(root);
}

/* A crash's receiver bluealsa found at start: a teardown is queued ahead of
 * everything, and it posts nothing; a power-on after it runs as usual. */
static void test_btstack_real_leftover(void) {
	const char *had = getenv("DBUS_SYSTEM_BUS_ADDRESS");
	char saved[256] = "";
	if (had) snprintf(saved, sizeof saved, "%s", had);
	setenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent/koto-system-bus", 1);
	bts_leftover_check = leftover_found;
	leftover_asked = false;
	loop_t *l = loop_create();
	CHECK(btstack_start(l));
	CHECK(leftover_asked);
	bt_event_t ev;
	CHECK(!next_event(l, &ev, 300));
	btstack_power(true);
	CHECK(next_event(l, &ev, 5000) && ev.type == BT_EV_POWER_FAILED && strstr(ev.error, "D-Bus"));
	btstack_stop();
	loop_destroy(l);
	bts_leftover_check = NULL;
	if (had) setenv("DBUS_SYSTEM_BUS_ADDRESS", saved, 1);
	else unsetenv("DBUS_SYSTEM_BUS_ADDRESS");
}

/* The real stack on a host without a system bus fails cleanly. */
static void test_btstack_real_no_bus(void) {
	const char *had = getenv("DBUS_SYSTEM_BUS_ADDRESS");
	char saved[256] = "";
	if (had) snprintf(saved, sizeof saved, "%s", had);
	setenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent/koto-system-bus", 1);
	unsetenv("R1_BT_FAKE");
	loop_t *l = loop_create();
	CHECK(btstack_start(l));
	CHECK(!btstack_fake_script("fail-power"));
	bt_event_t ev;
	btstack_power(true);
	CHECK(next_event(l, &ev, 5000) && ev.type == BT_EV_POWER_FAILED && strstr(ev.error, "D-Bus"));
	btstack_connect(CAR);
	CHECK(next_event(l, &ev, 2000) && ev.type == BT_EV_CONNECT_DONE && !ev.ok);
	btstack_receiver(true); /* the stack is down: it ends at once */
	CHECK(next_event(l, &ev, 2000) && ev.type == BT_EV_RECEIVER && !ev.ok && ev.error[0]);
	btstack_power(false);
	CHECK(next_event(l, &ev, 2000) && ev.type == BT_EV_POWERED && !ev.ok);
	CHECK(btstack_devices(NULL, 0) == 0);
	btstack_stop();
	loop_destroy(l);
	if (had) setenv("DBUS_SYSTEM_BUS_ADDRESS", saved, 1);
	else unsetenv("DBUS_SYSTEM_BUS_ADDRESS");
}

/* The AirPods Pro's battery packet as the R1 read it: left 73 %, right 77 %, the case shut away. */
static const uint8_t AIRPODS_BATTERY[] = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x03, 0x04, 0x01, 0x49, 0x02, 0x01, 0x02,
										  0x01, 0x4d, 0x02, 0x01, 0x08, 0x01, 0x00, 0x04, 0x01};

static void test_aap_parse_battery(void) {
	aap_battery_t b;
	aap_battery_clear(&b);
	CHECK(aap_battery_overall(&b) == -1);
	CHECK(aap_parse_battery(AIRPODS_BATTERY, sizeof AIRPODS_BATTERY, &b));
	CHECK(b.left.level == 73 && !b.left.charging);
	CHECK(b.right.level == 77 && !b.right.charging);
	CHECK(b.kase.level == -1 && b.single.level == -1);
	CHECK(aap_battery_overall(&b) == 73);

	/* The case open and charging, the left bud in it; one bud reported alone. */
	const uint8_t charging[] = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x02, 0x04, 0x01, 0x50, 0x01, 0x01,
								0x08, 0x01, 0x2a, 0x01, 0x01};
	CHECK(aap_parse_battery(charging, sizeof charging, &b));
	CHECK(b.left.level == 80 && b.left.charging);
	CHECK(b.right.level == -1); /* not in this packet: unknown */
	CHECK(b.kase.level == 42 && b.kase.charging);
	CHECK(aap_battery_overall(&b) == 80);

	/* AirPods Max: one battery. */
	const uint8_t single[] = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01, 0x01, 0x01, 0x37, 0x02, 0x01};
	CHECK(aap_parse_battery(single, sizeof single, &b));
	CHECK(b.single.level == 55 && aap_battery_overall(&b) == 55);

	/* Not battery packets, or cut short: *b untouched. */
	const uint8_t ear[] = {0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00};
	CHECK(!aap_parse_battery(ear, sizeof ear, &b));
	CHECK(!aap_parse_battery(AIRPODS_BATTERY, sizeof AIRPODS_BATTERY - 1, &b));
	CHECK(!aap_parse_battery(AIRPODS_BATTERY, 6, &b));
	CHECK(b.single.level == 55);
	/* A level past 100 is no level. */
	uint8_t odd[sizeof AIRPODS_BATTERY];
	memcpy(odd, AIRPODS_BATTERY, sizeof odd);
	odd[9] = 0xff;
	CHECK(aap_parse_battery(odd, sizeof odd, &b));
	CHECK(b.left.level == -1 && aap_battery_overall(&b) == 77);
}

/* A link over a socketpair: hello once writable, the notification request
 * after the device's answer, then battery packets; the peer's close ends it. */
static void test_aap_link(void) {
	int sv[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0, sv) == 0); /* a packet not sent fails, never hangs */
	aap_link_t l;
	aap_link_init(&l);
	CHECK(l.fd == -1 && l.state == AAP_CLOSED);
	aap_link_attach(&l, sv[0]);
	CHECK(aap_link_events(&l) == POLLOUT);
	CHECK(aap_link_ready(&l, POLLOUT) == AAP_IDLE);
	CHECK(aap_link_events(&l) == POLLIN);
	uint8_t buf[64];
	CHECK(read(sv[1], buf, sizeof buf) == (ssize_t)sizeof aap_hello && memcmp(buf, aap_hello, sizeof aap_hello) == 0);

	const uint8_t answer[] = {0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x03, 0x00};
	CHECK(write(sv[1], answer, sizeof answer) == (ssize_t)sizeof answer);
	CHECK(aap_link_ready(&l, POLLIN) == AAP_IDLE);
	CHECK(read(sv[1], buf, sizeof buf) == (ssize_t)sizeof aap_notify && memcmp(buf, aap_notify, sizeof aap_notify) == 0);
	CHECK(l.state == AAP_OPEN);

	CHECK(write(sv[1], AIRPODS_BATTERY, sizeof AIRPODS_BATTERY) == (ssize_t)sizeof AIRPODS_BATTERY);
	CHECK(aap_link_ready(&l, POLLIN) == AAP_BATTERY);
	CHECK(aap_battery_overall(&l.bat) == 73);
	/* The same levels again: nothing changed. */
	CHECK(write(sv[1], AIRPODS_BATTERY, sizeof AIRPODS_BATTERY) == (ssize_t)sizeof AIRPODS_BATTERY);
	CHECK(aap_link_ready(&l, POLLIN) == AAP_IDLE);

	close(sv[1]);
	CHECK(aap_link_ready(&l, POLLIN | POLLHUP) == AAP_GONE);
	aap_link_close(&l);
	CHECK(l.fd == -1 && l.state == AAP_CLOSED && aap_battery_overall(&l.bat) == -1);
}

/* The connect failed: GONE at the first wake. */
static void test_aap_link_refused(void) {
	int sv[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0);
	aap_link_t l;
	aap_link_init(&l);
	aap_link_attach(&l, sv[0]);
	close(sv[1]);
	CHECK(aap_link_ready(&l, POLLOUT | POLLERR | POLLHUP) == AAP_GONE);
	aap_link_close(&l);
}

/* The device's one number: Apple's protocol first, then bluez's Battery1, then HFP's. */
static void test_bts_battery(void) {
	CHECK(bts_battery(-1, -1, -1) == -1);
	CHECK(bts_battery(-1, 40, -1) == 40);
	CHECK(bts_battery(60, 40, -1) == 60);
	CHECK(bts_battery(60, 40, 73) == 73);
	CHECK(bts_hfp_level(255) == -1 && bts_hfp_level(101) == -1);
	CHECK(bts_hfp_level(0) == 0 && bts_hfp_level(100) == 100);
}

/* 5c's bluealsa also runs HFP's audio gateway: headphones send their battery over it. */
static void test_bts_source_argv(void) {
	bool hfp = false;
	for (int i = 1; bts_source_argv[i]; i++) {
		hfp |= strcmp(bts_source_argv[i - 1], "-p") == 0 && strcmp(bts_source_argv[i], "hfp-ag") == 0;
	}
	CHECK(hfp);
}

/* AT commands from the headphones, as bluealsa hands them on (the Galaxy Buds FE's, read on the R1):
 * bluealsa answers its own, koto the rest; AT+BIEV=2,n is the battery. */
static void test_bts_at_answer(void) {
	int bat = -1;
	CHECK(bts_at_answer("AT+CIND?", &bat) == NULL); /* bluealsa's */
	CHECK(bts_at_answer("AT+CMER=3,0,0,1", &bat) == NULL);
	CHECK(bts_at_answer("AT+VGS=8", &bat) == NULL);
	CHECK(bts_at_answer("AT+BIA=0,1,1,1,0,0,0", &bat) == NULL);
	CHECK(bts_at_answer("AT+IPHONEACCEV=1,1,5", &bat) == NULL);
	CHECK(bts_at_answer("AT+XAPL=0000-0000-0100,7", &bat) == NULL);
	CHECK(bts_at_answer("AT+BCC", &bat) == NULL);
	CHECK(bat == -1);
	CHECK(strcmp(bts_at_answer("AT+BIEV=2,99", &bat), "\r\nOK\r\n") == 0 && bat == 99);
	CHECK(strcmp(bts_at_answer("at+biev=2,100", &bat), "\r\nOK\r\n") == 0 && bat == 100);
	CHECK(strcmp(bts_at_answer("AT+BIEV=1,0", &bat), "\r\nOK\r\n") == 0 && bat == 100); /* not the battery */
	CHECK(strcmp(bts_at_answer("AT+BIEV=2,101", &bat), "\r\nERROR\r\n") == 0 && bat == 100);
	CHECK(strcmp(bts_at_answer("AT+BIEV=2", &bat), "\r\nERROR\r\n") == 0);
	/* What bluealsa leaves unanswered gets its ERROR, as with no handler. */
	CHECK(strcmp(bts_at_answer("AT+CCWA=1", &bat), "\r\nERROR\r\n") == 0);
	CHECK(strcmp(bts_at_answer("AT+SAMSUNG=VID,117,PID,40979,BTVER,R400NXXU0AXB1", &bat), "\r\nERROR\r\n") == 0);
	CHECK(strcmp(bts_at_answer("ATD>1;", &bat), "\r\nERROR\r\n") == 0);
	/* HF indicators: the battery (2) is the one we take. */
	CHECK(strcmp(bts_at_answer("AT+BIND=1,2", &bat), "\r\nOK\r\n") == 0);
	CHECK(strcmp(bts_at_answer("AT+BIND=?", &bat), "\r\n+BIND: (2)\r\n\r\nOK\r\n") == 0);
	CHECK(strcmp(bts_at_answer("AT+BIND?", &bat), "\r\n+BIND: 2,1\r\n\r\nOK\r\n") == 0);
	CHECK(strcmp(bts_at_answer("AT+BIND", &bat), "\r\nERROR\r\n") == 0);
	CHECK(bts_at_answer("", &bat) == NULL && bts_at_answer("OK", &bat) == NULL);
	/* CSR's battery (the Bose QC45's AT+CSRSF): we take the battery level only, then 0-9. */
	CHECK(strcmp(bts_at_answer("AT+CSRSF=0,0,0,1,0,0,0", &bat), "\r\n+CSRSF: 0,0,0,1,0,0,0\r\n\r\nOK\r\n") == 0);
	CHECK(strcmp(bts_at_answer("AT+CSRBATT=9", &bat), "\r\nOK\r\n") == 0 && bat == 100);
	CHECK(strcmp(bts_at_answer("AT+CSRBATT=5", &bat), "\r\nOK\r\n") == 0 && bat == 56);
	CHECK(strcmp(bts_at_answer("AT+CSRBATT=0", &bat), "\r\nOK\r\n") == 0 && bat == 0);
	CHECK(strcmp(bts_at_answer("AT+CSRBATT=10", &bat), "\r\nERROR\r\n") == 0 && bat == 0);
}

void run_btstack_tests(void) {
	RUN(test_bts_at_answer);
	RUN(test_aap_parse_battery);
	RUN(test_aap_link);
	RUN(test_aap_link_refused);
	RUN(test_bts_battery);
	RUN(test_bts_source_argv);
	RUN(test_bts_track_duration_update_keeps_title);
	RUN(test_bts_track_updates_present_fields);
	RUN(test_btstack_player_text);
	RUN(test_btstack_volume_map);
	RUN(test_btstack_seen);
	RUN(test_bts_cmdline_receiver);
	RUN(test_bts_receiver_argv);
	RUN(test_bts_echo);
	RUN(test_bts_scrub_endpoints);
	RUN(test_btstack_real_no_bus);
	RUN(test_btstack_real_leftover);
}
