//! r1send: the LocalSend helper. r1player starts it with the app channel on fd 3.
//!   r1send --port <n> --ip <addr> --alias <name> --id-file <path> [--no-multicast]
//! It serves LocalSend v2 uploads over plain HTTP and announces itself by multicast. HELLO is answered once the
//! port is bound: OK "1", or ERR with the reason ("port 53317 in use") and the helper exits 1. It exits when the
//! channel closes, once a running session's parts are deleted. `R1SEND_IDLE_MS` shortens the session's idle limit
//! (tests).
mod discovery;
mod dto;
mod names;
mod server;
mod session;
mod wire;

use crate::proto;

use std::io::{Read, Write};
use std::net::Ipv4Addr;
use std::os::fd::FromRawFd;
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;

/// The session's idle limit without upload data.
const IDLE: Duration = Duration::from_secs(60);
/// How long a running session's uploads have to delete their parts once the channel closed (r1player sends SIGTERM
/// 2 s after it closed it).
const CLOSE_WAIT: Duration = Duration::from_millis(1500);
/// Retries of a bind to a port in use, 100 ms apart.
const BIND_TRIES: u32 = 20;

/// The command line.
struct Args {
    port: u16,
    ip: Ipv4Addr,
    alias: String,
    id_file: PathBuf,
    no_multicast: bool,
}

fn usage() -> ! {
    eprintln!("usage: r1send --port <n> --ip <addr> --alias <name> --id-file <path> [--no-multicast]");
    std::process::exit(2);
}

fn parse_args(args: impl Iterator<Item = String>) -> Option<Args> {
    let (mut port, mut ip, mut alias, mut id_file, mut no_multicast) = (None, None, None, None, false);
    let mut args = args;
    while let Some(a) = args.next() {
        match a.as_str() {
            "--port" => port = Some(args.next()?.parse().ok()?),
            "--ip" => ip = Some(args.next()?.parse().ok()?),
            "--alias" => alias = Some(args.next()?),
            "--id-file" => id_file = Some(PathBuf::from(args.next()?)),
            "--no-multicast" => no_multicast = true,
            _ => return None,
        }
    }
    Some(Args { port: port?, ip: ip?, alias: alias?, id_file: id_file?, no_multicast })
}

/// The fingerprint kept in the id file; made (and the file written) when it is missing or not 32 hex characters.
fn load_id(path: &Path) -> String {
    if let Ok(s) = std::fs::read_to_string(path) {
        let s = s.trim();
        if s.len() == 32 && s.bytes().all(|c| c.is_ascii_hexdigit()) {
            return s.to_string();
        }
    }
    let id = session::random_hex();
    let written =
        path.parent().map_or(Ok(()), std::fs::create_dir_all).and_then(|_| std::fs::write(path, format!("{id}\n")));
    if let Err(e) = written {
        eprintln!("r1send: id file {}: {e}", path.display());
    }
    id
}

/// Reads r1player's frames until the channel closes or `on_frame` returns false.
fn read_channel(mut chan: UnixStream, mut on_frame: impl FnMut(proto::Frame) -> bool) {
    let mut buf: Vec<u8> = Vec::new();
    let mut chunk = [0u8; 4096];
    loop {
        match proto::decode(&buf) {
            Ok(Some((f, used))) => {
                buf.drain(..used);
                if !on_frame(f) {
                    return;
                }
                continue;
            }
            Ok(None) => {}
            Err(e) => {
                eprintln!("r1send: malformed frame ({e:?}), closing the channel");
                return;
            }
        }
        match chan.read(&mut chunk) {
            Ok(0) | Err(_) => return,
            Ok(n) => buf.extend_from_slice(&chunk[..n]),
        }
    }
}

/// The port could not be bound: HELLO gets ERR with the reason (r1player shows "Couldn't start LocalSend"), then
/// the helper exits.
fn refuse(chan: UnixStream, reason: &str) -> ! {
    eprintln!("r1send: {reason}");
    let mut writer = chan.try_clone().ok();
    read_channel(chan, |f| {
        if f.ty != wire::LS_HELLO {
            return true;
        }
        if let Some(w) = writer.as_mut() {
            let _ = w.write_all(&proto::encode(&wire::err(f.id, reason)));
        }
        false
    });
    std::process::exit(1);
}

/// Binds the port, retrying for up to 2 s while it is in use (the previous helper may still be exiting after a
/// quick hide and show of the page).
async fn bind(port: u16) -> std::io::Result<tokio::net::TcpListener> {
    let mut tries = 0;
    loop {
        match tokio::net::TcpListener::bind((Ipv4Addr::UNSPECIFIED, port)).await {
            Err(e) if e.kind() == std::io::ErrorKind::AddrInUse && tries < BIND_TRIES => {
                tries += 1;
                tokio::time::sleep(Duration::from_millis(100)).await;
            }
            r => return r,
        }
    }
}

pub fn main() {
    // Under memory pressure (a LAN host flooding it, say) the kernel takes r1send before r1player; refused on some
    // hosts, which is fine.
    let _ = std::fs::write("/proc/self/oom_score_adj", "800");
    let args = parse_args(std::env::args().skip(1)).unwrap_or_else(|| usage());
    let idle =
        std::env::var("R1SEND_IDLE_MS").ok().and_then(|v| v.parse().ok()).map(Duration::from_millis).unwrap_or(IDLE);
    let fingerprint = load_id(&args.id_file);
    let info = dto::Info::r1(&args.alias, &fingerprint, args.port);

    // One thread for the network (the R1 has one core: a pool of workers only passes tasks between them), beside this
    // one, which reads the channel; the card's work goes to the blocking threads.
    let rt = tokio::runtime::Builder::new_current_thread()
        .max_blocking_threads(8)
        .enable_all()
        .build()
        .expect("tokio runtime");
    // SAFETY: r1player passes the channel as fd 3 and nothing else owns it.
    let chan = unsafe { UnixStream::from_raw_fd(3) };
    // The port is bound before HELLO is answered: OK means the R1 is reachable.
    let listener = match rt.block_on(bind(args.port)) {
        Ok(l) => l,
        Err(e) if e.kind() == std::io::ErrorKind::AddrInUse => refuse(chan, &format!("port {} in use", args.port)),
        Err(e) => refuse(chan, &format!("port {}: {e}", args.port)),
    };
    let mut writer = chan.try_clone().unwrap_or_else(|e| {
        eprintln!("r1send: channel: {e}");
        std::process::exit(1);
    });
    let (out, mut rx) = wire::Out::new(wire::OUT_CAP);
    // A failed write means r1player has gone: the frames stop, and the exit is the channel's reader's (below).
    std::thread::spawn(move || {
        while let Some(f) = rx.blocking_recv() {
            if writer.write_all(&proto::encode(&f)).is_err() {
                return;
            }
        }
    });

    let ctx = Arc::new(session::Ctx::new(info.clone(), out.clone(), idle));
    rt.spawn(server::serve(listener, ctx.clone()));
    if !args.no_multicast {
        rt.spawn(discovery::run(discovery::Cfg { ip: args.ip, port: args.port, info, ctx: ctx.clone() }));
    }
    std::thread::spawn(move || rt.block_on(std::future::pending::<()>()));
    read_channel(chan, |f| {
        ctx.frame(f);
        true
    });
    if !ctx.close(CLOSE_WAIT) {
        eprintln!("r1send: the channel closed: uploads still running, parts may be left");
    }
    std::process::exit(0);
}
