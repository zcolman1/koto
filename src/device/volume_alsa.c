#include <alsa/asoundlib.h>
#include <errno.h>
#include <stdio.h>

#include "src/device/volume.h"

#define MIXER_CARD "hw:0"

/* The card's control device, kept open from the first write: a volume key's
 * repeat and the slider write at every step, and opening it each time walks
 * alsa-lib's configuration. Only the app's thread uses it (volume.h). A write that
 * fails closes it, and is tried once more on a fresh one (the card went and
 * came back, or its driver was loaded again). alsa-lib opens it close-on-exec. */
static snd_ctl_t *mixer;
static snd_ctl_elem_value_t *controls[2]; /* left and right, by name; kept across reopens */

static void mixer_close(void) {
	if (mixer) snd_ctl_close(mixer);
	mixer = NULL;
}

static bool mixer_open(void) {
	if (mixer) return true;
	int err = snd_ctl_open(&mixer, MIXER_CARD, 0);
	if (err >= 0) return true;
	mixer = NULL;
	fprintf(stderr, "volume: open %s: %s\n", MIXER_CARD, snd_strerror(err));
	return false;
}

/* Control i (its index in controls) set to raw: 0, or alsa-lib's error. */
static int write_control(int i, const char *name, int raw) {
	if (!controls[i]) {
		if (snd_ctl_elem_value_malloc(&controls[i]) < 0) {
			controls[i] = NULL;
			return -ENOMEM;
		}
		snd_ctl_elem_value_set_interface(controls[i], SND_CTL_ELEM_IFACE_MIXER);
		snd_ctl_elem_value_set_name(controls[i], name);
	}
	snd_ctl_elem_value_set_integer(controls[i], 0, raw);
	int err = snd_ctl_elem_write(mixer, controls[i]);
	return err < 0 ? err : 0;
}

static bool write_raw(int raw) {
	static const char *const names[2] = {"Left Playback Volume", "Right Playback Volume"};
	int err[2] = {0, 0};
	for (int attempt = 0; attempt < 2; attempt++) {
		bool kept = mixer != NULL;
		if (!mixer_open()) return false;
		/* Write both even if the first fails, so a half-working card still moves. */
		for (int i = 0; i < 2; i++) err[i] = write_control(i, names[i], raw);
		if (!err[0] && !err[1]) return true;
		mixer_close();
		if (!kept) break; /* it was a fresh one */
	}
	for (int i = 0; i < 2; i++)
		if (err[i]) fprintf(stderr, "volume: write '%s': %s\n", names[i], snd_strerror(err[i]));
	return false;
}

bool volume_set(int percent) {
	return write_raw(volume_raw_for(percent));
}

bool volume_reapply(void) {
	int raw = volume_raw_again();
	return raw < 0 || write_raw(raw);
}
