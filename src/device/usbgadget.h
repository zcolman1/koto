#ifndef R1_USBGADGET_H
#define R1_USBGADGET_H
#include "src/device/uevent.h"
#include <stdbool.h>
#include <stddef.h>

/* The USB gadget through configfs. Env overrides for the host: R1_CONFIGFS
 * (/sys/kernel/config), R1_UDC (/sys/class/udc), R1_CARD_DISK (/dev/mmcblk0, the whole
 * card: what is exported), R1_ADB_FLAG (/usr/data/enableadb), R1_ADB_STOCK_FLAG
 * (/usr/data/disableadb), R1_ADB_SCRIPT
 * (/etc/init.d/adb/S440adb). Only adb_demo, r1_storage and r1_dac are ever looked at: stock's
 * android0 (left by a stock player that ran this boot) is left alone. */
typedef enum { UDC_UNKNOWN, UDC_NOT_ATTACHED, UDC_POWERED, UDC_CONFIGURED, UDC_SUSPENDED } udc_state_t;

udc_state_t usbg_state(void);                /* the first entry of R1_UDC: "configured" etc.; others UDC_POWERED */
/* A uevent that may change the state: subsystem "usb_gadget" (its USB_STATE in m->usb_state)
 * or "udc". */
bool usbg_udc_uevent(const uevent_msg_t *m);
bool usbg_adb_gadget(void);                  /* usb_gadget/adb_demo exists */
bool usbg_exported(void);                    /* a mass_storage.0 whose lun.0/file is R1_CARD_DISK, in either gadget */
/* A mass_storage.0 in either gadget with an empty lun.0/file: the computer's eject (no uevent
 * says so), or a gadget exported without a medium. */
bool usbg_ejected(void);
/* Into adb_demo if it exists, else r1_storage (configfs mounted first). medium false: lun.0/file stays empty. */
bool usbg_export(bool medium);
bool usbg_unexport(void);                    /* removes the function; rebinds adb_demo, or removes r1_storage */
bool usbg_adb_enabled(void);                 /* R1_ADB_FLAG exists: ADB starts at boot (S90adb). Off by default */
/* on: touch flag, rm stock's, R1_ADB_SCRIPT start; off: rm flag, stop. The script's exit status is ignored
 * (stock exits 1 for a state already as asked), but one that could not run (rc < 0, or 127: exec failed) is a failure:
 * the flag is put back and err (may be NULL) says why. */
bool usbg_adb(bool on, char *err, size_t cap);

/* The USB-C role. R1_TCS1421_CFG overrides /sys/devices/platform/tcs1421/tcs1421_cfg. */
bool usbg_role_get(char *out, size_t cap);   /* "NormalDRP", "Sink", ... */
bool usbg_role_set(const char *role);        /* written and read back */

/* The audio gadget (Global Constraints' order and values). hid_ready (may be NULL: no HID) is
 * called after functions/ffs.hid exists and functionfs "hid" is mounted at ffs_dir
 * (R1_FFS_DIR overrides /dev/usb-ffs/hid; the mount is skipped when R1_CONFIGFS is set), and
 * before the bind; it returns false to abort. What an earlier run left (usbg_dac_leftovers) is
 * put back first, as usbg_dac_down would. On any failure everything is put back (as
 * usbg_dac_down) and err says which step; hid_stop(ud) (may be NULL with hid_ready NULL) is
 * called inside it if hid_ready had returned true. Refused ("already up", nothing touched)
 * while its own gadget is up. Each failed step is logged with its path and errno. The mode names
 * the card "HiBy R1" to the host: adb_demo gets idVendor 0x32BB, idProduct 0x0004 and the strings
 * "HiBy" / "HiBy R1" (r1_dac has them too), written with the class while unbound. */
bool usbg_dac_up(bool (*hid_ready)(const char *ffs_dir, void *ud), void (*hid_stop)(void *ud), void *ud, char *err,
	size_t cap);
/* The function(s) out, adb_demo as it was (or r1_dac removed), functionfs unmounted, all with
 * adbd stopped. hid_stop(ud) (may be NULL) is called once the gadget is unbound and before the
 * links, the mount and the functions go: the media keys' files close with nothing bound. With
 * nothing kept from usbg_dac_up (a crash), adb_demo gets class 0x00 and stock S440adb's IDs
 * (18d1:d002) and strings. False when something stays: functionfs still mounted leaves
 * functions/ffs.hid (and r1_dac) in place for a second call. */
bool usbg_dac_down(void (*hid_stop)(void *ud), void *ud);
bool usbg_dac_linked(void);                  /* a uac_sa.* link exists in either gadget */
/* Anything of the audio gadget's: r1_dac, a uac_sa or ffs.hid link or function or the audio
 * class in adb_demo, functionfs mounted at the hid directory (the target only). */
bool usbg_dac_leftovers(void);
/* SIGCONT to adbd (the target only): a run killed while it held adbd stopped. Harmless when
 * adbd runs. */
void usbg_adbd_continue(void);

int usbg_test_unbind_writes(void);           /* tests only: how many times a bound UDC was unbound */
const char *usbg_test_links(void);           /* tests only: the links made since usbg_dac_up last began, in order */

#endif
