/* R1_PROFILE=<file>: a sampling profiler for the R1 (no perf there). A SIGPROF every 1 ms of the
 * process's CPU time records the interrupted program counter, the thread (UI or other) and the
 * UI's frame phase (prof_phase: display.c sets it); SIGUSR2 writes the samples to <file> as text
 * lines "<phase> <ui 0|1> <pc hex>" and starts over. Map the pcs with addr2line/nm on the unstripped
 * binary (tools/perf/profsum.py). Target only; nothing runs unless the variable is set. */
#include "src/device/prof.h"

#if defined(R1_TARGET)
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

volatile int prof_phase;

#define MAX_SAMPLES 400000
static uint32_t *samples; /* pc */
static uint8_t *tags;     /* phase << 1 | ui */
static volatile unsigned n_samples;
static volatile int dump_due;
static pid_t ui_tid;
static const char *out_path;

static void on_prof(int sig, siginfo_t *si, void *uc_) {
	(void)sig;
	(void)si;
	ucontext_t *uc = uc_;
	unsigned n = n_samples;
	if (n >= MAX_SAMPLES) return;
	samples[n] = (uint32_t)uc->uc_mcontext.pc;
	bool ui = (pid_t)syscall(SYS_gettid) == ui_tid;
	tags[n] = (uint8_t)((prof_phase & 0x7f) << 1 | (ui ? 1 : 0));
	n_samples = n + 1;
}

static void on_usr2(int sig) {
	(void)sig;
	dump_due = 1;
}

void prof_start(void) {
	out_path = getenv("R1_PROFILE");
	if (!out_path || !*out_path) return;
	samples = malloc(MAX_SAMPLES * sizeof *samples);
	tags = malloc(MAX_SAMPLES);
	if (!samples || !tags) return;
	ui_tid = (pid_t)syscall(SYS_gettid);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_prof;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigaction(SIGPROF, &sa, NULL);
	signal(SIGUSR2, on_usr2);
	struct itimerval it = {{0, 1000}, {0, 1000}};
	setitimer(ITIMER_PROF, &it, NULL);
	printf("prof: on, SIGUSR2 writes %s\n", out_path);
}

void prof_poll(void) {
	if (!dump_due) return;
	dump_due = 0;
	FILE *f = fopen(out_path, "w");
	if (!f) return;
	unsigned n = n_samples;
	for (unsigned i = 0; i < n; i++) fprintf(f, "%d %d %x\n", tags[i] >> 1, tags[i] & 1, samples[i]);
	fclose(f);
	n_samples = 0;
	printf("prof: %u samples written\n", n);
}
#else
volatile int prof_phase;
void prof_start(void) {}
void prof_poll(void) {}
#endif
