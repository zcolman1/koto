/* r1touch: replays scripted touches (and keys) into the R1's input devices, for repeatable
 * frame-log runs (R1_FRAMELOG=1) with and without music. Writes to an evdev node inject the
 * events to every reader, timestamped at the write, so touchpanel.c sees them as the panel's.
 *
 *   r1touch <script>     one command a line ('-' reads stdin); '#' starts a comment
 *     tap X Y                    press 60-76 ms (a refresh's worth at random: a fixed hold stays in step with the panel), lift
 *     hold X Y MS                press at X Y for MS ms (long-press context sheets), then lift
 *     drag X0 Y0 X1 Y1 MS        press, move linearly over MS at the panel's report rate, hold ~60 ms, lift
 *     flick X0 Y0 X1 Y1 MS       the same with no hold before the lift (the list is thrown)
 *     sdrag X0 Y0 X1 Y1 MS       smooth ease-in-out drag (cubic smoothstep), hold ~60 ms, lift
 *     sflick X0 Y0 X1 Y1 MS      accelerating flick (starts cleanly past scroll lock, builds speed to lift)
 *     key CODE                   press and release a key (linux/input-event-codes.h number) on the
 *                                first device that has it (164 = KEY_PLAYPAUSE)
 *     sleep MS
 *     mark TEXT                  prints "mark <CLOCK_MONOTONIC ms> <ms since start> TEXT" to stdout
 *                                (the frame log's times are CLOCK_MONOTONIC too, from its t0 line)
 *     repeat N ... end           the lines between, N times (one level)
 *     p MS X Y                   a recorded stroke's report, MS ms after its press (MS 0 is the press:
 *                                a new stroke); a frame log's T lines turned into these replay real drags
 *     up MS                      the stroke's lift, MS ms after its press
 * Touch device: R1_TOUCH_DEV (default /dev/input/event1, hyn_ts). Drags report every 21.7 ms, the
 * stock driver's rate; R1_TOUCH_REPORT_US sets another (10900 for the driver that passes on every
 * panel frame). R1_TOUCH_SEED sets the PRNG seed for deterministic tap hold jitter across runs. */
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static long report_ns = 21700000L; /* the stock driver reports ~46 times a second */

static int tfd = -1;
static struct timespec t_start;

static double ms_since(const struct timespec *a) {
	struct timespec n;
	clock_gettime(CLOCK_MONOTONIC, &n);
	return (n.tv_sec - a->tv_sec) * 1e3 + (n.tv_nsec - a->tv_nsec) / 1e6;
}

static void emit(int fd, int type, int code, int value) {
	struct input_event ev;
	memset(&ev, 0, sizeof ev);
	ev.type = (unsigned short)type;
	ev.code = (unsigned short)code;
	ev.value = value;
	if (write(fd, &ev, sizeof ev) != (ssize_t)sizeof ev) perror("r1touch: write");
}

static int tracking = 100;

static void report(int x, int y, int first) {
	emit(tfd, EV_ABS, ABS_MT_SLOT, 0);
	if (first) emit(tfd, EV_ABS, ABS_MT_TRACKING_ID, tracking++);
	emit(tfd, EV_ABS, ABS_MT_POSITION_X, x);
	emit(tfd, EV_ABS, ABS_MT_POSITION_Y, y);
	if (first) emit(tfd, EV_KEY, BTN_TOUCH, 1);
	emit(tfd, EV_SYN, SYN_REPORT, 0);
}

static void lift(void) {
	emit(tfd, EV_ABS, ABS_MT_SLOT, 0);
	emit(tfd, EV_ABS, ABS_MT_TRACKING_ID, -1);
	emit(tfd, EV_KEY, BTN_TOUCH, 0);
	emit(tfd, EV_SYN, SYN_REPORT, 0);
}

static void tick(struct timespec *at) {
	at->tv_nsec += report_ns;
	while (at->tv_nsec >= 1000000000L) {
		at->tv_nsec -= 1000000000L;
		at->tv_sec++;
	}
	clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, at, NULL);
}

static void sleep_ms(long ms) {
	struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
	nanosleep(&ts, NULL);
}

enum { CURVE_LINEAR = 0, CURVE_SMOOTH = 1, CURVE_ACCEL = 2 };

static double curve_eval(int curve, double u) {
	if (curve == CURVE_SMOOTH) return u * u * (3.0 - 2.0 * u);
	if (curve == CURVE_ACCEL) return 0.35 * u + 0.65 * u * u;
	return u;
}

static void drag(int x0, int y0, int x1, int y1, int ms, int hold, int curve) {
	struct timespec at;
	clock_gettime(CLOCK_MONOTONIC, &at);
	int n = (int)((long)ms * 1000000L / report_ns);
	if (n < 1) n = 1;
	report(x0, y0, 1);
	for (int i = 1; i <= n; i++) {
		tick(&at);
		double f = curve_eval(curve, (double)i / (double)n);
		int x = x0 + (int)((x1 - x0) * f + (x1 >= x0 ? 0.5 : -0.5));
		int y = y0 + (int)((y1 - y0) * f + (y1 >= y0 ? 0.5 : -0.5));
		report(x, y, 0);
	}
	if (hold) {
		int hold_ticks = (int)(60000000L / report_ns);
		if (hold_ticks < 2) hold_ticks = 2;
		for (int i = 0; i < hold_ticks; i++) {
			tick(&at);
			report(x1, y1, 0);
		}
	}
	tick(&at);
	lift();
}

static struct timespec stroke_t0;

static void at_stroke_ms(double ms) {
	struct timespec at = stroke_t0;
	long ns = (long)(ms * 1e6);
	at.tv_sec += ns / 1000000000L;
	at.tv_nsec += ns % 1000000000L;
	if (at.tv_nsec >= 1000000000L) {
		at.tv_nsec -= 1000000000L;
		at.tv_sec++;
	}
	clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL);
}

static void key(int code) {
	for (int i = 0; i < 8; i++) {
		char path[32];
		snprintf(path, sizeof path, "/dev/input/event%d", i);
		int fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0) continue;
		unsigned char bits[KEY_MAX / 8 + 1];
		memset(bits, 0, sizeof bits);
		if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof bits), bits) >= 0 && (bits[code / 8] >> (code % 8)) & 1) {
			emit(fd, EV_KEY, code, 1);
			emit(fd, EV_SYN, SYN_REPORT, 0);
			sleep_ms(80);
			emit(fd, EV_KEY, code, 0);
			emit(fd, EV_SYN, SYN_REPORT, 0);
			close(fd);
			return;
		}
		close(fd);
	}
	fprintf(stderr, "r1touch: no device has key %d\n", code);
}

static int run_line(const char *l) {
	int a, b, c, d, e;
	double ms;
	char text[200];
	if (sscanf(l, "p %lf %d %d", &ms, &a, &b) == 3) {
		if (ms <= 0) clock_gettime(CLOCK_MONOTONIC, &stroke_t0);
		else at_stroke_ms(ms);
		report(a, b, ms <= 0);
	} else if (sscanf(l, "up %lf", &ms) == 1) {
		at_stroke_ms(ms);
		lift();
	} else if (sscanf(l, "tap %d %d", &a, &b) == 2) {
		report(a, b, 1);
		sleep_ms(60 + rand() % 17);
		lift();
	} else if (sscanf(l, "hold %d %d %d", &a, &b, &c) == 3) {
		report(a, b, 1);
		sleep_ms(c);
		lift();
	} else if (sscanf(l, "drag %d %d %d %d %d", &a, &b, &c, &d, &e) == 5) {
		drag(a, b, c, d, e, 1, CURVE_LINEAR);
	} else if (sscanf(l, "flick %d %d %d %d %d", &a, &b, &c, &d, &e) == 5) {
		drag(a, b, c, d, e, 0, CURVE_LINEAR);
	} else if (sscanf(l, "sdrag %d %d %d %d %d", &a, &b, &c, &d, &e) == 5) {
		drag(a, b, c, d, e, 1, CURVE_SMOOTH);
	} else if (sscanf(l, "sflick %d %d %d %d %d", &a, &b, &c, &d, &e) == 5) {
		drag(a, b, c, d, e, 0, CURVE_ACCEL);
	} else if (sscanf(l, "key %d", &a) == 1) {
		key(a);
	} else if (sscanf(l, "sleep %d", &a) == 1) {
		sleep_ms(a);
	} else if (sscanf(l, "mark %199[^\n]", text) == 1) {
		struct timespec n;
		clock_gettime(CLOCK_MONOTONIC, &n);
		printf("mark %.1f %.1f %s\n", n.tv_sec * 1e3 + n.tv_nsec / 1e6, ms_since(&t_start), text);
		fflush(stdout);
	} else {
		return 0;
	}
	return 1;
}

int main(int argc, char **argv) {
	const char *seed = getenv("R1_TOUCH_SEED");
	srand(seed && *seed ? (unsigned)strtoul(seed, NULL, 10) : (unsigned)time(NULL));
	if (argc != 2) {
		fprintf(stderr, "usage: r1touch <script|->\n");
		return 2;
	}
	FILE *f = strcmp(argv[1], "-") ? fopen(argv[1], "r") : stdin;
	if (!f) {
		perror(argv[1]);
		return 1;
	}
	const char *rate = getenv("R1_TOUCH_REPORT_US");
	if (rate && atol(rate) >= 1000) report_ns = atol(rate) * 1000L;
	const char *dev = getenv("R1_TOUCH_DEV");
	tfd = open(dev ? dev : "/dev/input/event1", O_WRONLY | O_CLOEXEC);
	if (tfd < 0) {
		perror("r1touch: touch device");
		return 1;
	}
	static char *lines[32768]; /* a replayed recording runs to thousands of reports */
	int n = 0;
	char buf[256];
	while (n < (int)(sizeof lines / sizeof *lines) && fgets(buf, sizeof buf, f)) {
		char *s = buf;
		while (*s == ' ' || *s == '\t') s++;
		char *hash = strchr(s, '#');
		if (hash) *hash = 0;
		size_t len = strlen(s);
		while (len && (s[len - 1] == '\n' || s[len - 1] == ' ' || s[len - 1] == '\r')) s[--len] = 0;
		if (len) lines[n++] = strdup(s);
	}
	clock_gettime(CLOCK_MONOTONIC, &t_start);
	for (int i = 0; i < n; i++) {
		int times;
		if (sscanf(lines[i], "repeat %d", &times) == 1) {
			int end = i + 1;
			while (end < n && strcmp(lines[end], "end")) end++;
			for (int r = 0; r < times; r++)
				for (int j = i + 1; j < end; j++)
					if (!run_line(lines[j])) fprintf(stderr, "r1touch: cannot read \"%s\"\n", lines[j]);
			i = end;
		} else if (!run_line(lines[i])) {
			fprintf(stderr, "r1touch: cannot read \"%s\"\n", lines[i]);
		}
	}
	return 0;
}
