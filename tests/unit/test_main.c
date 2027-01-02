#include "src/app/corewait.h"
#include "test.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int test_failures;
int test_count;

void run_ratemeter_tests(void);
void run_msgq_tests(void);
void run_loop_tests(void);
void run_pcm_tests(void);
void run_resample_tests(void);
void run_decoder_tests(void);
void run_mp4_tests(void);
void run_aac_tests(void);
void run_adts_tests(void);
void run_dsd_tests(void);
void run_ogg_tests(void);
void run_alac_tests(void);
void run_playqueue_tests(void);
void run_xfade_tests(void);
void run_ambient_tests(void);
void run_engine_tests(void);
void run_output_bt_tests(void);
void run_output_alsa_tests(void);
void run_volume_tests(void);
void run_keys_tests(void);
void run_touchpanel_tests(void);
void run_folder_tests(void);
void run_evrate_tests(void);
void run_state_tests(void);
void run_playpoint_tests(void);
void run_playcount_tests(void);
void run_listen_tests(void);
void run_utf8_tests(void);
void run_tags_tests(void);
void run_text_tests(void);
void run_library_tests(void);
void run_scan_tests(void);
void run_ui_pure_tests(void);
void run_kbdlogic_tests(void);
void run_vlist_tests(void);
void run_display_tests(void);
void run_nighttint_tests(void);
void run_closering_tests(void);
void run_thumb_tests(void);
void run_thumb_png_tests(void);
void run_prefs_tests(void);
void run_sound_tests(void);
void run_eqstore_tests(void);
void run_swipe_tests(void);
void run_nav_tests(void);
void run_userdata_tests(void);
void run_bookmark_tests(void);
void run_dirlist_tests(void);
void run_fname_tests(void);
void run_folderpath_tests(void);
void run_m3u_tests(void);
void run_lrc_tests(void);
void run_plfile_tests(void);
void run_search_tests(void);
void run_dsp_tests(void);
void run_dsp_fixed_tests(void);
void run_standby_tests(void);
void run_btpolicy_tests(void);
void run_wpactrl_tests(void);
void run_clicks_tests(void);
void run_keyrepeat_tests(void);
void run_keybind_tests(void);
void run_device_tests(void);
void run_clock_tests(void);
void run_zones_tests(void);
void run_fsutil_tests(void);
void run_logcap_tests(void);
void run_uptcheck_tests(void);
void run_storage_tests(void);
void run_hidkeys_tests(void);
void run_sysrules_tests(void);
void run_palette_tests(void);
void run_locklogic_tests(void);
void run_recaplogic_tests(void);
void run_recapplay_tests(void);
void run_cptiles_tests(void);
void run_style_tests(void);
void run_spproto_tests(void);
void run_spstream_tests(void);
void run_spotify_tests(void);
void run_night_tests(void);
void run_book_tests(void);
void run_sleeptimer_tests(void);
void run_btdbus_tests(void);
void run_btstack_tests(void);
void run_wifistack_tests(void);
void run_dacpump_tests(void);
void run_btsink_tests(void);
void run_btdacvol_tests(void);
void run_otgnak_tests(void);
void run_lsend_tests(void);
void run_lstext_tests(void);
void run_helperjson_tests(void);
void run_nptext_tests(void);
void run_nightset_tests(void);
void run_wavhdr_tests(void);
void run_aiffhdr_tests(void);
void run_backdrop_tests(void);
void run_flowdraw_tests(void);
void run_focus_tests(void);
void run_libshuffle_tests(void);
void run_fileop_tests(void);
void run_filemove_tests(void);
void run_podlogic_tests(void);
void run_lastfmlogic_tests(void);
void run_updlogic_tests(void);
void run_radiologic_tests(void);
void run_radiostream_tests(void);
void run_amblogic_tests(void);
void run_recapsnd_tests(void);
void run_lang_tests(void);

#define OWED_MAX_NS 2000000000LL

int64_t test_now_ms(void) {
	static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
	static int64_t wall, now, owed; /* ns */
	struct timespec ts;
	pthread_mutex_lock(&mu);
	clock_gettime(CLOCK_MONOTONIC, &ts);
	int64_t t = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
	if (t - wall >= 1000000) { /* the /proc walk once a ms at most */
		int64_t waited = (int64_t)corewait_since(0, NULL), passed = wall ? t - wall : 0;
		/* The kernel counts a wait once it is over, so one may be longer than what has passed since the last look:
		 * the clock stands still for the rest of it. Never back, and never for long: several threads may have
		 * waited at once. */
		owed += waited;
		if (owed > OWED_MAX_NS + passed) owed = OWED_MAX_NS + passed;
		int64_t off = owed < passed ? owed : passed;
		owed -= off;
		if (wall) now += passed - off;
		else owed = 0;
		wall = t;
	}
	t = now / 1000000;
	pthread_mutex_unlock(&mu);
	return t;
}

void test_sleep_ms(int64_t ms) {
	int64_t end = test_now_ms() + ms;
	for (int64_t left = ms; left > 0; left = end - test_now_ms()) {
		struct timespec ts = {left / 1000, (long)(left % 1000) * 1000000L};
		nanosleep(&ts, NULL);
	}
}

/* The suites in the order they print. */
static const struct {
	const char *name;
	void (*run)(void);
} suites[] = {
	/* Longest suites first so parallel runs finish without a late tail. */
	{"engine", run_engine_tests},
	{"wifistack", run_wifistack_tests},
	{"library", run_library_tests},
	{"scan", run_scan_tests},
	{"decoder", run_decoder_tests},
	{"ogg", run_ogg_tests},
	{"dsp", run_dsp_tests},
	{"dsp_fixed", run_dsp_fixed_tests},
	{"backdrop", run_backdrop_tests},
	{"thumb_png", run_thumb_png_tests},
	{"thumb", run_thumb_tests},
	{"userdata", run_userdata_tests},
	{"btstack", run_btstack_tests},
	{"ambient", run_ambient_tests},
	{"spstream", run_spstream_tests},
	{"radiostream", run_radiostream_tests},
	{"mp4", run_mp4_tests},
	{"plfile", run_plfile_tests},
	{"storage", run_storage_tests},
	{"uptcheck", run_uptcheck_tests},
	{"evrate", run_evrate_tests},
	{"ratemeter", run_ratemeter_tests},
	{"msgq", run_msgq_tests},
	{"loop", run_loop_tests},
	{"pcm", run_pcm_tests},
	{"resample", run_resample_tests},
	{"aac", run_aac_tests},
	{"adts", run_adts_tests},
	{"dsd", run_dsd_tests},
	{"alac", run_alac_tests},
	{"playqueue", run_playqueue_tests},
	{"xfade", run_xfade_tests},
	{"output_bt", run_output_bt_tests},
	{"output_alsa", run_output_alsa_tests},
	{"volume", run_volume_tests},
	{"keys", run_keys_tests},
	{"touchpanel", run_touchpanel_tests},
	{"folder", run_folder_tests},
	{"state", run_state_tests},
	{"playpoint", run_playpoint_tests},
	{"playcount", run_playcount_tests},
	{"listen", run_listen_tests},
	{"utf8", run_utf8_tests},
	{"tags", run_tags_tests},
	{"text", run_text_tests},
	{"ui_pure", run_ui_pure_tests},
	{"kbdlogic", run_kbdlogic_tests},
	{"vlist", run_vlist_tests},
	{"display", run_display_tests},
	{"nighttint", run_nighttint_tests},
	{"closering", run_closering_tests},
	{"prefs", run_prefs_tests},
	{"sound", run_sound_tests},
	{"eqstore", run_eqstore_tests},
	{"swipe", run_swipe_tests},
	{"nav", run_nav_tests},
	{"bookmark", run_bookmark_tests},
	{"book", run_book_tests},
	{"sleeptimer", run_sleeptimer_tests},
	{"dirlist", run_dirlist_tests},
	{"fname", run_fname_tests},
	{"folderpath", run_folderpath_tests},
	{"m3u", run_m3u_tests},
	{"lrc", run_lrc_tests},
	{"search", run_search_tests},
	{"standby", run_standby_tests},
	{"btpolicy", run_btpolicy_tests},
	{"wpactrl", run_wpactrl_tests},
	{"clicks", run_clicks_tests},
	{"keyrepeat", run_keyrepeat_tests},
	{"keybind", run_keybind_tests},
	{"device", run_device_tests},
	{"clock", run_clock_tests},
	{"zones", run_zones_tests},
	{"fsutil", run_fsutil_tests},
	{"logcap", run_logcap_tests},
	{"hidkeys", run_hidkeys_tests},
	{"sysrules", run_sysrules_tests},
	{"palette", run_palette_tests},
	{"locklogic", run_locklogic_tests},
	{"recaplogic", run_recaplogic_tests},
	{"recapplay", run_recapplay_tests},
	{"cptiles", run_cptiles_tests},
	{"style", run_style_tests},
	{"btdbus", run_btdbus_tests},
	{"dacpump", run_dacpump_tests},
	{"btsink", run_btsink_tests},
	{"btdacvol", run_btdacvol_tests},
	{"otgnak", run_otgnak_tests},
	{"spproto", run_spproto_tests},
	{"spotify", run_spotify_tests},
	{"lsend", run_lsend_tests},
	{"lstext", run_lstext_tests},
	{"helperjson", run_helperjson_tests},
	{"nptext", run_nptext_tests},
	{"nightset", run_nightset_tests},
	{"wavhdr", run_wavhdr_tests},
	{"aiffhdr", run_aiffhdr_tests},
	{"night", run_night_tests},
	{"flowdraw", run_flowdraw_tests},
	{"focus", run_focus_tests},
	{"libshuffle", run_libshuffle_tests},
	{"fileop", run_fileop_tests},
	{"filemove", run_filemove_tests},
	{"podlogic", run_podlogic_tests},
	{"lastfmlogic", run_lastfmlogic_tests},
	{"updlogic", run_updlogic_tests},
	{"radiologic", run_radiologic_tests},
	{"amblogic", run_amblogic_tests},
	{"recapsnd", run_recapsnd_tests},
	{"lang", run_lang_tests},
};
#define NSUITES (sizeof suites / sizeof suites[0])

/* A suite running in its own process: its output goes to a file, printed whole when it ends, and its two counts come
 * back on a pipe. */
typedef struct {
	pid_t pid;
	FILE *out;
	int counts;
	size_t suite;
} child_t;

static bool wanted(size_t k, int argc, char **argv) {
	if (argc < 2) return true;
	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], suites[k].name) == 0) return true;
	return false;
}

#define COUNTS_FD 100 /* a suite process writes its counts here */

static bool start(child_t *c, size_t k) {
	int fds[2];
	FILE *out = tmpfile();
	if (!out || pipe(fds) < 0) return false;
	fflush(stdout);
	fflush(stderr);
	pid_t pid = fork();
	if (pid < 0) return false;
	if (pid == 0) {
		dup2(fileno(out), 1);
		dup2(fileno(out), 2);
		/* The counts go up high, and everything else above stderr is closed: the files and pipes of the
		 * suites running beside this one are inherited, and a suite's next fd must not depend on them. */
		int counts = fcntl(fds[1], F_DUPFD, COUNTS_FD);
		for (int fd = 3; fd < COUNTS_FD; fd++) close(fd);
		test_count = test_failures = 0; /* the parent's sums so far are not this suite's */
		suites[k].run();
		fflush(stdout);
		fflush(stderr);
		int n[2] = {test_count, test_failures};
		ssize_t w = write(counts, n, sizeof n);
		_exit(w == (ssize_t)sizeof n ? 0 : 1);
	}
	close(fds[1]);
	*c = (child_t){pid, out, fds[0], k};
	return true;
}

static void finish(child_t *c, int status) {
	int n[2] = {0, 0};
	bool counted = read(c->counts, n, sizeof n) == (ssize_t)sizeof n;
	close(c->counts);
	rewind(c->out);
	char buf[4096];
	size_t got;
	while ((got = fread(buf, 1, sizeof buf, c->out)) > 0) fwrite(buf, 1, got, stdout);
	fclose(c->out);
	test_count += n[0];
	test_failures += n[1];
	if (!counted || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		if (WIFSIGNALED(status)) printf("%s: the suite died (signal %d)\n", suites[c->suite].name, WTERMSIG(status));
		else printf("%s: the suite ended without its counts\n", suites[c->suite].name);
		test_failures++;
	}
	fflush(stdout);
}

/* ./unit_tests [suite...]: every suite, or the named ones (run_<name>_tests). They run in parallel processes, as
 * many as R1_TEST_JOBS (default: the cores); R1_TEST_JOBS=1 runs them one by one in this process. */
int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		size_t k = 0;
		while (k < NSUITES && strcmp(argv[i], suites[k].name) != 0) k++;
		if (k == NSUITES) {
			fprintf(stderr, "unit_tests: no suite %s\n", argv[i]);
			return 2;
		}
	}
	const char *env = getenv("R1_TEST_JOBS");
	long jobs = env ? strtol(env, NULL, 10) : sysconf(_SC_NPROCESSORS_ONLN);
	if (jobs < 1) jobs = 1;
	if (jobs == 1) {
		for (size_t k = 0; k < NSUITES; k++)
			if (wanted(k, argc, argv)) suites[k].run();
	} else {
		child_t run[64];
		size_t nrun = 0, next = 0;
		if (jobs > 64) jobs = 64;
		for (;;) {
			while (next < NSUITES && nrun < (size_t)jobs) {
				if (wanted(next, argc, argv)) {
					if (!start(&run[nrun], next)) {
						perror("unit_tests: fork");
						return 2;
					}
					nrun++;
				}
				next++;
			}
			if (nrun == 0) break;
			int status;
			pid_t pid = wait(&status);
			if (pid < 0) {
				perror("unit_tests: wait");
				return 2;
			}
			for (size_t i = 0; i < nrun; i++)
				if (run[i].pid == pid) {
					finish(&run[i], status);
					run[i] = run[--nrun];
					break;
				}
		}
	}
	printf("%d tests, %d failures\n", test_count, test_failures);
	return test_failures ? 1 : 0;
}
