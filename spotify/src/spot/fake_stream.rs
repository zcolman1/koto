//! `--fake` streams: fake.rs's track ids map to files in the fake directory, served as the bytes after the
//! header. Script lines (FAKE, via app.rs): `refuse <id>`, `block <id>`, `busy <id>`, `unplayable <id>`, `drop-after <bytes>`, `net-back`,
//! `slow-open <ms>`, `slow-read <ms>`, `crash`, `blocking <ms>`. stream.rs calls `open` and `read` on the runtime's one thread.
use std::{
    collections::HashSet,
    fs,
    os::unix::fs::FileExt,
    path::PathBuf,
    sync::{Arc, Mutex},
    time::Duration,
};

use tokio::{sync::watch, time::Instant};

use crate::spot::{
    fake, fake_account,
    proto::ErrCode,
    cache::BLOCK,
    stream,
    Ctx,
};

/// What every fake stream reports (its bitrate is the one asked for, as QUALITY or --quality set it).
pub const GAIN: [f32; 4] = [-1.0, 0.9, -1.5, 1.0];

pub struct State {
    script: Mutex<Script>,
    /// `drop-after`: READs at or past this offset wait for `net-back`.
    drop_after: watch::Sender<Option<u64>>,
}

#[derive(Default)]
struct Script {
    refused: HashSet<String>,
    blocked: HashSet<String>,
    busy: HashSet<String>,
    unplayable: HashSet<String>,
    open_ms: u64,
    slow_ms: u64,
}

impl Default for State {
    fn default() -> State {
        State { script: Mutex::default(), drop_after: watch::channel(None).0 }
    }
}

/// A fake stream's file.
pub struct File {
    path: PathBuf,
    pub size: u64,
}

/// True when `line` is one of this module's script lines (and was applied).
pub fn script(ctx: &Arc<Ctx>, line: &str) -> bool {
    let st = &ctx.fake_stream;
    let w: Vec<&str> = line.split_whitespace().collect();
    match w.as_slice() {
        ["refuse", id] => {
            st.script.lock().unwrap().refused.insert(id.to_string());
        }
        ["block", id] => {
            st.script.lock().unwrap().blocked.insert(id.to_string());
        }
        ["busy", id] => {
            st.script.lock().unwrap().busy.insert(id.to_string());
        }
        ["unplayable", id] => {
            st.script.lock().unwrap().unplayable.insert(id.to_string());
        }
        ["drop-after", n] => match n.parse() {
            Ok(n) => {
                st.drop_after.send_replace(Some(n));
            }
            Err(_) => return false,
        },
        ["net-back"] => {
            st.drop_after.send_replace(None);
        }
        ["slow-open", ms] => match ms.parse() {
            Ok(ms) => st.script.lock().unwrap().open_ms = ms,
            Err(_) => return false,
        },
        ["slow-read", ms] => match ms.parse() {
            Ok(ms) => st.script.lock().unwrap().slow_ms = ms,
            Err(_) => return false,
        },
        ["crash"] => std::process::exit(101),
        // A blocking task that runs this long (as a getaddrinfo that hangs): the helper must still exit at once.
        ["blocking", ms] => match ms.parse() {
            Ok(ms) => drop(tokio::task::spawn_blocking(move || std::thread::sleep(Duration::from_millis(ms)))),
            Err(_) => return false,
        },
        _ => return false,
    }
    true
}

/// The file for track `id`, or why it cannot be opened (an account not signed in answers as the real one), after `slow-open`.
pub async fn open(ctx: &Ctx, id: &str) -> Result<File, ErrCode> {
    // Host checks count these.
    log::warn!("open {id}");
    let slow = ctx.fake_stream.script.lock().unwrap().open_ms;
    if slow > 0 {
        tokio::time::sleep(Duration::from_millis(slow)).await;
    }
    fake_account::check(ctx)?;
    {
        let s = ctx.fake_stream.script.lock().unwrap();
        if s.refused.contains(id) {
            return Err(ErrCode::Refused);
        }
        if s.blocked.contains(id) {
            return Err(ErrCode::Blocked);
        }
        if s.busy.contains(id) {
            return Err(ErrCode::RateLimited);
        }
        if s.unplayable.contains(id) {
            return Err(ErrCode::Unplayable);
        }
    }
    let name = fake::track(id).and_then(|t| t.file).ok_or(ErrCode::Unplayable)?;
    let path = ctx.fake.as_ref().ok_or(ErrCode::Unplayable)?.join(name);
    let size = fs::metadata(&path).map_err(|_| ErrCode::Unplayable)?.len();
    Ok(File { path, size })
}

/// READ `len` bytes at `off` (to the end of its block at most), after `slow-read` and `drop-after`.
pub async fn read(ctx: &Ctx, handle: u32, f: &File, off: u64, len: usize) -> Result<Vec<u8>, ErrCode> {
    // Host checks count these; the logger lets warnings through only.
    log::warn!("read {handle} {off} {len}");
    let slow = ctx.fake_stream.script.lock().unwrap().slow_ms;
    if slow > 0 {
        tokio::time::sleep(Duration::from_millis(slow)).await;
    }
    let deadline = Instant::now() + stream::read_limit();
    let mut rx = ctx.fake_stream.drop_after.subscribe();
    loop {
        let dropped = matches!(*rx.borrow_and_update(), Some(d) if off >= d);
        if !dropped {
            break;
        }
        match tokio::time::timeout_at(deadline, rx.changed()).await {
            Ok(Ok(())) => {}
            _ => return Err(ErrCode::Offline),
        }
    }
    if off >= f.size {
        return Ok(Vec::new());
    }
    let block_end = (off / BLOCK as u64 + 1) * BLOCK as u64;
    let n = (len as u64).min(f.size - off).min(block_end - off) as usize;
    let mut buf = vec![0; n];
    fs::File::open(&f.path).and_then(|file| file.read_exact_at(&mut buf, off)).map_err(|_| ErrCode::Offline)?;
    Ok(buf)
}
