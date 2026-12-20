#include "src/device/charger.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(R1_TARGET)
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#define CHG_REG 0x18
#define CHG_BIT 0x02
#define CHARGE_LIMIT_RESUME 3 /* % under the limit: charging starts again */

#if defined(R1_TARGET)
#define I2C_DEV "/dev/i2c-0"
#define AXP2101_ADDR 0x34

/* One byte of the AXP2101: read it (write false), or write v to it. */
static bool reg_xfer(bool write, uint8_t *v) {
	int fd = open(I2C_DEV, O_RDWR | O_CLOEXEC);
	if (fd < 0) return false;
	bool ok = ioctl(fd, I2C_SLAVE_FORCE, AXP2101_ADDR) == 0;
	if (ok) {
		union i2c_smbus_data data;
		struct i2c_smbus_ioctl_data args = {
			.read_write = write ? I2C_SMBUS_WRITE : I2C_SMBUS_READ,
			.command = CHG_REG,
			.size = I2C_SMBUS_BYTE_DATA,
			.data = &data,
		};
		data.byte = write ? *v : 0;
		ok = ioctl(fd, I2C_SMBUS, &args) == 0;
		if (ok && !write) *v = data.byte;
	}
	close(fd);
	return ok;
}
#endif

static bool reg_read(uint8_t *v) {
	const char *fake = getenv("R1_CHARGER");
	if (fake && *fake) {
		FILE *f = fopen(fake, "r");
		if (!f) return false;
		unsigned x;
		bool ok = fscanf(f, "%x", &x) == 1 && x <= 0xff;
		fclose(f);
		if (ok) *v = (uint8_t)x;
		return ok;
	}
#if defined(R1_TARGET)
	return reg_xfer(false, v);
#else
	return false;
#endif
}

static bool reg_write(uint8_t v) {
	const char *fake = getenv("R1_CHARGER");
	if (fake && *fake) {
		FILE *f = fopen(fake, "w");
		if (!f) return false;
		bool ok = fprintf(f, "0x%02x", v) > 0;
		return fclose(f) == 0 && ok;
	}
#if defined(R1_TARGET)
	return reg_xfer(true, &v);
#else
	return false;
#endif
}

bool charger_get(bool *enabled) {
	uint8_t v;
	if (!reg_read(&v)) return false;
	*enabled = (v & CHG_BIT) != 0;
	return true;
}

bool charger_set(bool enabled) {
	uint8_t v;
	if (!reg_read(&v)) return false;
	uint8_t want = enabled ? (uint8_t)(v | CHG_BIT) : (uint8_t)(v & ~CHG_BIT);
	if (!reg_write(want)) return false;
	bool now;
	return charger_get(&now) && now == enabled;
}

static pthread_mutex_t hold_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned holders; /* under hold_mu: the charger_holder_t bits holding charging off */
static bool overridden;  /* under hold_mu: charger_override's: charging runs whoever holds it */

bool charger_hold(charger_holder_t who, bool hold) {
	pthread_mutex_lock(&hold_mu);
	holders = hold ? holders | (unsigned)who : holders & ~(unsigned)who;
	bool ok = charger_set(holders == 0 || overridden);
	pthread_mutex_unlock(&hold_mu);
	return ok;
}

bool charger_override(bool on) {
	pthread_mutex_lock(&hold_mu);
	overridden = on;
	bool ok = charger_set(holders == 0 || overridden);
	pthread_mutex_unlock(&hold_mu);
	return ok;
}

bool charger_low_overrides(int capacity, bool external, bool overriding) {
	if (!external) return false;
	if (capacity < 0) return overriding;
	if (capacity <= CHARGER_LOW_ON) return true;
	return overriding && capacity < CHARGER_LOW_OFF;
}

bool charger_limit_holds(int limit_pct, int capacity, bool external, bool holding) {
	if (limit_pct <= 0 || capacity < 0 || !external) return false;
	if (capacity >= limit_pct) return true;
	return holding && capacity > limit_pct - CHARGE_LIMIT_RESUME;
}
