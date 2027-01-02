/* Host only: R1_VERIFY=<script> drives the UI from a script, one command a
 * line, from the first frame:
 *   tap x y                    press 80 ms, then release
 *   taps n x y ms              n quick taps, one every ms (pressed for half of it; ms >= 40, so
 *                              each half spans a pointer read), then the settle
 *   drag x0 y0 x1 y1 ms [f.png] press and move over ms, hold 40 ms, release; the move starts at
 *                              the pointer's first read, so the press is read at x0 y0;
 *                              the optional shot is taken half way through the move
 *   hold x y ms <file.png>     press for ms, with a shot taken half way, then release
 *   finger x y | finger up     a finger that stays down at x y (the lines after it run while it is down; another
 *                              `finger x y` moves it there) until `finger up`; a tap, drag or hold meanwhile is its own
 *   wait ms                    the script's and SDL's 5 ms timers sleep meanwhile, so
 *                              the loop is as idle as the app lets it be. It lasts longer by what koto's other threads
 *                              and its helpers spent waiting for a core (below); not the library scan
 *   await playing <0|1> ms     wait until the mini player's state is that, for at most ms;
 *                              "await: timed out" if it never was
 *   await shown ms <text>      wait until a label of that text shows (nothing is scrolled), for at most ms
 *   await scanned ms           wait until no library scan runs, as the library and the UI both tell it (ui_scanning),
 *                              for at most ms; "await: timed out" if one still ran
 *   await pagebg ms            wait until the album pages' backdrop is settled (pagebg_settled: no page moves, no
 *                              press builds one, no buffer is still to go), for at most ms; "await: timed out" if it
 *                              never was
 *   pagebg                     "pagebg: held <0|1> moving <0|1> settled <0|1> preparing <0|1>": the album pages'
 *                              backdrop is allocated; a page slides or is dragged (nav_is_moving); pagebg_settled;
 *                              a press's build is under way (pagebg_preparing)
 *   shot <file.png>            the whole 480x800 frame (screen and mini player)
 *   dump                       "dump: <y> <text>" for each visible label of the screen on top
 *                              (the lock screen while it is up, then the status bar on it; the recap's stories while
 *                              they are open; Now Playing's
 *                              page while it is open; the Control Panel while it shows, then the status bar on it)
 *   dumpall                    "dump: <y> <text>" for the labels of every pass of a walk down each scroller of the
 *                              screen dump reads (to the top, then half its height at a time, no animation, rows
 *                              not made yet made, then put back), ending "dumpall: end"; a label may repeat
 *   dumpg                      like dump, "dumpg: <x> <y> <w> <h> <text>"
 *   fsbar                      for each live list whose scroller is visible, "fsbar: shown <0|1> overlay <0|1>
 *                              x <x> y <y> w <w> h <h> thumb <y> <len> scroll <y> max <y> rows_w <w> bubble "<text>""
 *                              (the fast-scroll bar's column and thumb in screen coordinates; zeros with no bar)
 *   np                         open Now Playing (nothing loaded: ignored)
 *   panel <open|close>         slide the Control Panel open or closed (cpanel_open / cpanel_close)
 *   back                       nav_back
 *   movefile <from> <to>       the file_move action, on paths under the root with no spaces: "movefile: <0|1>"
 *   stall ms                   "stall: <ms>", then the UI thread sleeps that long, as a slow query would have it
 *   tick                       "tick: <ms>", the app's time (below), to tell how long things took
 *   depth                      "depth: <n>", the history's depth (nav_depth, Home included)
 *   setrows, setthere, setlit  what the settings search has of the rows that exist, of the page on show, and the row it
 *                              has lit (setfind_dump, setfind_dump_page, setfind_dump_lit)
 *   reveal <text>              the first label of that text (the rest of the line) on the open sheet (when it has
 *                              one), else Now Playing while it is open, else the page on top, scrolled with no
 *                              animation until it lies whole under the top bar and above the mini player's place (a
 *                              list's rows not made yet are reached half a page at a time): "reveal: <x> <y> <w> <h>",
 *                              or "reveal: none". The same script lands on the same place in every run, whatever the
 *                              load (a drag's fling does not)
 *   tapon <text>               reveal, then a tap on the label's centre: "tapon: <x> <y>", or "tapon: none" (no tap)
 *   fingeron <dy> <text>       reveal, the label then brought to the middle of its list, and a finger down dy below its
 *                              centre at once (as `finger x y`): "fingeron: <x> <y>" or "fingeron: none"
 *   tapwait <text>             tapon as soon as the label is there, for at most 30 s
 *   scanevent <started|progress <files>|covers <checked> <total> [made]|done [files]|failed>  that library event into the UI (ui_library_event), as a scan
 *                              would send it; the library itself is not touched (test-only: a scan held mid-way)
 *   rescan                     the rescan action (a library scan; a check retags the files first, then waitfile)
 *   waitfile <path> <ms>       runs the loop until the file at path exists (a check makes it when it has changed the
 *                              library's files), for at most ms; then "waitfile: <ok|timeout>" (test-only)
 *   book <key>                 the play_book action for the book whose key (the relative
 *                              path of its first file, the rest of the line) is given
 *   episode <id>               the play_episode action for the podcast episode with that id
 *   episode-mark <id> <0|1>    the episode_mark action: 1 Mark as played, 0 Mark as unplayed
 *   book-skip <ms>             the book_skip action (any ms)
 *   chapter <prev|next|N>      the book_chapter action (-1, +1), or book_goto_chapter N (0-based)
 *   bookmark add               the book_bookmark_add action: "bookmark: saved|near|failed"
 *   bookmark goto <i>          the book_bookmark_goto action (0-based, in book order)
 *   bookmark delete <i>        the book_bookmark_delete action
 *   bookmarks                  "bookmarks: <n>", then "bookmark: <i> chapter=<c> ms=<chapter_ms> title=<t>"
 *                              for each (the chapter 0-based, ms the offset into it)
 *   speed <x100>               the book_set_speed action, not saved; speed-save <x100> saves book.speed too
 *   sleep <0|15|30|45|60|-1>   the sleep_choose action (0 off, minutes, -1 the end of what is queued:
 *                              the chapter for a book, the queue for music)
 *   volpop                     "volpop: shown=<0|1> level=<n> grown=<0|1> np=<0|1>": the volume pop-up shows, its
 *                              level, a finger has it, and Now Playing is open
 *   npstate                    "npstate: chapter=<i>/<n> title=<t> speed=<x100>
 *                              sleep=<off|minutes|chapter|queue> left=<ms>": the book's chapter (0-based;
 *                              0/0 and no title for music), the speed as last set, and the sleep timer
 *                              with what it has left
 *   battery <pct> <charging 0|1>  a battery reading through the device duties: the bar
 *                              (pct -1: unknown, hides the battery) and the policy
 *                              (the toast at 10 %, power off at 2 %, unless charging)
 *   key <name> <down|up>       a key event into the duties; name: power, volup, voldown,
 *                              play, next, prev (the side buttons) or remote-play
 *   jack <0|1>                 the headphones unplugged or plugged, through the duties
 *   cable <0|1>                a charger offline or online, through the duties
 *   timers                     "timers: <n>", the LVGL timers that are not paused (the
 *                              script's own, SDL's event timer and koto.sh's heartbeat left out), then
 *                              "timer: <period>" for each
 *   playing                    "playing: <0|1>", as the mini player shows it
 *   start                      "start: <none|loading|held> ring=<0|1>", a streamed track on its way (ui_play_starting,
 *                              ui_play_ring)
 *   time <text>                ui_status_time; no text or "" clears the time
 *   mini                       "mini: <title>", the mini player's title ("Not playing" when empty),
 *                              then "mini-line: <line>", the line under it, and "mini-shown: <0|1>"
 *   appearance <dark|light>    ui_set_appearance, as Settings does (anything else is dark); it
 *                              prints "appearance: <name> in <n> ms"
 *   accent <hue>               ui_set_accent (a hue 0-359 or an old preset name; anything else is blue); prints "accent: <hue>"
 *   uevent <action> <subsystem> <devname> [KEY=VALUE ...]
 *                              a kernel-format uevent into system_uevent: DEVNAME=<devname>, and for
 *                              power_supply POWER_SUPPLY_NAME=<devname> too, then the extra keys
 *                              (USB_STATE=CONFIGURED, say)
 *   uevents lost               system_uevent(NULL), as on ENOBUFS: the card and the cable read again
 *   udc <state words>          writes the state file of R1_UDC's first entry ("configured", "not
 *                              attached", ...) and sends a udc change uevent
 *   go <page>                  open a page as a tap on its entry would, instead of tapping Home: home,
 *                              library, albums, artists, tracks, genres (Albums'), books, playlists, folders, search
 *                              (cleared first), podsearch, radio, radio-search, settings, bluetooth, wifi, datetime, lists, sound, lockset, night, eq, filepick or dac. Home is nav_home; the others push onto the
 *                              history (from Home: [Home, page]). Follow it with "wait 400" for the slide.
 *   go album <id>              an album's page, by the library's id; go eqedit <id> an EQ setting's editor
 *   pageslide <0|1|start>      nav_set_page_slide; start: as nav_init read it from the pref. A script starts with it
 *                              off, so a check reads a page right after the tap that opens it; the row and pref stay
 *   volume-raw                 "volume-raw: <n>", the attenuation sent to the DAC (half-dB units)
 *   volume                     "volume: <n>", the step the status bar shows (-1: none)
 *   sound                      "sound: rg=<off|track|album> preamp=<tenths of a dB> balance=<db> filter=<n> high=<0|1> max=<n>",
 *                              the sound_get action's
 *   sound-set <field> <value>  the sound_set action with that one field changed (fields as `sound` prints them;
 *                              rg takes off, track or album)
 *   dacfilter                  "dacfilter: <n|none>", the Digital Filter value last written (the host records it)
 *   eq                         "eq: on=<0|1> active=<id> count=<n>", the eq_state and eq_list actions' (active -1:
 *                              none; on is what is heard: eq.on with an active setting)
 *   eqimport <path>            the eq_import action: "eq: imported <id>" or "eq: refused <why>"
 *   bt <on|off>                the bt_set_on action, as the switch calls it
 *   bt <connect|disconnect|forget|pair> <addr>   that bt_* action; bt rename <addr> [name...] the bt_rename action
 *   bt scan <on|off>           the bt_scan action
 *   bt-fake <line>             btstack's fake script (R1_BT_FAKE=1; btstack.h's btstack_fake_script):
 *                              device <addr> <name> [paired], pcm <addr> up|down [rate codec], battery <addr> <percent>,
 *                              disconnect <addr>, volume <step>, cmd <playpause|play|pause|stop|next|prev>,
 *                              fail-power, slow-disconnect, daemon-lost [bluealsa]; the receiver's: sink <addr> up|down [rate codec],
 *                              sink-volume <addr> <raw>, sink-track <addr> <title>|<artist>,
 *                              sink-status <addr> playing|paused, fail-receiver
 *   btstate                    "btstate: on=<0|1> audio=<0|1> name=<n> target=<dac|bt> volume=<n>": bt_state's
 *                              on, audio and name, the output's target and bt.volume
 *   btdevices                  "btdev: <addr> paired=<0|1> connected=<0|1> sender=<0|1> name=<n>" for each device
 *                              bt_devices lists, then "btdevices: end"
 *   dac                        "dac: on=<0|1> host=<0|1> phase=<idle|streaming|held> rate=<n> refused=<0|1>
 *                              error="<text>" mode=<independent|host> volume=<n> limit=<n> charge=<0|1>":
 *                              the USB DAC's dac_state, and the pump's phase
 *   dacact start|stop          the dac_start or dac_stop action (stop returns when it is done)
 *   dacact mode host|independent, dacact charge 0|1, dacact limit <n>
 *                              dac_set_volume_mode, dac_set_charge, dac_set_limit
 *   daclinks                   "daclinks: <links>", the links the gadget's last start made, in order
 *   night                      "night: on=<0|1> warmth=<n> schedule=<0|1> from=<min> to=<min>"
 *   night-set on <0|1>         the night_set_on action; night-set warmth <n>: night_set_warmth (saved)
 *   lit                        "lit: <0|1>": the screen is on
 *   lock                       "lock: up=<0|1>": the lock screen shows (from its raise until a swipe has slid it away)
 *   lockbd                     "lockbd: <0|1>": the lock shows its background (built), not the plain backdrop
 *   btdac                      "btdac: on=<0|1> state=<off|starting|waiting|connected> phase=<idle|streaming|held>
 *                              rate=<n> codec=<c> sender=<name> level=<n> limit=<n> independent=<0|1> playing=<0|1>
 *                              error="<text>"": the Bluetooth DAC's btdac_state, and the pump's phase
 *   ambcross <i> <j> <ms>      the amb_choose action for sound i, this thread blocked for ms (no event is read), then
 *                              amb_choose j: an engine's answer about i crosses the ask for j (amb_refresh first:
 *                              `go ambient`)
 *   btdacact start|stop        the btdac_start or btdac_stop action (stop returns when it is done)
 *   btdacact key up|down       a volume key as the side buttons send it (player_key)
 *   btdacact mode independent|host, btdacact control playpause|next|prev, btdacact limit <n>, btdacact level <n>,
 *   btdacact ldac on|off       btdac_control, btdac_set_limit, btdac_set_level, btdac_set_ldac
 *   wifi <on|off>              the wifi_set_on action, as the switch calls it
 *   wifi join <ssid> [<pass>]  the wifi_join action (no pass: a saved or open network); ssid has no spaces
 *   wifi cancel                the wifi_join_cancel action
 *   wifi forget <ssid>         the wifi_forget action
 *   wifi scan <on|off>         the wifi_scan action (the Wi-Fi page shows or not)
 *   wifi-fake <line>           wifistack's fake script (R1_WIFI_FAKE=1; wifistack.h's wifistack_fake_script):
 *                              net <ssid> <dBm> <open|psk|eap> [saved], password <ssid> <pass>, drop [<ms>], back,
 *                              fail-power, daemon-lost, slow-join <ms>, clock-fail
 *   wifistate                  "wifistate: on=<0|1> conn=<idle|connecting|addressing|connected> ssid=<s> ip=<ip>
 *                              status=<0|1|2>": wifi_state's on, conn, ssid and ip, and the status bar's
 *                              Wi-Fi state (0 hidden, 1 dim, 2 connected)
 *   wifinets                   "wifinet: <ssid> arcs=<n> sec=<open|psk|unsupported> saved=<0|1>" for each
 *                              network wifi_networks lists, then "wifinets: end"
 *   clockauto                  "clockauto: <0|1> sets=<n>": clock.auto, and the clock sets from the network
 *                              this run
 *   sbwifi                     "sbwifi: <0|1|2>", the status bar's Wi-Fi glyph (statusbar_wifi: hidden, faint, connected)
 *   sbbt                       "sbbt: <0|1|2>", the status bar's Bluetooth glyph (statusbar_bt: hidden, faint, connected)
 *   sbsleep                    "sbsleep: <n>", the status bar's sleep glyph (statusbar_sleep: -2 hidden, -1 the glyph
 *                              alone, else the minutes shown)
 *   setclock <y> <m> <d> <h> <min>  the set_clock action with that local time (the zone and switches kept)
 *   dtread                     "dtread: <yyyy>-<mm>-<dd> <hh>:<mm> zone=<zone>", the Date & time controls' values (datetime_get;
 *                              zeros when none exist)
 *   mark <text>                "mark: <text>" on stderr, where the helper's own log lines go (to count them from here)
 *   seek <ms>                  the seek action (the track loaded, paused or playing)
 *   origin                     "origin: <text>": the live queue's origin ("" for none)
 *   spstate                    "spstate: account=<wifi_off|no_network|signed_out|connecting|signed_in|stopped|offline|not_premium>
 *                              user=<u> helper=<0|1> quality=<n> liked=<n>": sp_state's account and user, whether the
 *                              r1spot helper runs, spotify.quality, and the Liked Songs count (-1 until loaded)
 *   lsstate                    "lsstate: phase=<no_card|wifi_starting|no_network|failed|starting|waiting|offer|receiving|
 *                              finished>
 *                              helper=<0|1> files=<done>/<total> bytes=<done>/<total> result=<text>": ls_state's
 *                              phase, numbers and result, and whether the r1send helper runs
 *   lswait <phase> <ms>        runs the loop until ls_state's phase is that (names as lsstate's), for at most ms;
 *                              then "lswait: <phase> <ok|timeout>"
 *   lsact cancel               the ls_cancel action (Cancel on a running transfer)
 *   pickfolder <abs>           the folders-only picker (filepick_open_folder) at <abs>; the choice prints "picked: <path|none>"
 *   queueadd <next|end> <path>...  the queue_add action (Play next, Add to queue) with those paths (no spaces in
 *                              them; up to 32), no title: "queueadd: <ok|refused>"
 *   queuemove <from> <to>      the queue_move action (a drag on the queue page): "queuemove: <ok|refused>"
 *   queue                      "queued: <pos> <path>" for each entry of the queue in play order (queue_count,
 *                              queue_path), then "queue: n=<n> current=<pos>" (queue_current)
 *   sheettap <text>            a click on the open sheet's row whose text is that (the rest of the line), as a tap
 *                              would give once the sheet is up; "sheettap: <ok|none>" (none: no sheet, or no such row)
 *   splist <key>               sp_list (asks the helper when the list is missing or stale): "splist: <loading|ready|
 *                              failed> n=<n>", then "spitem: <id> <title> playable=<0|1>" for each item; key as the
 *                              protocol's: playlists, albums, liked, playlist:<id>, album:<id>, mixes, mix:<id>, recent, artist:<id>, search:<text>
 *   spplay <key> <start> [shuffle]  the sp_play action: the list's playable items from item <start> as the queue
 *   splistopen <key> <title>   opens SCR_SP_LIST on that list (sp_list_open, as a row's tap does)
 *   spfake <line>              a FAKE frame to the helper (r1spot --fake; its refuse, unplayable, drop-after, net-back,
 *                              slow-read, crash, blocking, signed-out, reject, phone-signin, list-fail, list-slow, list-limited, list-ok, like-gone,
 *                              offline, online, not-premium, premium lines)
 *   spservice <spotify|tidal>  the service spstate (which then adds TIDAL's "spcode: <code> <url> failed=<0|1>" while
 *                              a code shows or failed), spquality, sppage, spsignin and spsignout are about (Spotify)
 *   spquality <kbps>           the sp_set_quality action (320, 160 or 96)
 *   sppage <0|1>               the sp_page action: a Spotify page shows or not
 *   spsignin <0|1>             the sp_signin action: the sign-in card shows or not
 *   spsignout                  the sp_sign_out action
 *   pod search <words> | pod subscribe <feed> | pod refresh | pod import <path> | pod cancel <id>
 *                              podcasts.h's calls
 *   pod download <id>          pod_download: "pod: download <id> <ok|refused>"
 *   pod delete <id>            pod_delete_download: "pod: delete <id> <ok|failed>"
 *   pod unsubscribe <id> <0|1> pod_unsubscribe, the files deleted with 1: "pod: unsubscribe <id> <ok|failed>"
 *   pod state                  "podstate: busy=<idle|searching|checking|importing|downloading> i=<i> n=<n>" (pod_busy)
 *   pod results                "podresult: <followed 0|1> <cover key|-> <feed> <title>" for each (pod_results), then
 *                              "podresults: <n>"
 *   pod dl <id>                "poddl: <id> <downloading 0|1> <have> <total>" (pod_downloading)
 *   pod files                  "podfile: <path>" for each of pod_opml_files, then "podfiles: <n>"
 *   pod importsheet            opens the Import from file sheet (pod_import_sheet)
 *   pod listen                 a listener (pod_listen) that prints "pod: changed"
 *   podwait <busy> <ms>        runs the loop until pod_busy is that (names as pod state's), for at most ms; then
 *                              "podwait: <busy> <ok|timeout>"
 *   podhave <id> <bytes> <ms>  runs the loop until the episode's download has at least bytes, for at most ms; then
 *                              "podhave: <id> <ok|timeout>"
 *   lastfm-signin <user> <pass> lastfm_sign_in (neither with a space)
 *   lastfm-send                lastfm_send_now
 *   lastfm-signout             lastfm_sign_out
 *   lastfm-auto <on|off>       lastfm_set_auto
 *   lastfm-clear               lastfm_clear
 *   lastfm-clear-rejected      lastfm_clear_rejected
 *   updatestate                "updatestate: phase=<none|checking|found|downloading|ready> version=<v> have=<n> size=<n> auto=<0|1>"
 *   updatewait <phase> <ms>    runs the loop until the update's phase is that, for at most ms; then
 *                              "updatewait: <phase> <ok|timeout>"
 *   lastfmstate                "lastfm: signed_in=<0|1> stale=<0|1> sending=<0|1> signing_in=<0|1> auto=<0|1> user=<u> waiting=<n>
 *                              rejected=<n> last_sent=<t> problem=<text> signin_msg=<text>" (lastfm_state)
 *   lastfmwait <what> <ms>     runs the loop until it holds, for at most ms: idle (no send or sign-in runs), sending
 *                              (a send runs) or waiting=<n> (that many plays wait); then "lastfmwait: <what> <ok|timeout>"
 *   radio-search <text>        the radio_search action (the rest of the line)
 *   radio-play <uuid>          the radio_play action: a saved station with every saved one queued, a result alone
 *   radio-save <uuid>          the radio_save action (a search result, or the station started)
 *   radio-unsave <uuid>        the radio_unsave action
 *   radio-order <uuid,uuid,...> the radio_order action with those uuids (up to 200), in that order
 *   radiostate                 "radio: play=<idle|connecting|playing|reconnecting> station=<uuid> title=<t>
 *                              failures=<n> child=<0|1> wifi_ours=<0|1> results=<n> stations=<n>
 *                              search=<none|searching|done|failed>": radio_state's, the failures in a row, whether
 *                              radio-play runs, whether the radio turned Wi-Fi on, and how many results and saved
 *                              stations there are
 *   radiowait <what> <ms>      runs the loop until it holds, for at most ms: a play state (names as radiostate's) or
 *                              searched (the search is done or failed); then "radiowait: <what> <ok|timeout>"
 *   boot-stock                 system_boot_stock, as Settings' Restart into stock player confirmed
 *   quit                       SIGTERM, so main shuts down as usual
 * Blank lines and lines from '#' are skipped. The scripted pointer replaces
 * the mouse: verify_install swaps the pointer's read callback.
 *
 * Time is the app's, not the wall's: on a loaded computer a thread that is ready to run waits for a core, and a script
 * that went by the wall would tap, dump and quit before the app had its turn. LVGL's tick (every ms above, the
 * animations, the long press) leaves out what the UI thread spent waiting so (lv_tick: app_tick), a wait is longer by
 * what the one of the others that waited longest did, and a gesture goes by the pointer's reads: none is over before its press and its release have
 * been read. A quiet computer has no such time, and nothing changes. */

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lvgl.h"
#include "lvgl_private.h" /* a timer's period */
#include "src/app/alive.h"
#include "src/app/book.h"
#include "src/app/bt.h"
#include "src/app/btdac.h"
#include "src/app/corewait.h"
#include "src/app/player.h"
#include "src/app/spotify.h"
#include "src/app/duties.h"
#include "src/app/lastfm.h"
#include "src/app/lsend.h"
#include "src/app/podcasts.h"
#include "src/app/radio.h"
#include "src/app/system.h"
#include "src/app/update.h"
#include "src/app/usbdac.h"
#include "src/app/wifi.h"
#include "src/device/display.h"
#include "src/device/btstack.h"
#include "src/device/uevent.h"
#include "src/device/volume.h"
#include "src/device/wifistack.h"
#include "src/device/usbgadget.h"
#include "src/ui/cpanel.h"
#include "src/ui/datetime.h"
#include "src/ui/locklogic.h"
#include "src/ui/lockscreen.h"
#include "src/ui/minibar.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/pagebg.h"
#include "src/ui/palette.h"
#include "src/ui/powerpage.h"
#include "src/ui/recapview.h"
#include "src/ui/scr_filepick.h"
#include "src/ui/scr_podsearch.h"
#include "src/ui/scr_sp_lists.h"
#include "src/ui/setfind.h"
#include "src/ui/sheet.h"
#include "src/ui/statusbar.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define TAP_MS 80
#define HOLD_MS 40
#define SETTLE_MS 100 /* after a tap or drag, before the next line */
#define STEP_MS 5
#define DRAG_STEP_MS 40		/* the most a drag moves on between two reads: a late one is not a leap */
#define UNREAD_MAX_MS 10000 /* a gesture whose reads never come (the pointer sleeps with the screen) is given up */
#define WAIT_MORE_MAX_MS 10000 /* the most a wait is made longer */
#define WAIT_MORE_MIN_MS 100 /* a shorter wait is there to catch an animation midway: as it is */
#define SCAN_THREAD "library" /* long work in the background that no plain wait is for (await scanned is) */

typedef enum { ACT_NONE, ACT_TAP, ACT_TAPS, ACT_DRAG, ACT_HOLD, ACT_WAIT, ACT_AWAIT, ACT_LSWAIT, ACT_PODWAIT,
	ACT_PODHAVE, ACT_LFWAIT, ACT_RADIOWAIT, ACT_FILEWAIT, ACT_UPDWAIT, ACT_TAPWAIT } act_t;

static struct {
	lv_display_t *disp;
	char **lines;
	size_t n, next;
	act_t act;
	uint32_t t0, dur;
	bool read; /* the pointer has been read since the action began */
	bool released;		  /* and, a gesture's press over, read as released */
	uint32_t released_at; /* then */
	uint32_t el;		  /* the time into the gesture at the last read */
	bool finger_read;	  /* `finger`'s last line has been read */
	uint32_t more;		  /* what this wait has been made longer by */
	lv_indev_t *pointer;
	int x0, y0, x1, y1, ms;
	lv_point_t last;
	bool finger; /* `finger x y`: down at finger_at between the actions */
	lv_point_t finger_at;
	char mid_shot[512]; /* the shot to take half way through a drag or hold, or "" */
	char wait_path[512]; /* waitfile's file */
	bool page_slide_start; /* nav_page_slide as nav_init read it */
	lv_timer_t *step_timer, *sdl_timer; /* left out of `timers` */
} v;

static uint32_t wall_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)((uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u);
}

/* LVGL's tick: the wall's ms less those the UI thread waited for a core. Read again only when the wall has moved on,
 * and never back. */
static struct {
	int fd;
	uint32_t base, wall, tick;
	uint64_t delay0;
} at = {.fd = -1};

static uint32_t app_tick(void) {
	uint32_t w = wall_ms();
	if (w == at.wall) return at.tick;
	at.wall = w;
	uint32_t t = w - at.base - (uint32_t)((corewait_fd(at.fd) - at.delay0) / 1000000u);
	if ((int32_t)(t - at.tick) > 0) at.tick = t;
	return at.tick;
}

static void app_tick_start(void) {
	at.fd = open("/proc/thread-self/schedstat", O_RDONLY | O_CLOEXEC);
	if (at.fd < 0) return;
	at.tick = lv_tick_get(); /* goes on from SDL's */
	at.delay0 = corewait_fd(at.fd);
	at.wall = wall_ms();
	at.base = at.wall - at.tick;
	lv_tick_set_cb(app_tick);
}

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static void key(const char *name, const char *dir) {
	static const struct {
		const char *name;
		key_action_t action;
		key_src_t src;
	} names[] = {{"power", KEY_ACT_POWER, KEY_SRC_BUTTONS},	  {"volup", KEY_ACT_VOL_UP, KEY_SRC_BUTTONS},
				 {"voldown", KEY_ACT_VOL_DOWN, KEY_SRC_BUTTONS}, {"play", KEY_ACT_PLAYPAUSE, KEY_SRC_BUTTONS},
				 {"next", KEY_ACT_NEXT, KEY_SRC_BUTTONS},		  {"prev", KEY_ACT_PREV, KEY_SRC_BUTTONS},
				 {"remote-play", KEY_ACT_PLAYPAUSE, KEY_SRC_REMOTE}};
	bool down = strcmp(dir, "down") == 0;
	if (!down && strcmp(dir, "up") != 0) {
		fprintf(stderr, "verify: key %s: not down or up: %s\n", name, dir);
		return;
	}
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
		if (strcmp(names[i].name, name) != 0) continue;
		key_event_t k = {.action = names[i].action, .pressed = down, .src = names[i].src, .ms = mono_ms()};
		k.at = k.ms;
		duties_key(&k);
		return;
	}
	fprintf(stderr, "verify: no key %s\n", name);
}

static void npstate(void) {
	const ui_actions_t *a = ui_actions();
	ui_np_t np;
	memset(&np, 0, sizeof np);
	book_now_playing(&np);
	ui_sleep_t s = {0};
	if (a && a->sleep_state) a->sleep_state(&s);
	static const char *const kinds[] = {"off", "minutes", "chapter", "queue"};
	printf("npstate: chapter=%zu/%zu title=%s speed=%d sleep=%s left=%llu\n", np.chapter, np.chapters,
		   np.chapter_title ? np.chapter_title : "", a && a->book_speed ? a->book_speed() : 0,
		   s.kind >= 0 && s.kind < 4 ? kinds[s.kind] : "?", (unsigned long long)s.left_ms);
}

/* "bt <on|off>", "bt scan <on|off>", "bt <connect|disconnect|forget|pair> <addr>", "bt rename <addr> [name...]". */
static void bt_command(const char *args) {
	const ui_actions_t *a = ui_actions();
	char word[16] = "", arg[32] = "";
	if (!a || sscanf(args, "%15s %31s", word, arg) < 1) return;
	if (strcmp(word, "on") == 0 || strcmp(word, "off") == 0) a->bt_set_on(word[1] == 'n');
	else if (strcmp(word, "scan") == 0) a->bt_scan(strcmp(arg, "on") == 0);
	else if (strcmp(word, "connect") == 0) a->bt_connect(arg);
	else if (strcmp(word, "disconnect") == 0) a->bt_disconnect(arg);
	else if (strcmp(word, "forget") == 0) a->bt_forget(arg);
	else if (strcmp(word, "pair") == 0) a->bt_pair(arg);
	else if (strcmp(word, "rename") == 0) {
		const char *name = strstr(args, arg) + strlen(arg);
		while (*name == ' ') name++;
		a->bt_rename(arg, name);
	}
	else fprintf(stderr, "verify: cannot read \"bt %s\"\n", args);
}

static void btstate(void) {
	const ui_actions_t *a = ui_actions();
	ui_bt_state_t s;
	memset(&s, 0, sizeof s);
	if (a && a->bt_state) a->bt_state(&s);
	printf("btstate: on=%d audio=%d name=%s target=%s volume=%d\n", s.on, s.audio, s.name,
		   bt_on_device() ? "bt" : "dac", bt_volume());
}

static void btdevices(void) {
	const ui_actions_t *a = ui_actions();
	ui_bt_device_t d[32];
	size_t n = a && a->bt_devices ? a->bt_devices(d, 32) : 0;
	for (size_t i = 0; i < n; i++)
		printf("btdev: %s paired=%d connected=%d sender=%d name=%s\n", d[i].addr, d[i].paired, d[i].connected,
			   d[i].sender, d[i].name);
	printf("btdevices: end\n");
}

/* "wifi <on|off>", "wifi join <ssid> [<pass>]", "wifi cancel", "wifi forget <ssid>", "wifi scan <on|off>". */
static void wifi_command(const char *args) {
	const ui_actions_t *a = ui_actions();
	char word[16] = "", ssid[64] = "", pass[80] = "";
	int n = a ? sscanf(args, "%15s %63s %79s", word, ssid, pass) : 0;
	if (n < 1) return;
	if (strcmp(word, "on") == 0 || strcmp(word, "off") == 0) a->wifi_set_on(word[1] == 'n');
	else if (strcmp(word, "join") == 0 && n >= 2) a->wifi_join(ssid, n == 3 ? pass : NULL);
	else if (strcmp(word, "cancel") == 0) a->wifi_join_cancel();
	else if (strcmp(word, "forget") == 0 && n >= 2) a->wifi_forget(ssid);
	else if (strcmp(word, "scan") == 0 && n >= 2) a->wifi_scan(strcmp(ssid, "on") == 0);
	else fprintf(stderr, "verify: cannot read \"wifi %s\"\n", args);
	memset(pass, 0, sizeof pass);
}

static void wifistate(void) {
	const ui_actions_t *a = ui_actions();
	ui_wifi_state_t s;
	memset(&s, 0, sizeof s);
	if (a && a->wifi_state) a->wifi_state(&s);
	static const char *const conns[] = {"idle", "connecting", "addressing", "connected"};
	printf("wifistate: on=%d conn=%s ssid=%s ip=%s status=%d\n", s.on, s.conn >= 0 && s.conn < 4 ? conns[s.conn] : "?",
		   s.ssid, s.ip, statusbar_wifi());
}

static void wifinets(void) {
	const ui_actions_t *a = ui_actions();
	ui_wifi_net_t nets[32];
	size_t n = a && a->wifi_networks ? a->wifi_networks(nets, 32) : 0;
	static const char *const secs[] = {"open", "psk", "unsupported"};
	for (size_t i = 0; i < n; i++)
		printf("wifinet: %s arcs=%d sec=%s saved=%d\n", nets[i].ssid, nets[i].arcs,
			   nets[i].security >= 0 && nets[i].security < 3 ? secs[nets[i].security] : "?", nets[i].saved);
	printf("wifinets: end\n");
}

static void dac_line(void) {
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t s;
	memset(&s, 0, sizeof s);
	if (a && a->dac_state) a->dac_state(&s);
	static const char *const phases[] = {[DP_IDLE] = "idle", [DP_STREAMING] = "streaming", [DP_HELD] = "held"};
	printf("dac: on=%d host=%d phase=%s rate=%u refused=%d error=\"%s\" mode=%s volume=%d limit=%d charge=%d\n", s.on,
		   s.host, phases[usbdac_phase()], (unsigned)s.rate, s.refused, s.error,
		   s.mode == UI_DAC_HOST ? "host" : "independent", s.volume, s.limit, s.charge);
}

/* "dacact start|stop|mode <host|independent>|charge <0|1>|limit <n>" (args: after "dacact "). */
static void dac_command(const char *args) {
	const ui_actions_t *a = ui_actions();
	char word[16] = "", arg[32] = "";
	if (!a || sscanf(args, "%15s %31s", word, arg) < 1) return;
	if (strcmp(word, "start") == 0) a->dac_start();
	else if (strcmp(word, "stop") == 0) a->dac_stop();
	else if (strcmp(word, "mode") == 0 && strcmp(arg, "host") == 0) a->dac_set_volume_mode(UI_DAC_HOST);
	else if (strcmp(word, "mode") == 0 && strcmp(arg, "independent") == 0) a->dac_set_volume_mode(UI_DAC_INDEPENDENT);
	else if (strcmp(word, "charge") == 0 && arg[0]) a->dac_set_charge(strcmp(arg, "1") == 0);
	else if (strcmp(word, "limit") == 0 && arg[0]) a->dac_set_limit(atoi(arg));
	else fprintf(stderr, "verify: cannot read \"dacact %s\"\n", args);
}

static const char *const rg_names[] = {"off", "track", "album"};

static void sound_line(void) {
	const ui_actions_t *a = ui_actions();
	ui_sound_t s;
	memset(&s, 0, sizeof s);
	if (a && a->sound_get) a->sound_get(&s);
	printf("sound: rg=%s preamp=%d balance=%d filter=%d high=%d max=%d\n",
		   s.replaygain >= 0 && s.replaygain < 3 ? rg_names[s.replaygain] : "?", s.preamp_tdb, s.balance_db,
		   s.dac_filter, s.high_gain, s.max_volume);
}

/* "sound-set <field> <value>" (args: after "sound-set "). */
static void sound_set_command(const char *args) {
	const ui_actions_t *a = ui_actions();
	char field[16] = "", value[16] = "";
	ui_sound_t s;
	if (!a || !a->sound_get || !a->sound_set || sscanf(args, "%15s %15s", field, value) != 2) {
		fprintf(stderr, "verify: cannot read \"sound-set %s\"\n", args);
		return;
	}
	a->sound_get(&s);
	int v = atoi(value);
	if (strcmp(field, "rg") == 0) {
		s.replaygain = -1;
		for (int i = 0; i < 3; i++)
			if (strcmp(value, rg_names[i]) == 0) s.replaygain = i;
		if (s.replaygain < 0) {
			fprintf(stderr, "verify: cannot read \"sound-set %s\"\n", args);
			return;
		}
	} else if (strcmp(field, "preamp") == 0) {
		s.preamp_tdb = v;
	} else if (strcmp(field, "balance") == 0) {
		s.balance_db = v;
	} else if (strcmp(field, "filter") == 0) {
		s.dac_filter = v;
	} else if (strcmp(field, "high") == 0) {
		s.high_gain = v != 0;
	} else if (strcmp(field, "max") == 0) {
		s.max_volume = v;
	} else if (strcmp(field, "require") == 0) {
		s.require_output = v != 0;
	} else {
		fprintf(stderr, "verify: cannot read \"sound-set %s\"\n", args);
		return;
	}
	a->sound_set(&s);
}

static void eq_line(void) {
	const ui_actions_t *a = ui_actions();
	ui_eq_state_t st = {.active = -1};
	static ui_eq_item_t items[UI_EQ_MAX];
	size_t n = 0;
	if (a && a->eq_state) a->eq_state(&st);
	if (a && a->eq_list) n = a->eq_list(items, UI_EQ_MAX);
	printf("eq: on=%d active=%d count=%zu\n", st.on, st.active, n);
}

static void eqimport_command(const char *path) {
	const ui_actions_t *a = ui_actions();
	char why[160] = "no eq_import action";
	int id = a && a->eq_import ? a->eq_import(path, why, sizeof why) : -1;
	if (id >= 0) printf("eq: imported %d\n", id);
	else printf("eq: refused %s\n", why);
}

static void btdac_line(void) {
	const ui_actions_t *a = ui_actions();
	ui_btdac_state_t s;
	memset(&s, 0, sizeof s);
	if (a && a->btdac_state) a->btdac_state(&s);
	static const char *const phases[] = {[DP_IDLE] = "idle", [DP_STREAMING] = "streaming", [DP_HELD] = "held"};
	const char *state = s.on ? (s.connected ? "connected" : "waiting") : s.starting ? "starting" : "off";
	printf("btdac: on=%d state=%s phase=%s rate=%u codec=%s sender=%s level=%d limit=%d independent=%d playing=%d "
		   "sender_playing=%d error=\"%s\"\n",
		   s.on, state, phases[btdac_phase()], (unsigned)s.rate, s.codec, s.sender, s.level, s.limit, s.independent,
		   s.playing, s.sender_playing, s.error);
}

/* "btdacact start|stop|key up|key down|control playpause|next|prev|limit <n>|level <n>" (args: after "btdacact "). */
static void btdac_command(const char *args) {
	const ui_actions_t *a = ui_actions();
	char word[16] = "", arg[32] = "";
	if (!a || sscanf(args, "%15s %31s", word, arg) < 1) return;
	if (strcmp(word, "start") == 0) a->btdac_start();
	else if (strcmp(word, "stop") == 0) a->btdac_stop();
	else if (strcmp(word, "key") == 0 && strcmp(arg, "up") == 0) player_key(KEY_ACT_VOL_UP);
	else if (strcmp(word, "key") == 0 && strcmp(arg, "down") == 0) player_key(KEY_ACT_VOL_DOWN);
	else if (strcmp(word, "control") == 0 && strcmp(arg, "playpause") == 0) a->btdac_control(BT_CMD_PLAYPAUSE);
	else if (strcmp(word, "control") == 0 && strcmp(arg, "next") == 0) a->btdac_control(BT_CMD_NEXT);
	else if (strcmp(word, "control") == 0 && strcmp(arg, "prev") == 0) a->btdac_control(BT_CMD_PREV);
	else if (strcmp(word, "mode") == 0 && strcmp(arg, "host") == 0) a->btdac_set_volume_mode(UI_DAC_HOST);
	else if (strcmp(word, "mode") == 0 && strcmp(arg, "independent") == 0) a->btdac_set_volume_mode(UI_DAC_INDEPENDENT);
	else if (strcmp(word, "limit") == 0 && arg[0]) a->btdac_set_limit(atoi(arg));
	else if (strcmp(word, "level") == 0 && arg[0]) a->btdac_set_level(atoi(arg));
	else if (strcmp(word, "ldac") == 0 && (strcmp(arg, "on") == 0 || strcmp(arg, "off") == 0)) a->btdac_set_ldac(strcmp(arg, "on") == 0);
	else fprintf(stderr, "verify: cannot read \"btdacact %s\"\n", args);
}

static void night_line(void) {
	const ui_actions_t *a = ui_actions();
	ui_night_t n = {0};
	if (a && a->night_get) a->night_get(&n);
	printf("night: on=%d warmth=%d schedule=%d from=%d to=%d\n", n.on, n.warmth, n.schedule, n.from_min, n.to_min);
}

/* "night-set on <0|1>" / "night-set warmth <n>" (args: after "night-set "). */
static void night_command(const char *args) {
	const ui_actions_t *a = ui_actions();
	char word[16] = "";
	int v = 0;
	if (!a || sscanf(args, "%15s %d", word, &v) != 2) return;
	if (strcmp(word, "on") == 0) a->night_set_on(v != 0);
	else if (strcmp(word, "warmth") == 0) a->night_set_warmth(v, true);
	else fprintf(stderr, "verify: cannot read \"night-set %s\"\n", args);
}

/* The service the sp* commands are about: Spotify, until "spservice tidal" (splist, spplay and splistopen go by the
 * key's "tidal:" instead). */
static sp_service_t sp_svc;

static void spstate(void) {
	const ui_actions_t *a = ui_actions();
	ui_sp_state_t s;
	memset(&s, 0, sizeof s);
	s.liked = -1;
	if (a && a->sp_state) a->sp_state(sp_svc, &s);
	static const char *const names[] = {[UI_SP_WIFI_OFF] = "wifi_off", [UI_SP_NO_NETWORK] = "no_network",
										[UI_SP_SIGNED_OUT] = "signed_out", [UI_SP_CONNECTING] = "connecting",
										[UI_SP_SIGNED_IN] = "signed_in", [UI_SP_STOPPED] = "stopped",
										[UI_SP_OFFLINE] = "offline", [UI_SP_NOT_PREMIUM] = "not_premium"};
	printf("spstate: account=%s user=%s helper=%d quality=%d liked=%d\n", s.state <= UI_SP_NOT_PREMIUM ? names[s.state] : "?",
		   s.user, sp_helper_running(sp_svc) ? 1 : 0, s.quality, s.liked);
	if (s.code[0] || s.code_failed) printf("spcode: %s %s failed=%d\n", s.code, s.url, s.code_failed);
}

static const char *const ls_phases[] = {[UI_LS_NO_CARD] = "no_card", [UI_LS_WIFI_STARTING] = "wifi_starting",
	[UI_LS_NO_NETWORK] = "no_network", [UI_LS_FAILED] = "failed", [UI_LS_STARTING] = "starting",
	[UI_LS_WAITING] = "waiting", [UI_LS_OFFER] = "offer",
	[UI_LS_RECEIVING] = "receiving", [UI_LS_FINISHED] = "finished"};
#define LS_PHASES (sizeof ls_phases / sizeof ls_phases[0])

static ui_ls_phase_t ls_phase(void) {
	const ui_actions_t *a = ui_actions();
	ui_ls_state_t s;
	memset(&s, 0, sizeof s);
	if (a && a->ls_state) a->ls_state(&s);
	return s.phase;
}

static void lsstate(void) {
	const ui_actions_t *a = ui_actions();
	ui_ls_state_t s;
	memset(&s, 0, sizeof s);
	if (a && a->ls_state) a->ls_state(&s);
	printf("lsstate: phase=%s helper=%d files=%d/%d bytes=%llu/%llu result=%s\n",
		   (size_t)s.phase < LS_PHASES ? ls_phases[s.phase] : "?", lsend_helper_running() ? 1 : 0, s.files_done,
		   s.files_total, (unsigned long long)s.bytes_done, (unsigned long long)s.bytes_total, s.result);
}

static void picked(const char *abs) {
	printf("picked: %s\n", abs ? abs : "none");
	fflush(stdout);
}

static void queueadd(const char *args) {
	const ui_actions_t *a = ui_actions();
	char line[600], *save = NULL;
	snprintf(line, sizeof line, "%s", args);
	const char *mode = strtok_r(line, " ", &save), *paths[32];
	size_t n = 0;
	for (char *p; n < 32 && (p = strtok_r(NULL, " ", &save));) paths[n++] = p;
	bool next = mode && strcmp(mode, "next") == 0;
	if (!a || !a->queue_add || !mode || (!next && strcmp(mode, "end") != 0) || n == 0) {
		fprintf(stderr, "verify: cannot read \"queueadd %s\"\n", args);
		return;
	}
	printf("queueadd: %s\n", a->queue_add(paths, n, next, NULL) ? "ok" : "refused");
}

static void queuemove(const char *args) {
	const ui_actions_t *a = ui_actions();
	size_t from, to;
	if (!a || !a->queue_move || sscanf(args, "%zu %zu", &from, &to) != 2) {
		fprintf(stderr, "verify: cannot read \"queuemove %s\"\n", args);
		return;
	}
	printf("queuemove: %s\n", a->queue_move(from, to) ? "ok" : "refused");
}

static void queue_lines(void) {
	const ui_actions_t *a = ui_actions();
	if (!a || !a->queue_count || !a->queue_path || !a->queue_current) return;
	size_t n = a->queue_count();
	for (size_t i = 0; i < n; i++) {
		const char *p = a->queue_path(i);
		printf("queued: %zu %s\n", i, p ? p : "(none)");
	}
	printf("queue: n=%zu current=%zu\n", n, a->queue_current());
}

static void splist(const char *key) {
	const ui_actions_t *a = ui_actions();
	const ui_sp_item_t *items = NULL;
	size_t n = 0;
	static const char *const names[] = {[UI_SP_LOADING] = "loading", [UI_SP_READY] = "ready", [UI_SP_FAILED] = "failed"};
	ui_sp_list_t st = a && a->sp_list ? a->sp_list(key, &items, &n) : UI_SP_FAILED;
	printf("splist: %s n=%zu\n", names[st], n);
	for (size_t i = 0; i < n; i++) printf("spitem: %s %s playable=%d\n", items[i].id, items[i].title, items[i].playable);
}

static bool counted_timer(lv_timer_t *t) {
	return !lv_timer_get_paused(t) && t != v.step_timer && t != v.sdl_timer && t != alive_timer();
}

static void timers(void) {
	size_t n = 0;
	for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t))
		if (counted_timer(t)) n++;
	printf("timers: %zu\n", n);
	for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t))
		if (counted_timer(t)) printf("timer: %u\n", (unsigned)t->period);
}

/* "uevent <action> <subsystem> <devname> [KEY=VALUE ...]" (args: after "uevent "). */
static void send_uevent(const char *args) {
	char copy[512], buf[1024];
	snprintf(copy, sizeof copy, "%s", args);
	char *save = NULL;
	const char *action = strtok_r(copy, " ", &save);
	const char *subsystem = strtok_r(NULL, " ", &save);
	const char *devname = strtok_r(NULL, " ", &save);
	if (!action || !subsystem || !devname) {
		fprintf(stderr, "verify: uevent: <action> <subsystem> <devname> [KEY=VALUE ...]\n");
		return;
	}
	size_t n = 0;
	int w = snprintf(buf, sizeof buf, "%s@/devices/verify/%s", action, devname);
	n = (size_t)w + 1;
	w = snprintf(buf + n, sizeof buf - n, "ACTION=%s", action);
	n += (size_t)w + 1;
	w = snprintf(buf + n, sizeof buf - n, "SUBSYSTEM=%s", subsystem);
	n += (size_t)w + 1;
	w = snprintf(buf + n, sizeof buf - n, "DEVNAME=%s", devname);
	n += (size_t)w + 1;
	if (strcmp(subsystem, "power_supply") == 0) {
		w = snprintf(buf + n, sizeof buf - n, "POWER_SUPPLY_NAME=%s", devname);
		n += (size_t)w + 1;
	}
	for (const char *kv; (kv = strtok_r(NULL, " ", &save)) && n + strlen(kv) + 1 < sizeof buf;) {
		memcpy(buf + n, kv, strlen(kv) + 1);
		n += strlen(kv) + 1;
	}
	uevent_msg_t m;
	if (uevent_parse(buf, n, &m)) system_uevent(&m);
	else fprintf(stderr, "verify: uevent: cannot parse \"%s\"\n", args);
}

/* "udc <state words>": the fixture's state file, then a udc change uevent. */
static void udc_state(const char *words) {
	const char *root = getenv("R1_UDC");
	DIR *d = root && *root ? opendir(root) : NULL;
	struct dirent *e = NULL;
	while (d && (e = readdir(d)) && e->d_name[0] == '.') {
	}
	if (!d || !e) {
		fprintf(stderr, "verify: udc: no entry in R1_UDC\n");
		if (d) closedir(d);
		return;
	}
	char path[1024], args[300];
	snprintf(path, sizeof path, "%s/%s/state", root, e->d_name);
	snprintf(args, sizeof args, "change udc %s", e->d_name);
	closedir(d);
	FILE *f = fopen(path, "w");
	if (!f) {
		fprintf(stderr, "verify: udc: cannot write %s\n", path);
		return;
	}
	fprintf(f, "%s\n", words);
	fclose(f);
	send_uevent(args);
}

/* The scripted pointer, from the action under way and the time into it, which begins at its first read. */
static void verify_read(lv_indev_t *indev, lv_indev_data_t *data) {
	(void)indev;
	bool pressed = false, gesture = true;
	if (!v.read) { /* up to a read period late: from here */
		v.t0 = lv_tick_get();
		v.el = 0;
	}
	uint32_t el = lv_tick_elaps(v.t0);
	if (v.act == ACT_TAP) {
		pressed = el < TAP_MS;
		v.last = (lv_point_t){v.x0, v.y0};
	} else if (v.act == ACT_TAPS) { /* x1 taps, one every ms: pressed for the first half; no half is left out */
		uint32_t half = (uint32_t)v.ms / 2, next = (v.el / half + 1) * half;
		if (el >= next + half) {
			v.t0 += el - next;
			el = next;
		}
		pressed = el / half < 2 * (uint32_t)v.x1 && el / half % 2 == 0;
		v.last = (lv_point_t){v.x0, v.y0};
	} else if (v.act == ACT_HOLD) {
		pressed = el < (uint32_t)v.ms;
		v.last = (lv_point_t){v.x0, v.y0};
	} else if (v.act == ACT_DRAG) {
		if (el > v.el + DRAG_STEP_MS) {
			v.t0 += el - v.el - DRAG_STEP_MS;
			el = v.el + DRAG_STEP_MS;
		}
		pressed = el < (uint32_t)v.ms + HOLD_MS;
		int32_t f = el < (uint32_t)v.ms ? (int32_t)el : v.ms;
		v.last = (lv_point_t){v.x0 + (v.x1 - v.x0) * f / v.ms, v.y0 + (v.y1 - v.y0) * f / v.ms};
	} else {
		gesture = false;
		if (v.finger) {
			pressed = true;
			v.last = v.finger_at;
		}
	}
	v.read = true;
	v.el = el;
	v.finger_read = true;
	bool over = v.act != ACT_TAPS || el / ((uint32_t)v.ms / 2) >= 2 * (uint32_t)v.x1 - 1;
	if (gesture && !pressed && over && !v.released) {
		v.released = true;
		v.released_at = lv_tick_get();
	}
	data->point = v.last;
	data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

/* The pointer is still to be read: a gesture's press or release, or where `finger` put it. Never while it sleeps. */
static bool unread(void) {
	if (!v.pointer || lv_timer_get_paused(lv_indev_get_read_timer(v.pointer))) return false;
	if (lv_tick_elaps(v.t0) >= v.dur + UNREAD_MAX_MS) return false;
	if (v.act == ACT_TAP || v.act == ACT_TAPS || v.act == ACT_DRAG || v.act == ACT_HOLD)
		return !v.released || lv_tick_elaps(v.released_at) < SETTLE_MS / 2;
	return v.act == ACT_WAIT && !v.finger_read;
}

/* The wait's time is up: longer by what koto's other threads and its helpers have waited for a core since it began?
 * Not between the parts of a hold or a double press, which the script itself times. */
static void wait_more(void) {
	if (v.ms < WAIT_MORE_MIN_MS) return;
	const char *next = v.next < v.n ? v.lines[v.next] : "";
	if (strncmp(next, "key ", 4) == 0 || strncmp(next, "finger ", 7) == 0) return;
	uint32_t ms = (uint32_t)(corewait_since(getpid(), SCAN_THREAD) / 1000000u);
	if (ms > WAIT_MORE_MAX_MS - v.more) ms = WAIT_MORE_MAX_MS - v.more;
	v.more += ms;
	if (ms) ui_toast_more(ms); /* what the wait is there to see stays as much longer */
	v.dur += ms;
}

static void put_be32(FILE *f, uint32_t x) {
	uint8_t b[4] = {x >> 24, x >> 16, x >> 8, x};
	fwrite(b, 1, 4, f);
}

static uint32_t crc32_of(uint32_t crc, const uint8_t *p, size_t n) {
	crc = ~crc;
	while (n--) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++)
			crc = crc >> 1 ^ (0xedb88320u & -(crc & 1));
	}
	return ~crc;
}

static void chunk(FILE *f, const char *type, const uint8_t *data, size_t n) {
	put_be32(f, (uint32_t)n);
	fwrite(type, 1, 4, f);
	fwrite(data, 1, n, f);
	put_be32(f, crc32_of(crc32_of(0, (const uint8_t *)type, 4), data, n));
}

/* An 8-bit RGB PNG of the frame, its zlib stream in stored blocks. */
static bool write_png(const char *path, const lv_draw_buf_t *b) {
	uint32_t w = b->header.w, h = b->header.h, row = 1 + 3 * w;
	size_t raw_n = (size_t)row * h, blocks = (raw_n + 65534) / 65535;
	uint8_t *raw = malloc(raw_n), *z = malloc(2 + raw_n + 5 * blocks + 4);
	FILE *f = fopen(path, "wb");
	bool ok = raw && z && f;
	for (uint32_t y = 0; ok && y < h; y++) {
		const uint8_t *src = b->data + (size_t)y * b->header.stride;
		uint8_t *d = raw + (size_t)y * row;
		*d++ = 0; /* filter: none */
		for (uint32_t x = 0; x < w; x++, d += 3) {
#if LV_COLOR_DEPTH == 16
			uint16_t p = ((const uint16_t *)src)[x];
			d[0] = (p >> 11 & 31) * 255 / 31;
			d[1] = (p >> 5 & 63) * 255 / 63;
			d[2] = (p & 31) * 255 / 31;
#else
			d[0] = src[4 * x + 2];
			d[1] = src[4 * x + 1];
			d[2] = src[4 * x];
#endif
		}
	}
	if (ok) {
		size_t zn = 0;
		z[zn++] = 0x78;
		z[zn++] = 0x01;
		uint32_t a = 1, s = 0;
		for (size_t off = 0; off < raw_n; off += 65535) {
			size_t len = raw_n - off < 65535 ? raw_n - off : 65535;
			z[zn++] = off + len == raw_n;
			z[zn++] = len & 0xff;
			z[zn++] = len >> 8;
			z[zn++] = ~len & 0xff;
			z[zn++] = (~len >> 8) & 0xff;
			memcpy(z + zn, raw + off, len);
			zn += len;
		}
		for (size_t i = 0; i < raw_n; i++) {
			a = (a + raw[i]) % 65521;
			s = (s + a) % 65521;
		}
		uint32_t adler = s << 16 | a;
		uint8_t ab[4] = {adler >> 24, adler >> 16, adler >> 8, adler};
		memcpy(z + zn, ab, 4);
		zn += 4;
		uint8_t ihdr[13] = {w >> 24, w >> 16, w >> 8, w, h >> 24, h >> 16, h >> 8, h, 8, 2, 0, 0, 0};
		fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
		chunk(f, "IHDR", ihdr, sizeof ihdr);
		chunk(f, "IDAT", z, zn);
		chunk(f, "IEND", NULL, 0);
		ok = !ferror(f);
	}
	if (f && fclose(f) != 0) ok = false;
	if (f && !ok) remove(path); /* no partial file */
	free(raw);
	free(z);
	return ok;
}

static void shot(const char *path) {
	lv_refr_now(v.disp);
	lv_draw_buf_t *b = lv_display_get_buf_active(v.disp);
	bool ok = b && b->header.w == 480 && b->header.h == 800 && write_png(path, b);
	printf("verify: shot %s%s\n", path, ok ? "" : " FAILED");
}

static void dump_labels(lv_obj_t *o, bool geometry) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
	if (lv_obj_check_type(o, &lv_label_class) && lv_obj_is_visible(o)) {
		const char *t = lv_label_get_text(o);
		if (t && *t) {
			lv_area_t a;
			lv_obj_get_coords(o, &a);
			if (geometry) printf("dumpg: %d %d %d %d %s\n", (int)a.x1, (int)a.y1, (int)lv_area_get_width(&a), (int)lv_area_get_height(&a), t);
			else printf("dump: %d %s\n", (int)a.y1, t);
		}
	}
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
		dump_labels(lv_obj_get_child(o, (int32_t)i), geometry);
}

/* The first visible label under o whose text is text, or NULL. */
static lv_obj_t *find_label(lv_obj_t *o, const char *text) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
	if (lv_obj_check_type(o, &lv_label_class) && strcmp(lv_label_get_text(o), text) == 0) return o;
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
		lv_obj_t *l = find_label(lv_obj_get_child(o, (int32_t)i), text);
		if (l) return l;
	}
	return NULL;
}

/* The open sheet's row with that text: the label's nearest clickable ancestor gets the click. Laid out first: a
 * label cut with dots holds "..." until then. */
static void sheettap(const char *text) {
	lv_refr_now(v.disp);
	lv_obj_t *o = sheet_is_open() && sheet_root() ? find_label(sheet_root(), text) : NULL;
	while (o && !lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE))
		o = lv_obj_get_parent(o);
	printf("sheettap: %s\n", o ? "ok" : "none");
	fflush(stdout);
	if (o) lv_obj_send_event(o, LV_EVENT_CLICKED, NULL);
}

/* reveal's band: under the status and top bars, above the mini player's place (KIT_BOTTOM_INSET). */
#define REVEAL_TOP (KIT_STATUS_H + KIT_TOPBAR_H)
#define REVEAL_BOTTOM (800 - 92)

/* The first scrollable descendant of o (o included) that can still scroll down, or NULL. */
static lv_obj_t *scroller_down(lv_obj_t *o) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) && lv_obj_get_scroll_bottom(o) > 0) return o;
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
		lv_obj_t *s = scroller_down(lv_obj_get_child(o, (int32_t)i));
		if (s) return s;
	}
	return NULL;
}

/* The nearest ancestor of o that scrolls (its content is taller than it), or NULL. */
static lv_obj_t *scroller_of(lv_obj_t *o) {
	for (lv_obj_t *p = lv_obj_get_parent(o); p; p = lv_obj_get_parent(p))
		if (lv_obj_has_flag(p, LV_OBJ_FLAG_SCROLLABLE) && lv_obj_get_scroll_top(p) + lv_obj_get_scroll_bottom(p) > 0)
			return p;
	return NULL;
}

/* The label of that text on the open sheet (when it has one), else Now Playing while it is open, else the page on
 * top, scrolled whole into the band with no animation (a list's rows not made yet are reached a half page at a
 * time), laid out; false when there is none. The same script lands on the same place in every run, whatever the
 * load. */
static bool reveal(const char *text, lv_area_t *at) {
	const nav_screen_t *cur = nav_current();
	lv_obj_t *root = nowplaying_top_root() ? nowplaying_top_root() : cur ? cur->root : NULL;
	lv_refr_now(v.disp);
	if (sheet_is_open() && sheet_root() && find_label(sheet_root(), text)) root = sheet_root(); /* not one going */
	if (!root) return false;
	for (int tries = 0; tries < 200; tries++) {
		lv_refr_now(v.disp); /* a bind's text and a label's dots are laid out */
		lv_obj_t *l = find_label(root, text);
		if (l) {
			lv_obj_get_coords(l, at);
			lv_obj_t *sc = scroller_of(l);
			bool in_band = at->y1 >= REVEAL_TOP && at->y2 < REVEAL_BOTTOM;
			if (!sc || in_band) return lv_obj_is_visible(l);
			int32_t dy = (REVEAL_TOP + REVEAL_BOTTOM) / 2 - (at->y1 + at->y2) / 2;
			int32_t before = lv_obj_get_scroll_y(sc);
			lv_obj_scroll_by_bounded(sc, 0, dy, LV_ANIM_OFF);
			if (lv_obj_get_scroll_y(sc) == before) return false; /* at an end, and still outside the band */
			continue;
		}
		lv_obj_t *sc = scroller_down(root); /* not made, or not shown yet: further down */
		if (!sc) return false;
		lv_obj_scroll_by_bounded(sc, 0, -(REVEAL_BOTTOM - REVEAL_TOP) / 2, LV_ANIM_OFF);
	}
	return false;
}

static uint32_t count_objs(lv_obj_t *o) {
	uint32_t n = 1;
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
		n += count_objs(lv_obj_get_child(o, (int32_t)i));
	return n;
}

/* The roots dump reads, in its order: the lock screen, the recap, the Control Panel or the page on top (and Now
 * Playing, the status bar), then the open sheet, the power page, the toast and the scan's pill. */
static size_t dump_roots(lv_obj_t **r) {
	const nav_screen_t *s = nav_current();
	lv_obj_t *top = nowplaying_top_root();
	size_t n = 0;
	if (lockscreen_is_up()) { /* over everything but the status bar (and the top layer's sheet and toast) */
		r[n++] = lockscreen_root();
		if (statusbar_root()) r[n++] = statusbar_root();
	} else if (recapview_is_open()) { /* the recap's stories: over everything else, the status bar too */
		r[n++] = recapview_root();
	} else if (cpanel_is_open()) { /* over the page and Now Playing, which are left out */
		r[n++] = cpanel_root();
		if (statusbar_root()) r[n++] = statusbar_root();
	} else if (top) r[n++] = top;
	else {
		if (nav_leaving()) r[n++] = nav_leaving()->root; /* a page slide's other page */
		if (s) r[n++] = s->root;
		if (statusbar_root()) r[n++] = statusbar_root(); /* Now Playing covers it */
	}
	if (sheet_is_open()) r[n++] = sheet_root(); /* the sheet is on the top layer */
	if (powerpage_is_open()) r[n++] = powerpage_root(); /* over everything, on the top layer */
	if (ui_toast_obj()) r[n++] = ui_toast_obj(); /* and so is the toast (hidden: not dumped) */
	if (ui_pill_obj()) r[n++] = ui_pill_obj(); /* and the scan's pill */
	return n;
}

static void dump(bool geometry) {
	lv_obj_t *r[8];
	lv_refr_now(v.disp); /* lays out what the last bind moved */
	size_t n = dump_roots(r);
	for (size_t i = 0; i < n; i++) dump_labels(r[i], geometry);
	printf("%s: end\n", geometry ? "dumpg" : "dump");
}

/* Every vertical scroller under o that has somewhere to scroll (not hidden, scrollable, content taller than it), up
 * to max, outermost first. */
static size_t scrollers(lv_obj_t *o, lv_obj_t **out, size_t n, size_t max) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return n;
	if (n < max && lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) && lv_obj_get_scroll_top(o) + lv_obj_get_scroll_bottom(o) > 0)
		out[n++] = o;
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
		n = scrollers(lv_obj_get_child(o, (int32_t)i), out, n, max);
	return n;
}

/* dumpall: dump, for every scroller of the screen on top: at its top, then half its height further down, no
 * animation, until its end (a list's rows not made yet are made as reveal does), then put back where it was. The
 * labels are the union of the passes, as `dump:` lines, then "dumpall: end". */
static void dump_all(void) {
	lv_obj_t *r[8], *sc[16];
	lv_refr_now(v.disp);
	size_t nr = dump_roots(r), ns = 0;
	for (size_t i = 0; i < nr; i++) ns = scrollers(r[i], sc, ns, 16);
	for (size_t i = 0; i < nr; i++) dump_labels(r[i], false);
	for (size_t k = 0; k < ns; k++) {
		int32_t home = lv_obj_get_scroll_y(sc[k]), step = lv_obj_get_height(sc[k]) / 2;
		if (step < 50) step = 50;
		lv_obj_scroll_by_bounded(sc[k], 0, 1000000, LV_ANIM_OFF); /* to the top */
		for (int pass = 0; pass < 400; pass++) {
			lv_refr_now(v.disp);
			size_t nr2 = dump_roots(r);
			for (size_t i = 0; i < nr2; i++) dump_labels(r[i], false);
			if (lv_obj_get_scroll_bottom(sc[k]) <= 0) break;
			int32_t before = lv_obj_get_scroll_y(sc[k]);
			lv_obj_scroll_by_bounded(sc[k], 0, -step, LV_ANIM_OFF);
			if (lv_obj_get_scroll_y(sc[k]) == before) break;
		}
		lv_obj_scroll_by_bounded(sc[k], 0, lv_obj_get_scroll_y(sc[k]) - home, LV_ANIM_OFF);
	}
	lv_refr_now(v.disp);
	printf("dumpall: end\n");
}

/* ---- the podcasts (podcasts.h) ---- */

static const char *const pod_busy_names[] = {[POD_IDLE] = "idle", [POD_SEARCHING] = "searching",
	[POD_CHECKING] = "checking", [POD_IMPORTING] = "importing", [POD_DOWNLOADING] = "downloading"};
#define POD_BUSY_NAMES (sizeof pod_busy_names / sizeof pod_busy_names[0])

static void pod_changed(void) {
	printf("pod: changed\n");
	fflush(stdout);
}

static bool pod_have(int64_t id, uint64_t bytes) {
	uint64_t have = 0;
	return pod_downloading(id, &have, NULL) && have >= bytes;
}

/* A `pod ...`, `podwait` or `podhave` line; false when it is none of them. */
static bool pod_line(const char *l) {
	char arg[512];
	long long id, bytes;
	int x;
	if (strncmp(l, "pod search ", 11) == 0) {
		pod_search(l + 11);
	} else if (strncmp(l, "pod subscribe ", 14) == 0) {
		pod_subscribe(l + 14);
	} else if (strcmp(l, "pod refresh") == 0) {
		pod_refresh();
	} else if (strncmp(l, "pod import ", 11) == 0) {
		pod_import(l + 11);
	} else if (sscanf(l, "pod download %lld", &id) == 1) {
		printf("pod: download %lld %s\n", id, pod_download(id) ? "ok" : "refused");
	} else if (sscanf(l, "pod cancel %lld", &id) == 1) {
		pod_cancel(id);
	} else if (sscanf(l, "pod delete %lld", &id) == 1) {
		printf("pod: delete %lld %s\n", id, pod_delete_download(id) ? "ok" : "failed");
	} else if (sscanf(l, "pod unsubscribe %lld %d", &id, &x) == 2) {
		printf("pod: unsubscribe %lld %s\n", id, pod_unsubscribe(id, x != 0) ? "ok" : "failed");
	} else if (strcmp(l, "pod state") == 0) {
		int i, n;
		pod_busy_t b = pod_busy(&i, &n);
		printf("podstate: busy=%s i=%d n=%d\n", pod_busy_names[b], i, n);
	} else if (strcmp(l, "pod results") == 0) {
		const pod_result_t *r;
		size_t n = pod_results(&r);
		for (size_t i = 0; i < n; i++)
			printf("podresult: %d %s %s %s\n", r[i].followed ? 1 : 0, r[i].cover_key[0] ? r[i].cover_key : "-",
				   r[i].feed, r[i].title);
		printf("podresults: %zu\n", n);
	} else if (sscanf(l, "pod dl %lld", &id) == 1) {
		uint64_t have, total;
		bool on = pod_downloading(id, &have, &total);
		printf("poddl: %lld %d %llu %llu\n", id, on ? 1 : 0, (unsigned long long)have, (unsigned long long)total);
	} else if (strcmp(l, "pod files") == 0) {
		char(*paths)[512];
		size_t n = pod_opml_files(&paths);
		for (size_t i = 0; i < n; i++) printf("podfile: %s\n", paths[i]);
		printf("podfiles: %zu\n", n);
		free(paths);
	} else if (strcmp(l, "pod importsheet") == 0) {
		pod_import_sheet();
	} else if (strcmp(l, "pod listen") == 0) {
		pod_listen(pod_changed);
	} else if (sscanf(l, "podwait %63s %d", arg, &v.ms) == 2 && v.ms >= 0) {
		size_t k = 0;
		while (k < POD_BUSY_NAMES && strcmp(pod_busy_names[k], arg) != 0) k++;
		if (k == POD_BUSY_NAMES) {
			fprintf(stderr, "verify: no podcasts state %s\n", arg);
			return true;
		}
		v.act = ACT_PODWAIT;
		v.x0 = (int)k;
		v.dur = (uint32_t)v.ms;
	} else if (sscanf(l, "podhave %lld %lld %d", &id, &bytes, &v.ms) == 3 && v.ms >= 0) {
		v.act = ACT_PODHAVE;
		v.x0 = (int)id;
		v.y0 = (int)bytes;
		v.dur = (uint32_t)v.ms;
	} else {
		return false;
	}
	return true;
}

/* ---- koto's updates (update.h) ---- */

static const char *const upd_phases[] = {[UI_UPDATE_NONE] = "none", [UI_UPDATE_CHECKING] = "checking",
	[UI_UPDATE_FOUND] = "found", [UI_UPDATE_DOWNLOADING] = "downloading", [UI_UPDATE_READY] = "ready"};

/* An `update...` line; false when it is none of them. */
static bool update_line(const char *l) {
	char phase[16];
	ui_update_t u;
	update_state(&u);
	if (strcmp(l, "updatestate") == 0) {
		printf("updatestate: phase=%s version=%s have=%llu size=%llu auto=%d\n", upd_phases[u.phase], u.version,
			(unsigned long long)u.have, (unsigned long long)u.size, u.auto_check);
		return true;
	}
	if (sscanf(l, "updatewait %15s %d", phase, &v.ms) != 2 || v.ms < 0) return false;
	for (int i = 0; i <= UI_UPDATE_READY; i++)
		if (strcmp(phase, upd_phases[i]) == 0) {
			v.x0 = i;
			v.act = ACT_UPDWAIT;
			v.t0 = lv_tick_get();
			v.dur = (uint32_t)v.ms;
			return true;
		}
	return false;
}

/* ---- Last.fm (lastfm.h) ---- */

enum { LF_IDLE = -1, LF_SENDING = -2 }; /* lastfmwait's x0; from 0, that many plays wait */

static bool lf_wait_met(int what) {
	ui_lastfm_t s;
	lastfm_state(&s);
	if (what == LF_IDLE) return !s.sending && !s.signing_in;
	if (what == LF_SENDING) return s.sending;
	return s.waiting == (size_t)what;
}

static void lfwait_print(int what, bool met) {
	if (what == LF_IDLE) printf("lastfmwait: idle %s\n", met ? "ok" : "timeout");
	else if (what == LF_SENDING) printf("lastfmwait: sending %s\n", met ? "ok" : "timeout");
	else printf("lastfmwait: waiting=%d %s\n", what, met ? "ok" : "timeout");
}

/* A `lastfm...` line; false when it is none of them. */
static bool lastfm_line(const char *l) {
	char user[128], pass[128];
	int n;
	if (sscanf(l, "lastfm-signin %127s %127s", user, pass) == 2) {
		lastfm_sign_in(user, pass);
	} else if (strcmp(l, "lastfm-send") == 0) {
		lastfm_send_now();
	} else if (strcmp(l, "lastfm-signout") == 0) {
		lastfm_sign_out();
	} else if (strcmp(l, "lastfm-auto on") == 0 || strcmp(l, "lastfm-auto off") == 0) {
		lastfm_set_auto(l[13] == 'n');
	} else if (strcmp(l, "lastfm-clear") == 0) {
		lastfm_clear();
	} else if (strcmp(l, "lastfm-clear-rejected") == 0) {
		lastfm_clear_rejected();
	} else if (strcmp(l, "lastfmstate") == 0) {
		ui_lastfm_t s;
		lastfm_state(&s);
		printf("lastfm: signed_in=%d stale=%d sending=%d signing_in=%d auto=%d user=%s waiting=%zu rejected=%d "
			   "last_sent=%lld problem=%s signin_msg=%s\n", s.signed_in, s.stale, s.sending, s.signing_in, s.auto_send,
			   s.user, s.waiting, s.rejected, (long long)s.last_sent, s.problem, s.signin_msg);
	} else if (sscanf(l, "lastfmwait idle %d", &v.ms) == 1 && v.ms >= 0) {
		v.x0 = LF_IDLE;
	} else if (sscanf(l, "lastfmwait sending %d", &v.ms) == 1 && v.ms >= 0) {
		v.x0 = LF_SENDING;
	} else if (sscanf(l, "lastfmwait waiting=%d %d", &n, &v.ms) == 2 && n >= 0 && v.ms >= 0) {
		v.x0 = n;
	} else {
		return false;
	}
	if (strncmp(l, "lastfmwait", 10) == 0) {
		v.act = ACT_LFWAIT;
		v.dur = (uint32_t)v.ms;
	}
	return true;
}

/* ---- the radio (radio.h) ---- */

static const char *const radio_plays[] = {[UI_RADIO_IDLE] = "idle", [UI_RADIO_CONNECTING] = "connecting",
										  [UI_RADIO_PLAYING] = "playing", [UI_RADIO_RECONNECTING] = "reconnecting"};
static const char *const radio_searches[] = {[UI_RADIO_SEARCH_NONE] = "none", [UI_RADIO_SEARCH_SEARCHING] = "searching",
											 [UI_RADIO_SEARCH_DONE] = "done", [UI_RADIO_SEARCH_FAILED] = "failed"};
#define RADIO_SEARCHED 4 /* radiowait's x0 past the play states */

static bool radio_wait_met(int what) {
	ui_radio_t s;
	radio_ui_state(&s);
	if (what == RADIO_SEARCHED) return s.search == UI_RADIO_SEARCH_DONE || s.search == UI_RADIO_SEARCH_FAILED;
	return s.play == what;
}

static void radiowait_print(int what, bool met) {
	printf("radiowait: %s %s\n", what == RADIO_SEARCHED ? "searched" : radio_plays[what], met ? "ok" : "timeout");
}

/* A `radio...` line; false when it is none of them. */
static bool radio_line(const char *l) {
	char arg[64];
	if (strncmp(l, "radio-search ", 13) == 0) {
		radio_ui_search(l + 13);
	} else if (sscanf(l, "radio-play %63s", arg) == 1) {
		radio_ui_play(arg);
	} else if (sscanf(l, "radio-save %63s", arg) == 1) {
		radio_ui_save(arg);
	} else if (sscanf(l, "radio-unsave %63s", arg) == 1) {
		radio_ui_unsave(arg);
	} else if (strncmp(l, "radio-order ", 12) == 0) {
		static char buf[200 * 41];
		const char *uuids[200];
		size_t n = 0;
		snprintf(buf, sizeof buf, "%s", l + 12);
		for (char *save = NULL, *u = strtok_r(buf, ",", &save); u && n < 200; u = strtok_r(NULL, ",", &save))
			uuids[n++] = u;
		radio_ui_order(uuids, n);
	} else if (strcmp(l, "radiostate") == 0) {
		ui_radio_t s;
		radio_ui_state(&s);
		int failures;
		bool child, ours;
		radio_verify(&failures, &child, &ours);
		ui_station_t *list = malloc(200 * sizeof *list);
		size_t results = list ? radio_ui_results(list, 200) : 0, stations = list ? radio_ui_stations(list, 200) : 0;
		free(list);
		printf("radio: play=%s station=%s title=%s failures=%d child=%d wifi_ours=%d results=%zu stations=%zu search=%s\n",
			   radio_plays[s.play], s.uuid, s.title, failures, child, ours, results, stations, radio_searches[s.search]);
	} else if (sscanf(l, "radiowait %63s %d", arg, &v.ms) == 2 && v.ms >= 0) {
		int what = strcmp(arg, "searched") == 0 ? RADIO_SEARCHED : -1;
		for (int i = 0; what < 0 && i < 4; i++)
			if (strcmp(radio_plays[i], arg) == 0) what = i;
		if (what < 0) return false;
		v.act = ACT_RADIOWAIT;
		v.x0 = what;
		v.dur = (uint32_t)v.ms;
	} else {
		return false;
	}
	return true;
}

/* A finger down dy below the label's centre, the label in the middle of its list if that can scroll so far. */
static void fingeron(int dy, const char *text) {
	lv_area_t a;
	lv_obj_t *root = nav_current() ? nav_current()->root : NULL, *l, *sc;
	if (!root || !reveal(text, &a) || !(l = find_label(root, text))) {
		printf("fingeron: none\n");
		return;
	}
	if ((sc = scroller_of(l))) {
		lv_obj_scroll_by_bounded(sc, 0, (REVEAL_TOP + REVEAL_BOTTOM) / 2 - (a.y1 + a.y2) / 2, LV_ANIM_OFF);
		lv_refr_now(v.disp);
		if ((l = find_label(root, text))) lv_obj_get_coords(l, &a);
	}
	v.finger = true;
	v.finger_read = false;
	v.finger_at = (lv_point_t){(a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2 + dy};
	printf("fingeron: %d %d\n", (int)v.finger_at.x, (int)v.finger_at.y);
}

/* A tap on the label from here, or "tapon: none". */
static void tapon(const char *text) {
	lv_area_t a;
	if (!reveal(text, &a)) {
		printf("tapon: none\n");
		return;
	}
	v.t0 = lv_tick_get();
	v.read = v.released = false;
	v.el = 0;
	v.x0 = (a.x1 + a.x2) / 2;
	v.y0 = (a.y1 + a.y2) / 2;
	v.act = ACT_TAP;
	v.dur = TAP_MS + SETTLE_MS;
	printf("tapon: %d %d\n", v.x0, v.y0);
}

/* Runs lines until one takes time. */
/* A label of that text shows now, wherever dump would find it; nothing is scrolled. */
static bool shown(const char *text) {
	lv_obj_t *r[8];
	lv_refr_now(v.disp);
	size_t n = dump_roots(r);
	for (size_t i = 0; i < n; i++) {
		lv_obj_t *l = find_label(r[i], text);
		if (l && lv_obj_is_visible(l)) return true;
	}
	return false;
}

static void step(lv_timer_t *t) {
	if ((v.act == ACT_HOLD || v.act == ACT_DRAG) && v.mid_shot[0] && lv_tick_elaps(v.t0) >= (uint32_t)v.ms / 2) {
		shot(v.mid_shot);
		fflush(stdout);
		v.mid_shot[0] = '\0';
	}
	if (v.act == ACT_AWAIT) {
		bool met = v.x1 == 3   ? shown(v.wait_path)
				   : v.x1 == 2 ? !ui_scanning() && !(ui_library() && library_scan_running(ui_library()))
				   : v.x1 ? pagebg_settled()
						  : ui_is_playing() == (v.x0 != 0);
		if (!met && lv_tick_elaps(v.t0) < v.dur) return;
		if (!met) printf("await: timed out\n");
		v.dur = 0; /* done: on to the next line */
	}
	if (v.act == ACT_TAPWAIT) {
		const char *text = v.lines[v.next - 1] + 8;
		lv_area_t a;
		if (!reveal(text, &a) && lv_tick_elaps(v.t0) < v.dur) return;
		v.act = ACT_NONE;
		tapon(text);
		if (v.act == ACT_TAP) return;
	}
	if (v.act == ACT_PODWAIT) {
		bool met = pod_busy(NULL, NULL) == (pod_busy_t)v.x0;
		if (!met && lv_tick_elaps(v.t0) < v.dur) return;
		printf("podwait: %s %s\n", pod_busy_names[v.x0], met ? "ok" : "timeout");
		fflush(stdout);
		v.dur = 0;
	}
	if (v.act == ACT_PODHAVE) {
		bool met = pod_have(v.x0, (uint64_t)v.y0);
		if (!met && lv_tick_elaps(v.t0) < v.dur) return;
		printf("podhave: %d %s\n", v.x0, met ? "ok" : "timeout");
		fflush(stdout);
		v.dur = 0;
	}
	if (v.act == ACT_UPDWAIT) {
		ui_update_t u;
		update_state(&u);
		bool met = (int)u.phase == v.x0;
		if (!met && lv_tick_elaps(v.t0) < v.dur) return;
		printf("updatewait: %s %s\n", upd_phases[v.x0], met ? "ok" : "timeout");
		fflush(stdout);
		v.dur = 0;
	}
	if (v.act == ACT_LFWAIT) {
		bool met = lf_wait_met(v.x0);
		if (!met && lv_tick_elaps(v.t0) < v.dur) return;
		lfwait_print(v.x0, met);
		fflush(stdout);
		v.dur = 0;
	}
	if (v.act == ACT_RADIOWAIT) {
		bool met = radio_wait_met(v.x0);
		if (!met && lv_tick_elaps(v.t0) < v.dur) return;
		radiowait_print(v.x0, met);
		fflush(stdout);
		v.dur = 0;
	}
	if (v.act == ACT_FILEWAIT) {
		bool met = access(v.wait_path, F_OK) == 0;
		if (!met && lv_tick_elaps(v.t0) < v.dur) return;
		printf("waitfile: %s\n", met ? "ok" : "timeout");
		fflush(stdout);
		v.dur = 0;
	}
	if (v.act == ACT_LSWAIT) {
		bool met = ls_phase() == (ui_ls_phase_t)v.x0;
		if (!met && lv_tick_elaps(v.t0) < v.dur) return;
		printf("lswait: %s %s\n", ls_phases[v.x0], met ? "ok" : "timeout");
		fflush(stdout);
		v.dur = 0;
	}
	if (v.act == ACT_WAIT && v.dur > 0 && lv_tick_elaps(v.t0) >= v.dur) wait_more();
	if (v.act != ACT_NONE && lv_tick_elaps(v.t0) < v.dur) {
		if (v.act == ACT_WAIT) lv_timer_set_period(t, v.dur - lv_tick_elaps(v.t0)); /* the rest of it */
		return;
	}
	if (v.act != ACT_NONE && (v.act != ACT_WAIT || v.dur > 0) && unread()) {
		if (v.act == ACT_WAIT) lv_timer_set_period(t, STEP_MS);
		return;
	}
	if (v.act == ACT_WAIT) {
		lv_timer_set_period(t, STEP_MS);
		if (v.sdl_timer) lv_timer_resume(v.sdl_timer);
	}
	v.act = ACT_NONE;
	if (v.next == 0) {
		v.page_slide_start = nav_page_slide();
		nav_set_page_slide(false);
	}
	while (v.next < v.n) {
		const char *l = v.lines[v.next++];
		char arg[512];
		v.t0 = lv_tick_get();
		v.read = v.released = false;
		v.el = 0;
		v.mid_shot[0] = '\0';
		if (sscanf(l, "tap %d %d", &v.x0, &v.y0) == 2) {
			v.act = ACT_TAP;
			v.dur = TAP_MS + SETTLE_MS;
		} else if (sscanf(l, "taps %d %d %d %d", &v.x1, &v.x0, &v.y0, &v.ms) == 4 && v.x1 > 0 && v.ms >= 40) {
			v.act = ACT_TAPS;
			v.dur = (uint32_t)v.x1 * (uint32_t)v.ms + SETTLE_MS;
		} else if (sscanf(l, "await playing %d %d", &v.x0, &v.ms) == 2 && v.ms >= 0) {
			v.act = ACT_AWAIT;
			v.x1 = 0;
			v.dur = (uint32_t)v.ms;
		} else if (sscanf(l, "await shown %d %511[^\n]", &v.ms, arg) == 2 && v.ms >= 0) {
			v.act = ACT_AWAIT;
			v.x1 = 3;
			snprintf(v.wait_path, sizeof v.wait_path, "%s", arg);
			v.dur = (uint32_t)v.ms;
		} else if (sscanf(l, "await scanned %d", &v.ms) == 1 && v.ms >= 0) {
			v.act = ACT_AWAIT;
			v.x1 = 2;
			v.dur = (uint32_t)v.ms;
		} else if (sscanf(l, "await pagebg %d", &v.ms) == 1 && v.ms >= 0) {
			v.act = ACT_AWAIT;
			v.x1 = 1;
			v.dur = (uint32_t)v.ms;
		} else if (sscanf(l, "drag %d %d %d %d %d %511s", &v.x0, &v.y0, &v.x1, &v.y1, &v.ms, v.mid_shot) >= 5 && v.ms > 0) {
			v.act = ACT_DRAG;
			v.dur = (uint32_t)v.ms + HOLD_MS + SETTLE_MS;
		} else if (sscanf(l, "hold %d %d %d %511s", &v.x0, &v.y0, &v.ms, v.mid_shot) == 4 && v.ms > 0) {
			v.act = ACT_HOLD;
			v.dur = (uint32_t)v.ms + SETTLE_MS;
		} else if (strcmp(l, "finger up") == 0) {
			v.finger = v.finger_read = false;
		} else if (sscanf(l, "finger %d %d", &v.x0, &v.y0) == 2) {
			v.finger = true;
			v.finger_read = false;
			v.finger_at = (lv_point_t){v.x0, v.y0};
		} else if (strcmp(l, "pageslide start") == 0) {
			nav_set_page_slide(v.page_slide_start);
		} else if (sscanf(l, "pageslide %d", &v.x0) == 1) {
			nav_set_page_slide(v.x0 != 0);
		} else if (sscanf(l, "wait %d", &v.ms) == 1 && v.ms >= 0) {
			v.act = ACT_WAIT;
			v.dur = (uint32_t)v.ms;
			/* A wait is idle: the script's timer and SDL's (the dummy driver has
			 * no events) sleep through it, so the loop blocks as on the device. */
			v.more = 0;
			corewait_since(getpid(), SCAN_THREAD); /* the UI thread's own is in the tick; from here */
			if (v.dur > 0) {
				lv_timer_set_period(t, v.dur);
				if (v.sdl_timer) lv_timer_pause(v.sdl_timer);
			}
		} else if (sscanf(l, "shot %511s", arg) == 1) {
			shot(arg);
		} else if (strcmp(l, "objs") == 0) { /* how many objects the current screen holds, hidden ones too */
			const nav_screen_t *cur = nav_current();
			printf("objs: %u\n", cur ? (unsigned)count_objs(cur->root) : 0u);
		} else if (strcmp(l, "pagebg") == 0) { /* the album pages' backdrop: allocated, and whether a page moves */
			printf("pagebg: held %d moving %d settled %d preparing %d\n", pagebg_held(), nav_is_moving(),
				pagebg_settled(), pagebg_preparing());
		} else if (strcmp(l, "fsbar") == 0) {
			vlist_fastscroll_dump();
		} else if (strcmp(l, "dumpall") == 0) {
			dump_all();
		} else if (strncmp(l, "dumpg", 5) == 0) {
			dump(true);
		} else if (strncmp(l, "dump", 4) == 0) {
			dump(false);
		} else if (strncmp(l, "np", 2) == 0 && (l[2] == '\0' || l[2] == ' ')) {
			nowplaying_open();
		} else if (strcmp(l, "panel open") == 0) {
			cpanel_open();
		} else if (strcmp(l, "panel close") == 0) {
			cpanel_close();
		} else if (strncmp(l, "reveal ", 7) == 0) {
			lv_area_t a;
			if (reveal(l + 7, &a))
				printf("reveal: %d %d %d %d\n", (int)a.x1, (int)a.y1, (int)lv_area_get_width(&a), (int)lv_area_get_height(&a));
			else
				printf("reveal: none\n");
		} else if (strncmp(l, "tapon ", 6) == 0) {
			tapon(l + 6);
		} else if (sscanf(l, "fingeron %d %511[^\n]", &v.y0, arg) == 2) {
			fingeron(v.y0, arg);
		} else if (strncmp(l, "tapwait ", 8) == 0) {
			v.act = ACT_TAPWAIT;
			v.dur = 30000;
		} else if (strcmp(l, "rescan") == 0) {
			if (ui_actions() && ui_actions()->rescan) ui_actions()->rescan();
		} else if (strncmp(l, "scanevent ", 10) == 0) {
			lib_event_t ev = {.type = LIB_SCAN_STARTED};
			int files = 0, total = 0, made = -1;
			bool ok = true;
			if (sscanf(l + 10, "progress %d", &files) == 1 && files >= 0) ev.type = LIB_SCAN_PROGRESS;
			else if (sscanf(l + 10, "covers %d %d %d", &files, &total, &made) >= 2 &&
					 files >= 0 && total > 0 && files <= total && made >= -1 && made <= files) {
				ev.type = LIB_COVERS_PROGRESS;
				ev.added = made < 0 ? files > 0 : (size_t)made;
				ev.total = (size_t)total;
			} else if (strcmp(l + 10, "done") == 0 || (sscanf(l + 10, "done %d", &files) == 1 && files >= 0))
				ev.type = LIB_SCAN_DONE;
			else if (strcmp(l + 10, "failed") == 0) ev.type = LIB_SCAN_FAILED;
			else ok = strcmp(l + 10, "started") == 0;
			ev.files = (size_t)files;
			if (ev.type == LIB_SCAN_FAILED) snprintf(ev.message, sizeof ev.message, "test");
			if (ok) ui_library_event(&ev);
			else fprintf(stderr, "verify: cannot read \"%s\"\n", l);
		} else if (sscanf(l, "waitfile %511s %d", v.wait_path, &v.ms) == 2 && v.ms >= 0) {
			v.act = ACT_FILEWAIT;
			v.dur = (uint32_t)v.ms;
		} else if (strcmp(l, "tick") == 0) {
			printf("tick: %u\n", (unsigned)lv_tick_get());
		} else if (strcmp(l, "setrows") == 0) {
			setfind_dump();
		} else if (strcmp(l, "setthere") == 0) {
			setfind_dump_page();
		} else if (strcmp(l, "setlit") == 0) {
			setfind_dump_lit();
		} else if (strcmp(l, "depth") == 0) {
			printf("depth: %zu\n", nav_depth());
		} else if (sscanf(l, "battery %d %d", &v.x0, &v.y0) == 2) {
			duties_battery(v.x0, v.y0 != 0);
		} else if (sscanf(l, "key %63s %63s", arg, arg + 64) == 2) {
			key(arg, arg + 64);
		} else if (sscanf(l, "jack %d", &v.x0) == 1) {
			duties_jack(v.x0);
		} else if (sscanf(l, "cable %d", &v.x0) == 1) {
			duties_cable(v.x0);
		} else if (strcmp(l, "timers") == 0) {
			timers();
		} else if (strcmp(l, "mini") == 0) {
			printf("mini: %s\nmini-line: %s\nmini-shown: %d\n", minibar_title(), minibar_line(), minibar_shown());
		} else if (strcmp(l, "uevents lost") == 0) {
			system_uevent(NULL);
		} else if (strncmp(l, "uevent ", 7) == 0) {
			send_uevent(l + 7);
		} else if (strncmp(l, "udc ", 4) == 0) {
			udc_state(l + 4);
		} else if (strcmp(l, "playing") == 0) {
			printf("playing: %d\n", ui_is_playing() ? 1 : 0);
		} else if (strcmp(l, "start") == 0) {
			static const char *const starts[] = {"none", "loading", "held"};
			printf("start: %s ring=%d\n", starts[ui_play_starting()], ui_play_ring());
		} else if (sscanf(l, "appearance %511s", arg) == 1) {
			ui_set_appearance(palette_parse(arg));
		} else if (sscanf(l, "accent %511s", arg) == 1) {
			ui_set_accent(palette_accent_parse(arg)); /* prints "accent: <hue>" */
		} else if (strncmp(l, "time", 4) == 0 && (l[4] == '\0' || l[4] == ' ')) {
			const char *text = l[4] ? l + 5 : "";
			ui_status_time(strcmp(text, "\"\"") == 0 ? "" : text);
		} else if (sscanf(l, "book-skip %d", &v.x0) == 1) {
			const ui_actions_t *a = ui_actions();
			if (a && a->book_skip) a->book_skip(v.x0);
		} else if (strcmp(l, "chapter prev") == 0 || strcmp(l, "chapter next") == 0) {
			const ui_actions_t *a = ui_actions();
			if (a && a->book_chapter) a->book_chapter(l[8] == 'p' ? -1 : 1);
		} else if (sscanf(l, "chapter %d", &v.x0) == 1 && v.x0 >= 0) {
			const ui_actions_t *a = ui_actions();
			if (a && a->book_goto_chapter) a->book_goto_chapter((size_t)v.x0);
		} else if (strcmp(l, "bookmark add") == 0) {
			const ui_actions_t *a = ui_actions();
			static const char *const results[] = {"saved", "near", "failed"};
			uint64_t ms = 0;
			if (a && a->book_bookmark_add) printf("bookmark: %s\n", results[a->book_bookmark_add(&ms)]);
		} else if (sscanf(l, "bookmark goto %d", &v.x0) == 1 && v.x0 >= 0) {
			const ui_actions_t *a = ui_actions();
			if (a && a->book_bookmark_goto) a->book_bookmark_goto((size_t)v.x0);
		} else if (sscanf(l, "bookmark delete %d", &v.x0) == 1 && v.x0 >= 0) {
			const ui_actions_t *a = ui_actions();
			if (a && a->book_bookmark_delete) a->book_bookmark_delete((size_t)v.x0);
		} else if (strcmp(l, "bookmarks") == 0) {
			const ui_actions_t *a = ui_actions();
			size_t n = a && a->book_bookmark_count ? a->book_bookmark_count() : 0;
			printf("bookmarks: %zu\n", n);
			for (size_t i = 0; i < n; i++) {
				ui_bookmark_t m;
				if (a->book_bookmark_get(i, &m))
					printf("bookmark: %zu chapter=%zu ms=%llu title=%s\n", i, m.chapter, (unsigned long long)m.chapter_ms,
						   m.title);
			}
		} else if (sscanf(l, "speed-save %d", &v.x0) == 1 || sscanf(l, "speed %d", &v.x1) == 1) {
			const ui_actions_t *a = ui_actions();
			bool save = strncmp(l, "speed-save", 10) == 0;
			if (a && a->book_set_speed) a->book_set_speed(save ? v.x0 : v.x1, save);
		} else if (sscanf(l, "sleep %d", &v.x0) == 1) {
			const ui_actions_t *a = ui_actions();
			if (a && a->sleep_choose) a->sleep_choose(v.x0);
		} else if (strcmp(l, "npstate") == 0) {
			npstate();
		} else if (strncmp(l, "book ", 5) == 0) {
			const ui_actions_t *a = ui_actions();
			if (a && a->play_book) a->play_book(l + 5);
		} else if (sscanf(l, "episode-mark %d %d", &v.x0, &v.x1) == 2) {
			const ui_actions_t *a = ui_actions();
			if (a && a->episode_mark) a->episode_mark(v.x0, v.x1 != 0);
		} else if (sscanf(l, "episode %d", &v.x0) == 1) {
			const ui_actions_t *a = ui_actions();
			if (a && a->play_episode) a->play_episode(v.x0);
		} else if (sscanf(l, "go eqedit %d", &v.x0) == 1 && nav_registered(SCR_EQ_EDIT)) {
			nav_go(SCR_EQ_EDIT, v.x0); /* a setting's editor, by its id */
		} else if (sscanf(l, "go album %d", &v.x0) == 1) {
			nav_go(SCR_ALBUM, v.x0); /* an album's page, by the library's id */
		} else if (strncmp(l, "go ", 3) == 0 && ui_go(l + 3)) {
			/* the page is open (an unknown name falls through to "cannot read") */
		} else if (strcmp(l, "volume-raw") == 0) {
			printf("volume-raw: %d\n", volume_raw_again());
		} else if (strcmp(l, "volume") == 0) {
			printf("volume: %d\n", statusbar_volume());
		} else if (strcmp(l, "volpop") == 0) {
			bool shown, grown;
			int level;
			ui_volume_state(&shown, &level, &grown);
			printf("volpop: shown=%d level=%d grown=%d np=%d\n", shown, level, grown, nowplaying_is_open());
		} else if (strcmp(l, "sound") == 0) {
			sound_line();
		} else if (strncmp(l, "sound-set ", 10) == 0) {
			sound_set_command(l + 10);
		} else if (strcmp(l, "eq") == 0) {
			eq_line();
		} else if (strncmp(l, "eqimport ", 9) == 0) {
			eqimport_command(l + 9);
		} else if (strcmp(l, "dacfilter") == 0) {
			if (dac_filter_last() < 0) printf("dacfilter: none\n");
			else printf("dacfilter: %d\n", dac_filter_last());
		} else if (strncmp(l, "bt-fake ", 8) == 0) {
			if (!btstack_fake_script(l + 8)) fprintf(stderr, "verify: cannot read \"%s\" (bt-fake)\n", l);
		} else if (strncmp(l, "bt ", 3) == 0) {
			bt_command(l + 3);
		} else if (strcmp(l, "btstate") == 0) {
			btstate();
		} else if (strcmp(l, "btdevices") == 0) {
			btdevices();
		} else if (strncmp(l, "wifi-fake ", 10) == 0) {
			if (!wifistack_fake_script(l + 10)) fprintf(stderr, "verify: cannot read \"%s\" (wifi-fake)\n", l);
		} else if (strncmp(l, "wifi ", 5) == 0) {
			wifi_command(l + 5);
		} else if (strcmp(l, "wifistate") == 0) {
			wifistate();
		} else if (strcmp(l, "wifinets") == 0) {
			wifinets();
		} else if (strcmp(l, "sbwifi") == 0) {
			printf("sbwifi: %d\n", statusbar_wifi());
		} else if (strcmp(l, "sbbt") == 0) {
			printf("sbbt: %d\n", statusbar_bt());
		} else if (strcmp(l, "sbsleep") == 0) {
			printf("sbsleep: %d\n", statusbar_sleep());
		} else if (sscanf(l, "setclock %d %d %d %d %d", &v.x0, &v.y0, &v.x1, &v.y1, &v.ms) == 5) {
			const ui_actions_t *a = ui_actions();
			ui_clock_t c = {0};
			if (a && a->get_clock) a->get_clock(&c);
			c.year = v.x0, c.month = v.y0, c.day = v.x1, c.hour = v.y1, c.minute = v.ms;
			if (a && a->set_clock && !a->set_clock(&c)) printf("setclock: refused\n");
		} else if (strcmp(l, "dtread") == 0) {
			ui_clock_t c;
			datetime_get(&c);
			printf("dtread: %04d-%02d-%02d %02d:%02d zone=%s\n", c.year, c.month, c.day, c.hour, c.minute, c.zone);
		} else if (strcmp(l, "clockauto") == 0) {
			const ui_actions_t *a = ui_actions();
			printf("clockauto: %d sets=%d\n", a && a->clock_auto && a->clock_auto() ? 1 : 0, wifi_clock_sets());
		} else if (strcmp(l, "dac") == 0) {
			dac_line();
		} else if (strncmp(l, "dacact ", 7) == 0) {
			dac_command(l + 7);
		} else if (strcmp(l, "back") == 0) {
			nav_back();
		} else if (sscanf(l, "movefile %511s %511s", arg, v.wait_path) == 2) {
			char from[1024], to[1024];
			library_t *lib = ui_library();
			snprintf(from, sizeof from, "%s/%s", lib ? library_root(lib) : "", arg);
			snprintf(to, sizeof to, "%s/%s", lib ? library_root(lib) : "", v.wait_path);
			printf("movefile: %d\n", ui_actions()->file_move(from, to));
		} else if (sscanf(l, "stall %d", &v.ms) == 1 && v.ms >= 0) {
			printf("stall: %d\n", v.ms);
			fflush(stdout);
			usleep((useconds_t)v.ms * 1000u);
			v.ms = 0;
		} else if (strcmp(l, "lit") == 0) {
			printf("lit: %d\n", display_is_asleep() ? 0 : 1);
		} else if (strcmp(l, "lock") == 0) {
			printf("lock: up=%d\n", lockscreen_is_up() ? 1 : 0);
		} else if (strcmp(l, "lockbd") == 0) {
			printf("lockbd: %d\n", lockscreen_backdrop_shown() ? 1 : 0);
		} else if (strcmp(l, "night") == 0) {
			night_line();
		} else if (strncmp(l, "night-set ", 10) == 0) {
			night_command(l + 10);
		} else if (sscanf(l, "ambcross %d %d %d", &v.x0, &v.x1, &v.ms) == 3 && v.ms >= 0) {
			const ui_actions_t *a = ui_actions();
			if (a) a->amb_choose(v.x0);
			usleep((useconds_t)v.ms * 1000u);
			if (a) a->amb_choose(v.x1);
			v.ms = 0;
		} else if (strcmp(l, "btdac") == 0) {
			btdac_line();
		} else if (strncmp(l, "btdacact ", 9) == 0) {
			btdac_command(l + 9);
		} else if (strncmp(l, "mark ", 5) == 0) {
			fprintf(stderr, "mark: %s\n", l + 5);
		} else if (strcmp(l, "origin") == 0) {
			printf("origin: %s\n", player_origin());
			fflush(stdout);
		} else if (strcmp(l, "spstate") == 0) {
			spstate();
		} else if (strcmp(l, "lsstate") == 0) {
			lsstate();
		} else if (sscanf(l, "lswait %63s %d", arg, &v.ms) == 2 && v.ms >= 0) {
			size_t k = 0;
			while (k < LS_PHASES && strcmp(ls_phases[k], arg) != 0) k++;
			if (k < LS_PHASES) {
				v.act = ACT_LSWAIT;
				v.x0 = (int)k;
				v.dur = (uint32_t)v.ms;
			} else {
				fprintf(stderr, "verify: no LocalSend phase %s\n", arg);
			}
		} else if (strcmp(l, "lsact cancel") == 0) {
			const ui_actions_t *a = ui_actions();
			if (a && a->ls_cancel) a->ls_cancel();
		} else if (strncmp(l, "pickfolder ", 11) == 0) {
			filepick_open_folder(l + 11, picked);
		} else if (strncmp(l, "queueadd ", 9) == 0) {
			queueadd(l + 9);
		} else if (strncmp(l, "queuemove ", 10) == 0) {
			queuemove(l + 10);
		} else if (strcmp(l, "queue") == 0) {
			queue_lines();
		} else if (strncmp(l, "sheettap ", 9) == 0) {
			sheettap(l + 9);
		} else if (strncmp(l, "splist ", 7) == 0) {
			splist(l + 7);
		} else if (sscanf(l, "spplay %127s %d %15s", arg, &v.x0, arg + 128) >= 2 && v.x0 >= 0) {
			const ui_actions_t *a = ui_actions();
			int shuffle = sscanf(l, "spplay %*s %*d %15s", arg + 128) == 1 && strcmp(arg + 128, "shuffle") == 0;
			if (a && a->sp_play) a->sp_play(arg, (size_t)v.x0, shuffle, NULL);
		} else if (sscanf(l, "splistopen %127s %127[^\n]", arg, arg + 128) == 2) {
			sp_list_open(arg, "", arg + 128);
		} else if (sscanf(l, "spservice %15s", arg) == 1) {
			sp_svc = strcmp(arg, "tidal") == 0 ? SVC_TIDAL : SVC_SPOTIFY;
		} else if (strncmp(l, "spfake ", 7) == 0) {
			if (!spotify_fake(l + 7)) fprintf(stderr, "verify: \"%s\" not sent\n", l);
		} else if (sscanf(l, "spquality %d", &v.x0) == 1) {
			const ui_actions_t *a = ui_actions();
			if (a && a->sp_set_quality) a->sp_set_quality(sp_svc, v.x0);
		} else if (sscanf(l, "sppage %d", &v.x0) == 1) {
			const ui_actions_t *a = ui_actions();
			if (a && a->sp_page) a->sp_page(sp_svc, v.x0 != 0);
		} else if (sscanf(l, "spsignin %d", &v.x0) == 1) {
			const ui_actions_t *a = ui_actions();
			if (a && a->sp_signin) a->sp_signin(sp_svc, v.x0 != 0);
		} else if (strcmp(l, "spsignout") == 0) {
			const ui_actions_t *a = ui_actions();
			if (a && a->sp_sign_out) a->sp_sign_out(sp_svc);
		} else if (sscanf(l, "seek %d", &v.x0) == 1 && v.x0 >= 0) {
			const ui_actions_t *a = ui_actions();
			if (a && a->seek) a->seek((uint64_t)v.x0);
		} else if (strcmp(l, "daclinks") == 0) {
			printf("daclinks: %s\n", usbg_test_links());
		} else if (strncmp(l, "pod", 3) == 0 && pod_line(l)) {
			/* the podcasts' */
		} else if (strncmp(l, "radio", 5) == 0 && radio_line(l)) {
			/* the radio's */
		} else if (strncmp(l, "update", 6) == 0 && update_line(l)) {
			/* koto's updates' */
		} else if (strncmp(l, "lastfm", 6) == 0 && lastfm_line(l)) {
			/* Last.fm's */
		} else if (strcmp(l, "boot-stock") == 0) {
			system_boot_stock();
		} else if (strncmp(l, "quit", 4) == 0) {
			fflush(stdout);
			lv_timer_delete(t);
			raise(SIGTERM);
			return;
		} else if (l[0] && l[0] != '#') {
			fprintf(stderr, "verify: cannot read \"%s\"\n", l);
		}
		fflush(stdout);
		if (v.act != ACT_NONE) return;
	}
	lv_timer_delete(t);
	printf("verify: end of script\n");
	fflush(stdout);
}

static void on_first_frame(lv_event_t *e) {
	lv_display_remove_event_cb_with_user_data(v.disp, on_first_frame, NULL);
	(void)e;
	v.step_timer = lv_timer_create(step, STEP_MS, NULL);
}

static bool read_script(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	char buf[600];
	while (fgets(buf, sizeof buf, f)) {
		buf[strcspn(buf, "\r\n")] = '\0';
		char **l = realloc(v.lines, (v.n + 1) * sizeof *l);
		if (!l) break;
		v.lines = l;
		if (!(l[v.n] = strdup(buf))) break;
		v.n++;
	}
	fclose(f);
	return true;
}

void verify_install(lv_display_t *disp) {
	const char *path = getenv("R1_VERIFY");
	if (!path || !*path) return;
	if (!read_script(path)) {
		fprintf(stderr, "verify: cannot read %s\n", path);
		return;
	}
	v.disp = disp;
	app_tick_start();
	/* SDL's event timer: lv_sdl_window_create made it, the only 5 ms one so far. */
	for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t))
		if (t->period == 5) v.sdl_timer = t;
	bool pointer = false;
	for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i))
		if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER && lv_indev_get_display(i) == disp) {
			lv_indev_set_read_cb(i, verify_read);
			lv_indev_set_mode(i, LV_INDEV_MODE_TIMER); /* the SDL mouse reads on its events only */
			if (display_is_asleep()) lv_timer_pause(lv_indev_get_read_timer(i)); /* a dark start: asleep as display_sleep left it */
			v.pointer = i;
			pointer = true;
		}
	if (!pointer) fprintf(stderr, "verify: no pointer for the display: tap and drag do nothing\n");
	/* A start in the dark has no first frame to wait for. */
	if (display_is_asleep()) v.step_timer = lv_timer_create(step, STEP_MS, NULL);
	else lv_display_add_event_cb(disp, on_first_frame, LV_EVENT_REFR_READY, NULL);
	printf("verify: %s, %zu lines\n", path, v.n);
}
