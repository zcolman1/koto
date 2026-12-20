#include "src/device/otgnak.h"
#include "tests/unit/test.h"

/* DIEPCTL values read on the R1 in USB DAC mode (2026-11-08): in1 the DAC's feedback endpoint
 * (isochronous), in2 ADB's bulk IN, in3 the media keys' interrupt IN. */
#define FB_ARMED 0x80858004u   /* EPENA, iso, active */
#define FB_WAITING 0x00858004u /* active, not yet armed: waiting for its first NAK */
#define FB_OFF 0x00000000u
#define ADB_IN 0x01088200u
#define HID_IN 0x004C8008u

static void test_otgnak_off_once_armed(void) {
	uint32_t ctl[OTG_IN_EPS] = {0x00008000u, FB_ARMED, ADB_IN, HID_IN};
	CHECK(otgnak_want(0x200Fu, ctl, OTG_IN_EPS) == 0x000Fu);
	CHECK(otgnak_want(0x000Fu, ctl, OTG_IN_EPS) == 0x000Fu);
	ctl[1] = FB_OFF; /* no stream (alt 0): nothing needs it either */
	CHECK(otgnak_want(0x200Fu, ctl, OTG_IN_EPS) == 0x000Fu);
}

static void test_otgnak_on_while_waiting(void) {
	uint32_t ctl[OTG_IN_EPS] = {0x00008000u, FB_WAITING, ADB_IN, HID_IN};
	CHECK(otgnak_want(0x200Fu, ctl, OTG_IN_EPS) == 0x200Fu);
	CHECK(otgnak_want(0x000Fu, ctl, OTG_IN_EPS) == 0x200Fu); /* put back if cleared too early */
	/* EP0 and non-isochronous endpoints never count, armed or not. */
	uint32_t other[OTG_IN_EPS] = {0x00008000u, FB_ARMED, ADB_IN & ~OTG_DXEPCTL_EPENA, HID_IN};
	CHECK(otgnak_want(0x200Fu, other, OTG_IN_EPS) == 0x000Fu);
}

void run_otgnak_tests(void) {
	RUN(test_otgnak_off_once_armed);
	RUN(test_otgnak_on_while_waiting);
}
