/* podcasts.h for the unit tests, which link the UI without the app: the podcast pages call these, and nothing in the
 * tests opens those pages. Each does nothing, or refuses. */
#include "src/app/podcasts.h"

void pod_start(loop_t *loop, userdata_t *ud, const char *work_dir) {
	(void)loop;
	(void)ud;
	(void)work_dir;
}

void pod_shutdown(void) {
}

void pod_wifi_touched(void) {
}

void pod_covers_made(void) {
}

void pod_search(const char *words) {
	(void)words;
}

size_t pod_results(const pod_result_t **out) {
	if (out) *out = NULL;
	return 0;
}

bool pod_search_ok(void) {
	return false;
}

unsigned pod_results_version(void) {
	return 0;
}

bool pod_subscribing(const char *feed) {
	(void)feed;
	return false;
}

void pod_subscribe(const char *feed) {
	(void)feed;
}

bool pod_show_of(const char *feed, int64_t *id) {
	(void)feed;
	(void)id;
	return false;
}

void pod_preview(const char *feed) {
	(void)feed;
}

pod_preview_state_t pod_preview_get(const char *feed, pod_preview_t *out) {
	(void)feed;
	(void)out;
	return POD_PREVIEW_NONE;
}

void pod_preview_drop(void) {
}

void pod_refresh(void) {
}

void pod_import(const char *opml_path) {
	(void)opml_path;
}

bool pod_download(int64_t episode) {
	(void)episode;
	return false;
}

void pod_cancel(int64_t episode) {
	(void)episode;
}

bool pod_downloading(int64_t episode, uint64_t *have, uint64_t *total) {
	(void)episode;
	if (have) *have = 0;
	if (total) *total = 0;
	return false;
}

bool pod_delete_download(int64_t episode) {
	(void)episode;
	return false;
}

bool pod_unsubscribe(int64_t show, bool delete_files) {
	(void)show;
	(void)delete_files;
	return false;
}

size_t pod_opml_files(char (**paths)[512]) {
	if (paths) *paths = NULL;
	return 0;
}

pod_busy_t pod_busy(int *i, int *n) {
	if (i) *i = 0;
	if (n) *n = 0;
	return POD_IDLE;
}

void pod_listen(void (*changed)(void)) {
	(void)changed;
}
