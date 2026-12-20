//! r1helper: koto's four helpers in one binary (they share rustls, tokio and hyper, so one copy of them in the image and
//! in RAM). It runs as the name it was started under: r1spot (Spotify), r1tidal (TIDAL), r1send (LocalSend) or r1net
//! (podcasts, radio, covers, Last.fm). The image has the four as links to it in /usr/bin.
mod card;
mod credentials;
mod net;
mod proto;
mod send;
mod shim;
mod spot;
mod tidal;

use std::ffi::{OsStr, OsString};
use std::path::Path;

/// The helper a program name stands for (its last path component: a shell gives the whole path).
fn helper(arg0: Option<OsString>) -> Option<fn()> {
    match arg0.as_deref().map(Path::new).and_then(Path::file_name).and_then(OsStr::to_str) {
        Some("r1spot") => Some(spot::main),
        Some("r1tidal") => Some(tidal::main),
        Some("r1send") => Some(send::main),
        Some("r1net") => Some(net::job::main),
        _ => None,
    }
}

fn main() {
    match helper(std::env::args_os().next()) {
        Some(run) => run(),
        None => {
            eprintln!("r1helper: run it as r1spot, r1tidal, r1send or r1net (a link to it)");
            std::process::exit(2);
        }
    }
}
