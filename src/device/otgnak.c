#include "src/device/otgnak.h"
#include <fcntl.h>
#include <stddef.h>
#include <sys/mman.h>
#include <unistd.h>

#define OTG_BASE 0x13500000u /* 13500000.otg_new */
#define OTG_MAP_LEN 0x1000u
#define OTG_DIEPMSK 0x810u
#define OTG_DIEPCTL(n) (0x900u + 0x20u * (n))

static volatile uint32_t *regs;

uint32_t otgnak_want(uint32_t diepmsk, const uint32_t *diepctl, int n) {
	bool waiting = false;
	for (int i = 1; i < n; i++) {
		uint32_t c = diepctl[i];
		bool iso = ((c >> OTG_DXEPCTL_TYPE_SHIFT) & 3u) == OTG_DXEPCTL_TYPE_ISO;
		if (iso && (c & OTG_DXEPCTL_USBACTEP) && !(c & OTG_DXEPCTL_EPENA)) waiting = true;
	}
	return waiting ? diepmsk | OTG_DIEPMSK_NAK : diepmsk & ~OTG_DIEPMSK_NAK;
}

bool otgnak_open(void) {
#if !defined(R1_TARGET)
	return false; /* never map a PC's physical memory (the host build and checks) */
#else
	if (regs) return true;
	int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (fd < 0) return false;
	void *p = mmap(NULL, OTG_MAP_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, OTG_BASE);
	close(fd);
	if (p == MAP_FAILED) return false;
	regs = p;
	return true;
#endif
}

bool otgnak_tick(uint32_t *was, uint32_t *now) {
	if (!regs) return false;
	uint32_t ctl[OTG_IN_EPS];
	for (int i = 0; i < OTG_IN_EPS; i++) ctl[i] = regs[OTG_DIEPCTL(i) / 4];
	uint32_t m = regs[OTG_DIEPMSK / 4];
	uint32_t w = otgnak_want(m, ctl, OTG_IN_EPS);
	if (was) *was = m;
	if (now) *now = w;
	if (w == m) return false;
	regs[OTG_DIEPMSK / 4] = w;
	return true;
}

void otgnak_close(void) {
	if (regs) munmap((void *)regs, OTG_MAP_LEN);
	regs = NULL;
}
