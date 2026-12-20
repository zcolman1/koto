#include "src/ui/searchjob.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct searchjob {
	library_t *lib; /* the thread's, but for library_interrupt */
	pthread_t thread;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	char want[LIB_SEARCH_MAX_BYTES + 1]; /* the newest request */
	uint64_t wanted, answered; /* requests made, and the number of the last one answered */
	bool running, stop;
	lib_search_t *work, *result; /* the thread's, and the last answer's (swapped) */
	char result_text[LIB_SEARCH_MAX_BYTES + 1];
	bool result_ok, result_new;
};

static void *search_thread(void *arg) {
	searchjob_t *j = arg;
	char text[sizeof j->want];
	pthread_mutex_lock(&j->mu);
	while (!j->stop) {
		if (j->answered == j->wanted) {
			pthread_cond_wait(&j->cv, &j->mu);
			continue;
		}
		uint64_t asked = j->wanted;
		memcpy(text, j->want, sizeof text);
		j->running = true;
		pthread_mutex_unlock(&j->mu);
		bool ok = library_search(j->lib, text, j->work);
		pthread_mutex_lock(&j->mu);
		j->running = false;
		j->answered = asked;
		if (asked == j->wanted) { /* else a newer one is waiting: this answer is nobody's */
			lib_search_t *done = j->work;
			j->work = j->result;
			j->result = done;
			memcpy(j->result_text, text, sizeof text);
			j->result_ok = ok;
			j->result_new = true;
		}
	}
	pthread_mutex_unlock(&j->mu);
	return NULL;
}

searchjob_t *searchjob_create(library_t *reader) {
	if (!reader) return NULL;
	searchjob_t *j = calloc(1, sizeof *j);
	if (j) {
		j->work = malloc(sizeof *j->work);
		j->result = malloc(sizeof *j->result);
	}
	if (j && j->work && j->result) {
		j->lib = reader;
		pthread_mutex_init(&j->mu, NULL);
		pthread_cond_init(&j->cv, NULL);
		if (pthread_create(&j->thread, NULL, search_thread, j) == 0) return j;
		pthread_mutex_destroy(&j->mu);
		pthread_cond_destroy(&j->cv);
	}
	if (j) {
		free(j->work);
		free(j->result);
	}
	free(j);
	library_close(reader);
	return NULL;
}

void searchjob_request(searchjob_t *j, const char *text) {
	pthread_mutex_lock(&j->mu);
	snprintf(j->want, sizeof j->want, "%s", text);
	j->wanted++;
	j->result_new = false;
	if (j->running) library_interrupt(j->lib);
	pthread_cond_signal(&j->cv);
	pthread_mutex_unlock(&j->mu);
}

bool searchjob_take(searchjob_t *j, lib_search_t *out, char *text, size_t cap, bool *ok) {
	pthread_mutex_lock(&j->mu);
	bool have = j->result_new;
	if (have) {
		*out = *j->result;
		snprintf(text, cap, "%s", j->result_text);
		*ok = j->result_ok;
		j->result_new = false;
	}
	pthread_mutex_unlock(&j->mu);
	return have;
}

bool searchjob_busy(searchjob_t *j) {
	pthread_mutex_lock(&j->mu);
	bool busy = j->answered != j->wanted || j->result_new;
	pthread_mutex_unlock(&j->mu);
	return busy;
}

void searchjob_destroy(searchjob_t *j) {
	if (!j) return;
	pthread_mutex_lock(&j->mu);
	j->stop = true;
	if (j->running) library_interrupt(j->lib);
	pthread_cond_signal(&j->cv);
	pthread_mutex_unlock(&j->mu);
	pthread_join(j->thread, NULL);
	pthread_mutex_destroy(&j->mu);
	pthread_cond_destroy(&j->cv);
	library_close(j->lib);
	free(j->work);
	free(j->result);
	free(j);
}
