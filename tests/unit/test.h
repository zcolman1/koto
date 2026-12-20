#ifndef R1_TEST_H
#define R1_TEST_H

#include <stdio.h>

extern int test_failures;
extern int test_count;

#define CHECK(cond)                                                          \
	do {                                                                     \
		if (!(cond)) {                                                       \
			fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
					#cond);                                                  \
			test_failures++;                                                 \
		}                                                                    \
	} while (0)

#define RUN(fn)        \
	do {               \
		test_count++;  \
		fn();          \
	} while (0)

#endif
