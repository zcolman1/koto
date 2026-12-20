/* sonic, the vendored speed stage (third_party/sonic, with the local patch its
 * VERSION file records), is compiled here rather than on its own, so that the
 * DSP can read what its stream holds without the stream's layout being copied
 * anywhere: this file sees the struct because it is the same translation unit.
 * Built like the other vendored code, without -Wall -Wextra. */
#include "third_party/sonic/sonic.c"

#include "src/engine/sonic_adapter.h"

int sonic_adapter_held_input(sonicStream stream) {
	return stream->numInputSamples;
}
