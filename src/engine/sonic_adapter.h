#ifndef R1_ENGINE_SONIC_ADAPTER_H
#define R1_ENGINE_SONIC_ADAPTER_H

#include "third_party/sonic/sonic.h"

/* What sonic's API does not say about a stream, read from its own state by
 * sonic_adapter.c, the translation unit that compiles sonic.c.
 *
 * Input frames written to the stream that it has made no output from yet. */
int sonic_adapter_held_input(sonicStream stream);

#endif
