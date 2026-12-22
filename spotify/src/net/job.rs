//! r1net: the podcasts' fetcher. koto runs it for one job and reads its answer on stdout, a JSON object a line:
//!   r1net search <words>      a line per show found ({"title","author","artwork","feed"})
//!   r1net feed <url>          {"show":{..}}, then {"ep":{..}} per audio episode
//!   r1net opml <path>         a line per outline with a feed address ({"feed","title"})
//!   r1net get <url> <path> [<max-bytes> [<deadline-s> [<stall-s>]]]
//!                             {"progress":{"have","total"}} at most twice a second; the file at <path> when done;
//!                             0 (or left out): no size or time limit, the default stall time
//!   r1net lastfm-signin       stdin: the username, a newline, the password; {"session":{"name","key"}}
//!   r1net lastfm-send         stdin: the session key, then a play a line (at most 50, 64 KB); {"scrobble":{"id",
//!                             "ignored"}} per play, in order
//!   r1net radio-search <text> a line per station ({"station":{"uuid","name","url","codec","bitrate","country",
//!                             "favicon","homepage"}}), from Radio Browser
//!   r1net radio-play <url> [<uuid>]  long-running: the station's audio, song titles taken out, to fd 3;
//!                             {"format":..,"bitrate":..} once, then {"title":..} on each change; no done line
//!   r1net update-check        {"update":{"version","size","sha256"}}: koto's latest release, its signature checked
//!                             (update.rs); http-404 when that release has no update.txt
//!   r1net update-get <version> <size> <sha256> <path>
//!                             that release's image, as get does ({"progress":..}); at <path> only if it is the signed one
//! The last line is {"done":true,...} and the exit status 0, or {"error":<code>,"detail":<text>} and 1. The code
//! `clock` is a server certificate refused for its dates (not valid yet, or expired) at this device's time, which may
//! be wrong: the app runs the job again once the network has set the clock.
//! Lines written before an error line are not a result: the app keeps a job's lines only once its done line came.
//! `R1NET_SEARCH_URL` replaces Apple's search address (tests); `R1NET_RADIO_URL` Radio Browser's, `R1NET_RADIO_FD` radio-play's
//! audio fd (3). The Last.fm jobs sign with the API key and secret built
//! in from lastfm.key. Environment variables `R1NET_LASTFM_KEY` and `R1NET_LASTFM_SECRET` override them,
//! and `R1NET_LASTFM_URL` replaces Last.fm's address. Without a key they answer {"error":"no_key",...}.
//! `R1NET_UPDATE_URL` replaces the releases' address.
//! Host builds only: `R1NET_TEST_ROOTS`, a PEM file whose certificates are trusted as well (the host checks' HTTPS);
//! `R1NET_UPDATE_KEY`, the updates' public key in place of koto's.
use super::{feed, get, lastfm, opml, out, radio, search, update, Done, Error, Net};
use std::io::{Read, Write};

const USAGE: &str = "r1net search <words> | feed <url> | opml <path> | get <url> <path> [<max-bytes> [<deadline-s> [<stall-s>]]] | lastfm-signin | lastfm-send
    | radio-search <text> | radio-play <url> [<uuid>] | update-check | update-get <version> <size> <sha256> <path>";

/// A setting from the environment, else the one built in (empty when neither).
fn setting(name: &str, built: Option<&str>) -> String {
    std::env::var(name).unwrap_or_else(|_| built.unwrap_or_default().into())
}

/// Radio Browser's address.
fn radio_url() -> String {
    setting("R1NET_RADIO_URL", Some(radio::BASE))
}

/// The pipe radio-play writes the audio to.
fn radio_fd() -> i32 {
    std::env::var("R1NET_RADIO_FD").ok().and_then(|s| s.parse().ok()).unwrap_or(3)
}

/// The key the updates are signed with. The R1's build takes no other.
fn update_key() -> String {
    #[cfg(not(target_arch = "mips"))]
    if let Ok(key) = std::env::var("R1NET_UPDATE_KEY") {
        return key;
    }
    update::KEY.into()
}

/// The whole of stdin, refused over the Last.fm jobs' limit (one byte more is read to tell).
fn stdin() -> Result<String, Error> {
    let mut s = String::new();
    std::io::stdin().take(lastfm::STDIN_MAX as u64 + 1).read_to_string(&mut s)?;
    Ok(s)
}

async fn job(args: &[String], w: &mut dyn Write) -> Result<Done, Error> {
    let rest = args.get(1..).unwrap_or_default();
    match (args.first().map(String::as_str), rest) {
        (Some("search"), [_, ..]) => {
            let base = std::env::var("R1NET_SEARCH_URL").unwrap_or_else(|_| search::BASE.into());
            search::run(&Net::new(), &base, &rest.join(" "), w).await
        }
        (Some("radio-search"), [_, ..]) => radio::search(&Net::new(), &radio_url(), &rest.join(" "), w).await,
        (Some("radio-play"), [url]) => radio::play(&Net::new(), &radio_url(), url, None, radio_fd(), radio::STALL, w).await,
        (Some("radio-play"), [url, uuid]) => {
            radio::play(&Net::new(), &radio_url(), url, Some(uuid), radio_fd(), radio::STALL, w).await
        }
        (Some("update-check"), []) => {
            update::check(Net::new(), &setting("R1NET_UPDATE_URL", Some(update::BASE)), &update_key(), w).await
        }
        (Some("update-get"), [version, size, sha256, path]) => {
            let want = update::Update { version: version.clone(), size: size.parse().unwrap_or(0), sha256: sha256.clone() };
            update::fetch(Net::new(), &setting("R1NET_UPDATE_URL", Some(update::BASE)), &want, path.as_ref(), w).await
        }
        (Some("feed"), [url]) => feed::run(&Net::new(), url, w).await,
        (Some("opml"), [path]) => opml::run(path.as_ref(), w),
        (Some("get"), [url, path, lim @ ..]) => {
            let (lim, stall) = get::Limits::parse(lim)?;
            let mut net = Net::new();
            if let Some(s) = stall {
                net.stall = s;
            }
            get::run(&net, url, path.as_ref(), lim, w).await
        }
        (Some(job @ ("lastfm-signin" | "lastfm-send")), []) => {
            let base = setting("R1NET_LASTFM_URL", Some(lastfm::BASE));
            let client = crate::credentials::lastfm();
            let (key, secret) = client.split_once('\n').unwrap_or_default();
            let key = setting("R1NET_LASTFM_KEY", Some(key));
            let secret = setting("R1NET_LASTFM_SECRET", Some(secret));
            if key.is_empty() || secret.is_empty() {
                return Err(Error::NoKey);
            }
            let stdin = stdin()?;
            let net = Net::new();
            if job == "lastfm-signin" {
                lastfm::signin(&net, &base, &key, &secret, &stdin, w).await
            } else {
                lastfm::send(&net, &base, &key, &secret, &stdin, w).await
            }
        }
        _ => Err(Error::Usage(USAGE.into())),
    }
}

pub fn main() {
    // Under memory pressure the kernel takes r1net before anything else (koto above all); refused on some
    // hosts, which is fine.
    let _ = std::fs::write("/proc/self/oom_score_adj", "1000");
    let args: Vec<String> = std::env::args().skip(1).collect();
    let stdout = std::io::stdout();
    let mut w = stdout.lock();
    let r = match tokio::runtime::Builder::new_current_thread().enable_all().build() {
        Ok(rt) => rt.block_on(job(&args, &mut w)),
        Err(e) => Err(Error::Io(e.to_string())),
    };
    let _ = out::last(&mut w, &r);
    std::process::exit(if r.is_ok() { 0 } else { 1 });
}
