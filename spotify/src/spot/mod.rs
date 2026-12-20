//! r1spot: the Spotify helper. r1player starts it with the app channel on fd 3 and the stream channel on fd 4.
//!   r1spot [--fake <dir>] [--data <dir>] [--quality 320|160|96]
//! --quality is the bitrate the first OPEN asks for (QUALITY changes it later); r1player passes its setting, since
//! its first OPEN may come before its QUALITY (sent after HELLO's reply). Default 320.
//! This file reads frames from both channels and hands them to app::handle / stream::handle; HELLO is answered here.
//! r1tidal (src/tidal) is the same helper over another service: it runs `serve` with `Ctx::tidal` set, and the few
//! places that talk to the service (the account, the lists, the covers, a stream's file) ask that instead.
pub mod app;
pub mod cache;
mod fake;
mod fake_account;
mod fake_stream;
mod fetch;
pub mod library;
mod mixes;
pub mod session;
mod signin;
mod stream;

use std::{
    os::{fd::FromRawFd, unix::net::UnixStream as StdUnixStream},
    path::PathBuf,
    sync::Arc,
    time::Duration,
};

use crate::{net::tlsdates, proto, tidal::Tidal};
use proto::{Frame, Type};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::{unix::OwnedReadHalf, UnixStream},
    sync::{mpsc, oneshot},
};

/// Replies and events to one channel's writer task.
pub type Out = mpsc::UnboundedSender<Frame>;

/// State shared by every handler (an `Arc<Ctx>` is passed to them).
pub struct Ctx {
    mixes: mixes::Mixes,
    pub data: PathBuf,
    /// `--fake <dir>`: the fixtures directory; no librespot session is made.
    pub fake: Option<PathBuf>,
    /// r1tidal: the TIDAL client. `sessions` then only holds the account's state (no librespot session is made).
    pub tidal: Option<Arc<Tidal>>,
    pub sessions: session::Sessions,
    pub app_out: Out,
    pub stream_out: Out,
    pub stream: stream::State,
    pub signin: signin::State,
    pub fake_stream: fake_stream::State,
    pub fake_account: fake_account::State,
}

fn usage() -> ! {
    eprintln!("usage: r1spot [--fake <dir>] [--data <dir>] [--quality 320|160|96]");
    std::process::exit(2);
}

pub fn main() {
    let mut fake = None;
    let mut data = PathBuf::from("/data/koto/spotify");
    let mut kbps = 320;
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--fake" => fake = Some(PathBuf::from(args.next().unwrap_or_else(|| usage()))),
            "--data" => data = PathBuf::from(args.next().unwrap_or_else(|| usage())),
            "--quality" => {
                kbps = match args.next().as_deref() {
                    Some("320") => 320,
                    Some("160") => 160,
                    Some("96") => 96,
                    _ => usage(),
                }
            }
            _ => usage(),
        }
    }
    serve("r1spot", fake, None, data, kbps);
}

/// Runs a helper on fds 3 and 4 until r1player closes them. `name` starts its log lines.
pub fn serve(name: &'static str, fake: Option<PathBuf>, tidal: Option<Tidal>, data: PathBuf, kbps: u32) {
    // Under memory pressure (a LAN host flooding the sign-in's zeroconf port, say) the kernel takes r1spot before
    // r1player (r1net, at 1000, before both); refused on some hosts, which is fine.
    let _ = std::fs::write("/proc/self/oom_score_adj", "800");
    env_logger::Builder::new()
        .filter_level(log::LevelFilter::Warn)
        .format_timestamp(None)
        .format_target(false)
        .format(move |f, r| {
            use std::io::Write;
            writeln!(f, "{name}: {}", r.args())
        })
        .init();
    let rt = tokio::runtime::Builder::new_current_thread().enable_all().build().expect("runtime");
    rt.block_on(run(fake, tidal.map(Arc::new), data, kbps));
    // Not a return: dropping the runtime would wait for its blocking tasks (a getaddrinfo can hang for long), and
    // r1player waits for this process to exit. run() has flushed the replies.
    std::process::exit(0);
}

fn channel(fd: i32) -> UnixStream {
    // SAFETY: r1player passes the channels as fds 3 and 4 and nothing else owns them.
    let s = unsafe { StdUnixStream::from_raw_fd(fd) };
    s.set_nonblocking(true).expect("nonblocking");
    UnixStream::from_std(s).expect("channel")
}

/// Writes frames queued by handlers. Ends when the peer is gone or `done` fires (after flushing what is queued).
fn spawn_writer(
    mut w: tokio::net::unix::OwnedWriteHalf,
    mut rx: mpsc::UnboundedReceiver<Frame>,
    mut done: oneshot::Receiver<()>,
) -> tokio::task::JoinHandle<()> {
    tokio::spawn(async move {
        loop {
            tokio::select! {
                f = rx.recv() => match f {
                    Some(f) => if w.write_all(&proto::encode(&f)).await.is_err() { return },
                    None => return,
                },
                _ = &mut done => {
                    rx.close();
                    while let Ok(f) = rx.try_recv() {
                        if w.write_all(&proto::encode(&f)).await.is_err() { return }
                    }
                    return;
                }
            }
        }
    })
}

/// Next frame from a channel: None at EOF or a malformed stream.
async fn read_frame(r: &mut OwnedReadHalf, buf: &mut Vec<u8>) -> Option<Frame> {
    loop {
        match proto::decode(buf) {
            Ok(Some((f, used))) => {
                buf.drain(..used);
                return Some(f);
            }
            Ok(None) => {}
            Err(e) => {
                log::warn!("malformed frame ({e:?}), closing the channel");
                return None;
            }
        }
        let mut chunk = [0u8; 16384];
        match r.read(&mut chunk).await {
            Ok(0) | Err(_) => return None,
            Ok(n) => buf.extend_from_slice(&chunk[..n]),
        }
    }
}

async fn run(fake: Option<PathBuf>, tidal: Option<Arc<Tidal>>, data: PathBuf, kbps: u32) {
    let _ = std::fs::create_dir_all(&data);
    let (app_r, app_w) = channel(3).into_split();
    let (stream_r, stream_w) = channel(4).into_split();
    let (app_out, app_rx) = mpsc::unbounded_channel();
    let (stream_out, stream_rx) = mpsc::unbounded_channel();
    let (app_done, app_done_rx) = oneshot::channel();
    let (stream_done, stream_done_rx) = oneshot::channel();
    let app_writer = spawn_writer(app_w, app_rx, app_done_rx);
    let stream_writer = spawn_writer(stream_w, stream_rx, stream_done_rx);

    let ctx = Arc::new(Ctx {
        mixes: Default::default(),
        sessions: session::Sessions::new(&data),
        data,
        fake,
        tidal,
        app_out: app_out.clone(),
        stream_out: stream_out.clone(),
        stream: stream::State::new(kbps),
        signin: Default::default(),
        fake_stream: Default::default(),
        fake_account: Default::default(),
    });
    if ctx.fake.is_some() {
        // The fake starts signed in, set before any frame is read so HELLO's ACCOUNT is always this.
        ctx.sessions.force(session::Account::SignedIn(fake::USER.to_string()));
    } else if let Some(t) = ctx.tidal.clone() {
        let c = ctx.clone();
        tokio::spawn(async move { t.start(&c.sessions).await });
    } else {
        let c = ctx.clone();
        tokio::spawn(async move { c.sessions.start().await });
    }
    tokio::spawn(signin::events(ctx.clone()));

    let c = ctx.clone();
    tokio::spawn(async move {
        let (mut r, mut buf) = (stream_r, Vec::new());
        while let Some(f) = read_frame(&mut r, &mut buf).await {
            stream::handle(&c, f);
        }
    });

    let (mut r, mut buf) = (app_r, Vec::new());
    while let Some(f) = read_frame(&mut r, &mut buf).await {
        if f.ty == Type::Hello as u8 {
            if hello(&app_out, &f) {
                // The state r1player starts from, right after the OK; changes follow from signin::events.
                let _ = app_out.send(session::account_frame(&ctx.sessions.account()));
                continue;
            }
            // Flush the ERR, then exit.
            let _ = app_done.send(());
            let _ = app_writer.await;
            std::process::exit(0);
        }
        app::handle(&ctx, f);
    }
    // EOF on fd 3: r1player is gone. What is queued goes out (briefly: a peer that reads nothing is not waited for).
    let _ = (app_done.send(()), stream_done.send(()));
    let _ = tokio::time::timeout(Duration::from_secs(1), async { (app_writer.await, stream_writer.await) }).await;
}

/// Answers HELLO; false for a version we do not speak.
fn hello(out: &Out, f: &Frame) -> bool {
    let good = proto::fields(&f.payload) == [proto::VERSION];
    let _ = out.send(if good {
        proto::ok(f.id, proto::VERSION.as_bytes().to_vec())
    } else {
        proto::err(f.id, proto::ErrCode::BadRequest.as_str(), "unsupported protocol version")
    });
    good
}

/// A Ctx over a TIDAL client for its tests, and the app channel's frames.
#[cfg(test)]
pub fn test_ctx(tidal: Arc<Tidal>, sessions: session::Sessions, data: &std::path::Path) -> (Arc<Ctx>, mpsc::UnboundedReceiver<Frame>) {
    let (app_out, rx) = mpsc::unbounded_channel();
    let ctx = Ctx {
        mixes: Default::default(),
        data: data.to_path_buf(),
        fake: None,
        tidal: Some(tidal),
        sessions,
        stream_out: app_out.clone(),
        app_out,
        stream: stream::State::new(1411),
        signin: Default::default(),
        fake_stream: Default::default(),
        fake_account: Default::default(),
    };
    (Arc::new(ctx), rx)
}
