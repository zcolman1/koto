#ifndef R1_APP_DEFAULTS_H
#define R1_APP_DEFAULTS_H

/* Initial choices for an empty settings file. Existing installs still use the
 * original fallbacks for preferences they have never explicitly saved. */
static const char *const install_defaults[] = {
	"ui.volume_size=50",
	/* Vivid: blurred cover with the reflection directly below it. */
	"ui.np=blur",
	"ui.mini=same",
	"np.blur.strength=75",
	"np.blur.softness=3",
	"np.blur.sat=150",
	"np.reflection=1",
	"np.refl.floor=0",
	"np.refl.strength=50",
	"np.refl.fade=150",
	"np.refl.reach=100",
	"nav.hero_morph=0",
	"ui.pages=blur",
	"ui.pages_reach=page",
	"lock.on=0",
	"lock.clock_style=bold",
	"albums.azstrip_autohide=1",
	"cpanel.tiles_order=dark,bt,wifi,sleep,eq,night,shuffle,repeat",
	"cpanel.full=1",
	"cpanel.slider=bar",
	"cpanel.volume=0",
	"cpanel.widgets=recent,listening",
	"power.indicator_lights=0",
	0
};

#endif
