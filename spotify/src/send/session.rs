//! The upload session: the offer, tokens, per-file state, the idle timeout and cancel.
//!
//! One offer or session at a time (`Ctx`). An offer is an OFFER frame to r1player whose reply (OK with the folder
//! and what to do with a file that exists, or ERR) arrives through `Ctx::frame`; a sender that gives up while it
//! waits gets LS_GONE. An accepted offer becomes a `Session`: a token per file (with Skip, none for a file whose
//! name exists; none at all is a 204 and DONE at once), files written to `.<name>.part` and renamed when complete
//! (beside an existing file, or over it with Replace), PROGRESS at most every 250 ms, and one DONE when every file
//! is complete or failed, on a cancel from either end, on the card filling or after the idle limit. DONE goes out
//! only once every running upload has cleaned up its part.
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs::{File, OpenOptions};
use std::io::{self, Write};
use std::net::IpAddr;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use bytes::Bytes;
use http::StatusCode;
use http_body_util::BodyExt;
use sha2::{Digest, Sha256};
use tokio::sync::{oneshot, watch};

use crate::card::Flusher;
use crate::send::discovery::PeerLog;
use crate::send::dto::{FileInfo, Info, PrepareResponse, PrepareUpload};
use crate::send::names;
use crate::send::proto::{self, Frame};
use crate::send::wire::{self, Existing, Out};

const PROGRESS_EVERY: Duration = Duration::from_millis(250);
/// Upload data is gathered to this many bytes before each write to the card.
const WRITE_CHUNK: usize = 64 * 1024;

/// 32 random hex characters (session ids, tokens, the fingerprint).
pub fn random_hex() -> String {
    let mut b = [0u8; 16];
    getrandom::getrandom(&mut b).expect("getrandom");
    hex(&b)
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// What the handlers share.
pub struct Ctx {
    pub info: Info,
    out: Out,
    idle: Duration,
    next_id: AtomicU32,
    inner: Mutex<Inner>,
    peers: Mutex<PeerLog>,
}

struct Inner {
    state: State,
    /// The open offer's reply: Some(folder, mode) on OK, None on ERR.
    waiting: HashMap<u32, oneshot::Sender<Option<(String, Existing)>>>,
}

enum State {
    Idle,
    Offering { id: u32, peer: IpAddr },
    Running(Arc<Session>),
}

impl Inner {
    fn free(&self) -> bool {
        match &self.state {
            State::Idle => true,
            State::Offering { .. } => false,
            State::Running(s) => s.over(),
        }
    }
}

/// Answers a sender that gave up while its offer waited: LS_GONE, and the offer is forgotten.
struct OfferGuard<'a> {
    ctx: &'a Ctx,
    id: u32,
    armed: bool,
}

impl Drop for OfferGuard<'_> {
    fn drop(&mut self) {
        if !self.armed {
            return;
        }
        self.ctx.settle_offer(self.id);
        eprintln!("r1send: offer {} gone", self.id);
        self.ctx.send(wire::gone(self.id));
    }
}

impl Ctx {
    pub fn new(info: Info, out: Out, idle: Duration) -> Ctx {
        Ctx {
            info,
            out,
            idle,
            next_id: AtomicU32::new(1),
            inner: Mutex::new(Inner { state: State::Idle, waiting: HashMap::new() }),
            peers: Mutex::new(PeerLog::default()),
        }
    }

    fn send(&self, f: Frame) {
        let _ = self.out.send(f);
    }

    fn lock(&self) -> std::sync::MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(|e| e.into_inner())
    }

    /// A frame from r1player: HELLO, the reply to an OFFER, or CANCEL.
    pub fn frame(&self, f: Frame) {
        match f.ty {
            wire::LS_HELLO => self.send(wire::ok(f.id, proto::VERSION)),
            wire::LS_OK => self.reply(f.id, Some(wire::parse_ok(&f.payload))),
            wire::LS_ERR => self.reply(f.id, None),
            wire::LS_CANCEL => {
                if let Some(s) = self.running() {
                    s.end("cancelled");
                }
            }
            t => eprintln!("r1send: unexpected frame {t:#x}"),
        }
    }

    fn reply(&self, id: u32, answer: Option<(String, Existing)>) {
        match self.lock().waiting.remove(&id) {
            Some(tx) => {
                let _ = tx.send(answer);
            }
            None => eprintln!("r1send: reply to offer {id} ignored (gone)"),
        }
    }

    /// r1player has gone (the channel closed): a running session ends as cancelled. Waits up to `limit` for its
    /// uploads to delete their parts (blocking); whether they did.
    pub fn close(&self, limit: Duration) -> bool {
        let s = match &self.lock().state {
            State::Running(s) => s.clone(),
            _ => return true,
        };
        s.end("cancelled");
        let deadline = Instant::now() + limit;
        while !s.over() {
            if Instant::now() >= deadline {
                return false;
            }
            std::thread::sleep(Duration::from_millis(20));
        }
        true
    }

    /// A peer was heard (it registered, or announced itself): r1player hears of a new one or a new alias only, and
    /// of only so many in a row (it logs them).
    pub fn peer(&self, fingerprint: &str, alias: &str) {
        let tell = self.peers.lock().unwrap_or_else(|e| e.into_inner()).tell(Instant::now(), fingerprint, alias);
        if tell {
            self.send(wire::peer(alias));
        }
    }

    fn running(&self) -> Option<Arc<Session>> {
        match &self.lock().state {
            State::Running(s) if !s.ended() => Some(s.clone()),
            _ => None,
        }
    }

    /// The offer `id` is over: back to idle unless it became a session.
    fn settle_offer(&self, id: u32) {
        let mut g = self.lock();
        g.waiting.remove(&id);
        if matches!(g.state, State::Offering { id: i, .. } if i == id) {
            g.state = State::Idle;
        }
    }

    /// The offer `id` is still open (answered, and the sender has not cancelled since).
    fn is_offering(&self, id: u32) -> bool {
        matches!(self.lock().state, State::Offering { id: i, .. } if i == id)
    }

    /// The offer `id` becomes the running session `s`; false when it is no longer open (the sender cancelled).
    fn start_session(&self, id: u32, s: &Arc<Session>) -> bool {
        let mut g = self.lock();
        if !matches!(g.state, State::Offering { id: i, .. } if i == id) {
            return false;
        }
        g.state = State::Running(s.clone());
        true
    }

    /// `prepare-upload`: asks r1player and waits for the answer; the session and its tokens when accepted, None
    /// when every file exists and is skipped (204: nothing to send; DONE has gone out).
    pub async fn prepare(&self, peer: IpAddr, mut p: PrepareUpload) -> Result<Option<PrepareResponse>, StatusCode> {
        if p.files.is_empty() {
            return Err(StatusCode::BAD_REQUEST);
        }
        let id = loop {
            let id = self.next_id.fetch_add(1, Ordering::Relaxed);
            if id != 0 {
                break id;
            }
        };
        let (tx, rx) = oneshot::channel();
        {
            let mut g = self.lock();
            if !g.free() {
                return Err(StatusCode::CONFLICT);
            }
            g.state = State::Offering { id, peer };
            g.waiting.insert(id, tx);
        }
        let total = p.files.iter().fold(0u64, |a, (_, f)| a.saturating_add(f.size));
        let list: Vec<(String, u64)> = p.files.iter().map(|(_, f)| (f.file_name.clone(), f.size)).collect();
        let model = p.info.device_model.as_deref().unwrap_or("");
        eprintln!("r1send: offer {id} from {} ({peer}): {} files, {total} bytes", p.info.alias, list.len());
        self.send(wire::offer(id, &p.info.alias, model, total, &list));

        let mut guard = OfferGuard { ctx: self, id, armed: true };
        let (folder, mode) = match rx.await {
            Err(_) => return Err(StatusCode::CONFLICT), // the sender cancelled; the guard says GONE
            Ok(None) => {
                guard.armed = false;
                self.settle_offer(id);
                return Err(StatusCode::FORBIDDEN);
            }
            Ok(Some(answer)) => answer,
        };

        // Skip: the files whose name exists are left out. The guard stays armed while the card is looked at, so a
        // sender that goes meanwhile still gets GONE.
        let mut skipped = 0;
        if mode == Existing::Skip {
            let (dir, files) = (PathBuf::from(&folder), std::mem::take(&mut p.files));
            let Ok((kept, n)) = tokio::task::spawn_blocking(move || skip_existing(&dir, files)).await else {
                return Err(StatusCode::INTERNAL_SERVER_ERROR);
            };
            (p.files, skipped) = (kept, n);
            if skipped > 0 {
                eprintln!("r1send: offer {id}: {skipped} files exist, skipped");
            }
        }
        if p.files.is_empty() {
            if !self.is_offering(id) {
                return Err(StatusCode::CONFLICT); // the sender cancelled as the answer came; the guard says GONE
            }
            guard.armed = false;
            eprintln!("r1send: offer {id}: every file exists: nothing to receive");
            self.send(wire::done(0, 0, "", &folder, skipped));
            self.settle_offer(id);
            return Ok(None);
        }
        let s = Arc::new(Session::new(peer, PathBuf::from(&folder), p, mode, skipped, self.out.clone()));
        if !self.start_session(id, &s) {
            return Err(StatusCode::CONFLICT); // as above
        }
        guard.armed = false;
        s.watch_idle(self.idle);
        let resp = PrepareResponse { session_id: s.id.clone(), files: s.tokens() };

        // The folder, merged into when it exists; parts an earlier session left behind in the folders this one
        // writes into are deleted.
        let (dir, dirs) = (s.folder.clone(), s.write_dirs());
        let made = tokio::task::spawn_blocking(move || -> io::Result<()> {
            std::fs::create_dir_all(&dir)?;
            dirs.iter().for_each(|d| remove_parts(d));
            Ok(())
        })
        .await;
        match made {
            Ok(Ok(())) => {}
            Ok(Err(e)) => {
                eprintln!("r1send: folder {folder}: {e}");
                s.end(if is_enospc(&e) { "card_full" } else { "error" });
                return Err(StatusCode::INTERNAL_SERVER_ERROR);
            }
            Err(_) => {
                s.end("error");
                return Err(StatusCode::INTERNAL_SERVER_ERROR);
            }
        }
        s.touch();
        Ok(Some(resp))
    }

    /// `upload?sessionId&fileId&token`: checks the request and streams the body to the card.
    pub async fn upload<B>(&self, peer: IpAddr, q: &HashMap<String, String>, body: B) -> StatusCode
    where
        B: hyper::body::Body<Data = Bytes> + Unpin,
        B::Error: std::fmt::Display,
    {
        let (Some(sid), Some(fid), Some(token)) = (q.get("sessionId"), q.get("fileId"), q.get("token")) else {
            return StatusCode::BAD_REQUEST;
        };
        match self.running() {
            Some(s) if s.id == *sid && s.peer == peer => s.receive(fid, token, body).await,
            _ => StatusCode::FORBIDDEN,
        }
    }

    /// `cancel?sessionId`: the sender gave up, while its offer waits or during the transfer.
    pub fn sender_cancel(&self, peer: IpAddr, sid: Option<&str>) -> StatusCode {
        let mut g = self.lock();
        match &g.state {
            State::Offering { id, peer: p } if *p == peer => {
                // Dropping the reply's sender ends the waiting prepare, whose guard says GONE. Answered already
                // (the prepare is looking for files to skip): back to idle, which that prepare sees.
                let id = *id;
                if g.waiting.remove(&id).is_none() {
                    g.state = State::Idle;
                }
                StatusCode::OK
            }
            State::Running(s) if !s.ended() => {
                if s.peer != peer || sid.is_some_and(|x| x != s.id) {
                    return StatusCode::FORBIDDEN;
                }
                let s = s.clone();
                drop(g);
                s.end("sender_cancelled");
                StatusCode::OK
            }
            _ => StatusCode::OK,
        }
    }
}

fn is_enospc(e: &io::Error) -> bool {
    e.raw_os_error() == Some(libc::ENOSPC)
}

/// The file's final path as sent: `dir` and the cleaned name's parts.
fn sent_path(dir: &Path, sent: &str) -> PathBuf {
    names::clean_rel(sent).iter().fold(dir.to_path_buf(), |d, p| d.join(p))
}

/// The files whose path under `dir` is free (whatever exists there, a folder too, is skipped), and how many file
/// ids were skipped (blocking).
fn skip_existing(dir: &Path, files: Vec<(String, FileInfo)>) -> (Vec<(String, FileInfo)>, usize) {
    let skip: HashSet<String> = files
        .iter()
        .filter(|(_, f)| sent_path(dir, &f.file_name).symlink_metadata().is_ok())
        .map(|(id, _)| id.clone())
        .collect();
    (files.into_iter().filter(|(id, _)| !skip.contains(id)).collect(), skip.len())
}

/// Deletes the `.*.part` files in `dir` (not in its subfolders; a missing folder is fine).
fn remove_parts(dir: &Path) {
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    for e in rd.flatten() {
        if e.file_type().is_ok_and(|t| t.is_file()) && names::is_part(&e.file_name().to_string_lossy()) {
            let _ = std::fs::remove_file(e.path());
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum St {
    Pending,
    Receiving,
    Done,
    Failed,
}

struct Entry {
    token: String,
    name: String,
    /// The size the sender declared: the upload fails past it.
    size: u64,
    sha256: Option<String>,
    modified: Option<String>,
    accessed: Option<String>,
    st: St,
}

/// What an upload needs to know about its file.
struct Begun {
    name: String,
    size: u64,
    sha256: Option<String>,
    modified: Option<String>,
    accessed: Option<String>,
}

struct Prog {
    files: HashMap<String, Entry>,
    received: usize,
    settled: usize,
    bytes: u64,
    /// Uploads between `begin` and `settle`.
    active: usize,
    /// Why the session ended ("" when every file is through).
    reason: Option<&'static str>,
    done_sent: bool,
    last_progress: Option<Instant>,
    last_data: Instant,
}

/// An accepted offer.
pub struct Session {
    id: String,
    peer: IpAddr,
    folder: PathBuf,
    mode: Existing,
    /// Accepted files (those skipped are not counted).
    count: usize,
    /// Files left out because they existed (DONE's last field).
    skipped: usize,
    total: u64,
    out: Out,
    m: Mutex<Prog>,
    ended: watch::Sender<bool>,
    /// Held while a name is chosen and its part made, and while a part is renamed.
    names: Mutex<()>,
}

async fn wait_ended(rx: &mut watch::Receiver<bool>) {
    let _ = rx.wait_for(|e| *e).await;
}

/// Ends an upload: a part left behind is deleted, and the file counts received or failed.
struct FileGuard {
    s: Arc<Session>,
    fid: String,
    part: Option<PathBuf>,
    name: String,
    ok: bool,
}

impl Drop for FileGuard {
    fn drop(&mut self) {
        let (s, fid, name, ok) =
            (self.s.clone(), std::mem::take(&mut self.fid), std::mem::take(&mut self.name), self.ok);
        let Some(p) = self.part.take() else {
            s.settle(&fid, ok, &name);
            return;
        };
        // Unlinking a large part can be slow on the card: off the runtime's threads, and settled after it, so
        // DONE never precedes the cleanup.
        let unlink = move || {
            let _ = std::fs::remove_file(p);
            s.settle(&fid, ok, &name);
        };
        match tokio::runtime::Handle::try_current() {
            Ok(h) => drop(h.spawn_blocking(unlink)),
            Err(_) => unlink(),
        }
    }
}

impl Session {
    fn new(peer: IpAddr, folder: PathBuf, p: PrepareUpload, mode: Existing, skipped: usize, out: Out) -> Session {
        let total = p.files.iter().fold(0u64, |a, (_, f)| a.saturating_add(f.size));
        let files: HashMap<String, Entry> = p
            .files
            .into_iter()
            .map(|(id, f)| {
                let (modified, accessed) = f.metadata.map(|m| (m.modified, m.accessed)).unwrap_or_default();
                let sha256 = f.sha256.filter(|s| !s.is_empty()).map(|s| s.to_ascii_lowercase());
                let (name, size) = (f.file_name, f.size);
                (id, Entry { token: random_hex(), name, size, sha256, modified, accessed, st: St::Pending })
            })
            .collect();
        // A file id given twice counts once.
        let count = files.len();
        let prog = Prog {
            files,
            received: 0,
            settled: 0,
            bytes: 0,
            active: 0,
            reason: None,
            done_sent: false,
            last_progress: None,
            last_data: Instant::now(),
        };
        Session {
            id: random_hex(),
            peer,
            folder,
            mode,
            count,
            skipped,
            total,
            out,
            m: Mutex::new(prog),
            ended: watch::channel(false).0,
            names: Mutex::new(()),
        }
    }

    fn lock(&self) -> std::sync::MutexGuard<'_, Prog> {
        self.m.lock().unwrap_or_else(|e| e.into_inner())
    }

    /// The folders this session's files go to: the chosen folder and each file's subfolder.
    fn write_dirs(&self) -> Vec<PathBuf> {
        let mut dirs: std::collections::BTreeSet<PathBuf> = [self.folder.clone()].into();
        for e in self.lock().files.values() {
            let parts = names::clean_rel(&e.name);
            dirs.insert(parts[..parts.len() - 1].iter().fold(self.folder.clone(), |d, p| d.join(p)));
        }
        dirs.into_iter().collect()
    }

    fn tokens(&self) -> BTreeMap<String, String> {
        self.lock().files.iter().map(|(id, e)| (id.clone(), e.token.clone())).collect()
    }

    fn ended(&self) -> bool {
        *self.ended.borrow()
    }

    /// DONE has gone out: the next offer may start.
    fn over(&self) -> bool {
        self.lock().done_sent
    }

    fn touch(&self) {
        self.lock().last_data = Instant::now();
    }

    /// Ends the session (the first reason wins); DONE follows once no upload is running.
    fn end(&self, reason: &'static str) {
        let mut g = self.lock();
        if g.reason.is_some() {
            return;
        }
        eprintln!("r1send: session ends ({})", if reason.is_empty() { "complete" } else { reason });
        g.reason = Some(reason);
        self.ended.send_replace(true);
        self.maybe_done(&mut g);
    }

    fn maybe_done(&self, g: &mut Prog) {
        let Some(reason) = g.reason else { return };
        if g.active > 0 || g.done_sent {
            return;
        }
        g.done_sent = true;
        let folder = self.folder.to_string_lossy();
        let _ = self.out.send(wire::done(g.received, self.count - g.received, reason, &folder, self.skipped));
    }

    fn progress(&self, g: &mut Prog, name: &str) {
        g.last_progress = Some(Instant::now());
        // Files done counts failed files too, so "File i of n" moves past them.
        let _ = self.out.send(wire::progress(g.settled, self.count, g.bytes, self.total, name, g.received));
    }

    /// Starts an upload of `fid`: 403 for an unknown file or a wrong token, 409 when it is not waiting.
    fn begin(&self, fid: &str, token: &str) -> Result<Begun, StatusCode> {
        let mut g = self.lock();
        if g.reason.is_some() {
            return Err(StatusCode::FORBIDDEN);
        }
        let e = match g.files.get_mut(fid) {
            Some(e) if e.token == token => e,
            _ => return Err(StatusCode::FORBIDDEN),
        };
        if e.st != St::Pending {
            return Err(StatusCode::CONFLICT);
        }
        e.st = St::Receiving;
        let b = Begun {
            name: e.name.clone(),
            size: e.size,
            sha256: e.sha256.clone(),
            modified: e.modified.clone(),
            accessed: e.accessed.clone(),
        };
        g.active += 1;
        g.last_data = Instant::now();
        Ok(b)
    }

    /// `n` more bytes arrived (the idle clock restarts).
    fn data(&self, n: usize, name: &str) {
        let mut g = self.lock();
        g.bytes = g.bytes.saturating_add(n as u64);
        g.last_data = Instant::now();
        if g.last_progress.is_none_or(|t| t.elapsed() >= PROGRESS_EVERY) {
            self.progress(&mut g, name);
        }
    }

    /// An upload is over (received or failed).
    fn settle(&self, fid: &str, ok: bool, name: &str) {
        let mut g = self.lock();
        if let Some(e) = g.files.get_mut(fid) {
            e.st = if ok { St::Done } else { St::Failed };
        }
        g.settled += 1;
        g.received += ok as usize;
        g.active -= 1;
        g.last_data = Instant::now();
        self.progress(&mut g, name);
        if g.settled == self.count && g.reason.is_none() {
            g.reason = Some("");
            self.ended.send_replace(true);
        }
        self.maybe_done(&mut g);
    }

    /// Ends the session with "timeout" after `idle` without upload data.
    fn watch_idle(self: &Arc<Self>, idle: Duration) {
        let s = self.clone();
        tokio::spawn(async move {
            let mut ended = s.ended.subscribe();
            loop {
                let deadline = s.lock().last_data + idle;
                if Instant::now() >= deadline {
                    s.end("timeout");
                    return;
                }
                tokio::select! {
                    _ = tokio::time::sleep_until(deadline.into()) => {}
                    _ = wait_ended(&mut ended) => return,
                }
            }
        });
    }

    /// Whether a complete file goes over the one at `p`: Replace, and `p` is not a folder.
    fn replaces(&self, p: &Path) -> bool {
        self.mode == Existing::Replace && !p.symlink_metadata().is_ok_and(|m| m.is_dir())
    }

    /// The file's final path (a free name; with Replace, the name as sent unless another upload writes to it) and
    /// its part, made (blocking).
    fn open_part(&self, sent: &str) -> io::Result<(PathBuf, PathBuf, File)> {
        let parts = names::clean_rel(sent);
        let (last, dirs) = parts.split_last().expect("clean_rel is never empty");
        let dir = dirs.iter().fold(self.folder.clone(), |d, p| d.join(p));
        std::fs::create_dir_all(&dir)?;
        let _g = self.names.lock().unwrap_or_else(|e| e.into_inner());
        let mut over = self.replaces(&dir.join(last));
        loop {
            let final_ = if over { dir.join(last) } else { names::unique_path_by(&dir, last, taken) };
            let part = names::part_path(&final_);
            match OpenOptions::new().write(true).create_new(true).open(&part) {
                Ok(f) => return Ok((final_, part, f)),
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {
                    over = false; // another upload of the same name: this one goes beside
                    continue;
                }
                Err(e) => return Err(e),
            }
        }
    }

    /// Renames a complete part to its final name (over the old file with Replace: the rename swaps it at once),
    /// or to a free one if that was taken meanwhile (blocking).
    fn place(&self, part: &Path, final_: &Path) -> io::Result<PathBuf> {
        let _g = self.names.lock().unwrap_or_else(|e| e.into_inner());
        let mut target = final_.to_path_buf();
        if target.symlink_metadata().is_ok() && !self.replaces(&target) {
            let name = final_.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            target = names::unique_path_by(final_.parent().unwrap_or(&self.folder), &name, taken);
        }
        std::fs::rename(part, &target)?;
        Ok(target)
    }

    fn io_failed(&self, what: &str, e: &io::Error) -> StatusCode {
        eprintln!("r1send: {what}: {e}");
        if is_enospc(e) {
            self.end("card_full");
            return StatusCode::INSUFFICIENT_STORAGE;
        }
        StatusCode::INTERNAL_SERVER_ERROR
    }

    /// Streams one file's body to its part and renames it when complete.
    async fn receive<B>(self: Arc<Self>, fid: &str, token: &str, mut body: B) -> StatusCode
    where
        B: hyper::body::Body<Data = Bytes> + Unpin,
        B::Error: std::fmt::Display,
    {
        let b = match self.begin(fid, token) {
            Ok(b) => b,
            Err(c) => return c,
        };
        let mut guard = FileGuard { s: self.clone(), fid: fid.to_string(), part: None, name: String::new(), ok: false };

        let (s, sent) = (self.clone(), b.name.clone());
        let (final_, part, file) = match tokio::task::spawn_blocking(move || s.open_part(&sent)).await {
            Ok(Ok(x)) => x,
            Ok(Err(e)) => return self.io_failed(&b.name, &e),
            Err(_) => return StatusCode::INTERNAL_SERVER_ERROR,
        };
        guard.part = Some(part.clone());
        guard.name = final_.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();

        let mut w =
            Writer {
                file,
                buf: Vec::with_capacity(WRITE_CHUNK),
                hash: b.sha256.as_ref().map(|_| Sha256::new()),
                card: Flusher::new(0),
            };
        let mut ended = self.ended.subscribe();
        let mut got = 0u64;
        loop {
            let frame = tokio::select! {
                f = body.frame() => f,
                _ = wait_ended(&mut ended) => return StatusCode::CONFLICT,
            };
            match frame {
                None => break,
                Some(Err(e)) => {
                    eprintln!("r1send: {}: body: {e}", b.name);
                    return StatusCode::BAD_REQUEST;
                }
                Some(Ok(f)) => {
                    let Ok(d) = f.into_data() else { continue };
                    got = got.saturating_add(d.len() as u64);
                    if got > b.size {
                        // Never more than was offered (and checked for room on the card): the part goes.
                        eprintln!("r1send: {}: more than the {} bytes offered", b.name, b.size);
                        return StatusCode::PAYLOAD_TOO_LARGE;
                    }
                    self.data(d.len(), &guard.name);
                    w.buf.extend_from_slice(&d);
                }
            }
            if w.buf.len() >= WRITE_CHUNK {
                w = match w.write().await {
                    Ok(w) => w,
                    Err(e) => return self.io_failed(&b.name, &e),
                };
                if self.ended() {
                    return StatusCode::CONFLICT;
                }
            }
        }
        let times = (b.accessed.as_deref().and_then(parse_iso8601), b.modified.as_deref().and_then(parse_iso8601));
        let (s, want) = (self.clone(), b.sha256.clone());
        // Ok(None): the sha256 does not match.
        let done = tokio::task::spawn_blocking(move || -> io::Result<Option<PathBuf>> {
            let (file, hash) = w.finish()?;
            set_times(&file, times);
            file.sync_all()?;
            drop(file);
            if let (Some(h), Some(want)) = (hash, want) {
                if hex(&h.finalize()) != want {
                    return Ok(None);
                }
            }
            s.place(&part, &final_).map(Some)
        })
        .await;
        let placed = match done {
            Ok(Ok(Some(placed))) => placed,
            Ok(Ok(None)) => {
                eprintln!("r1send: {}: sha256 mismatch", guard.name);
                return StatusCode::UNPROCESSABLE_ENTITY;
            }
            Ok(Err(e)) => return self.io_failed(&guard.name, &e),
            Err(_) => return StatusCode::INTERNAL_SERVER_ERROR,
        };
        guard.part = None;
        guard.ok = true;
        guard.name = placed.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        StatusCode::OK
    }
}

/// Whether a name is in use, as a file or as another upload's part.
fn taken(p: &Path) -> bool {
    p.symlink_metadata().is_ok() || names::part_path(p).symlink_metadata().is_ok()
}

/// A part being written: data is gathered in `buf` and written off the runtime's threads.
struct Writer {
    file: File,
    buf: Vec<u8>,
    hash: Option<Sha256>,
    card: Flusher,
}

impl Writer {
    fn flush(&mut self) -> io::Result<()> {
        if let Some(h) = self.hash.as_mut() {
            h.update(&self.buf);
        }
        let r = self.file.write_all(&self.buf).and_then(|()| self.card.wrote(&self.file, self.buf.len()));
        self.buf.clear();
        r
    }

    async fn write(mut self) -> io::Result<Writer> {
        tokio::task::spawn_blocking(move || self.flush().map(|_| self))
            .await
            .unwrap_or_else(|_| Err(io::Error::other("write task failed")))
    }

    fn finish(mut self) -> io::Result<(File, Option<Sha256>)> {
        self.flush()?;
        Ok((self.file, self.hash))
    }
}

/// Sets a file's access and modification times (seconds, nanoseconds since 1970); None leaves one as it is.
fn set_times(f: &File, (atime, mtime): (Option<(i64, u32)>, Option<(i64, u32)>)) {
    use std::os::fd::AsRawFd;
    if atime.is_none() && mtime.is_none() {
        return;
    }
    let ts = |t: Option<(i64, u32)>| match t {
        Some((s, ns)) => libc::timespec { tv_sec: s as libc::time_t, tv_nsec: ns as _ },
        None => libc::timespec { tv_sec: 0, tv_nsec: libc::UTIME_OMIT as _ },
    };
    let times = [ts(atime), ts(mtime)];
    // SAFETY: the fd is open for the call's duration and `times` is two valid timespecs.
    if unsafe { libc::futimens(f.as_raw_fd(), times.as_ptr()) } != 0 {
        eprintln!("r1send: set times: {}", io::Error::last_os_error());
    }
}

/// Days from 1970-01-01 to a proleptic Gregorian date.
fn days_from_civil(y: i64, m: u32, d: u32) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let mp = (m as i64 + 9) % 12;
    let doy = (153 * mp + 2) / 5 + d as i64 - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146097 + doe - 719468
}

/// An ISO 8601 date and time (`2024-05-01T10:00:00Z`, fractions, `+02:00` or `+0200`; no zone is UTC) as
/// seconds and nanoseconds since 1970.
pub fn parse_iso8601(s: &str) -> Option<(i64, u32)> {
    let s = s.trim();
    let num =
        |t: &str| -> Option<u32> { (!t.is_empty() && t.bytes().all(|c| c.is_ascii_digit())).then(|| t.parse().ok())? };
    let (date, rest) = s.split_at(s.find(['T', 't', ' ']).unwrap_or(s.len()));
    let mut dp = date.splitn(3, '-');
    let (y, mo, d) = (num(dp.next()?)? as i64, num(dp.next()?)?, num(dp.next()?)?);
    if !(1..=12).contains(&mo) || !(1..=31).contains(&d) {
        return None;
    }
    let rest = rest.get(1..).unwrap_or("");
    // The zone: Z, +hh:mm, -hhmm or none.
    let (time, off) = match rest.find(['Z', 'z', '+', '-']) {
        Some(i) => {
            let z = &rest[i..];
            let off = if z.eq_ignore_ascii_case("z") {
                0
            } else {
                let sign = if z.starts_with('-') { -1 } else { 1 };
                let hm = z[1..].replace(':', "");
                // Digits only before slicing by byte: `+aé1` is four bytes too.
                if hm.len() != 4 || !hm.bytes().all(|b| b.is_ascii_digit()) {
                    return None;
                }
                sign * (num(&hm[..2])? as i64 * 3600 + num(&hm[2..])? as i64 * 60)
            };
            (&rest[..i], off)
        }
        None => (rest, 0),
    };
    let (mut h, mut mi, mut sec, mut ns) = (0, 0, 0, 0u32);
    if !time.is_empty() {
        let (hms, frac) = time.split_once(['.', ',']).unwrap_or((time, ""));
        let mut tp = hms.splitn(3, ':');
        h = num(tp.next()?)?;
        mi = num(tp.next()?)?;
        sec = tp.next().map(num).unwrap_or(Some(0))?;
        if h > 23 || mi > 59 || sec > 60 {
            return None;
        }
        if !frac.is_empty() {
            let digits: String = frac.chars().take(9).collect();
            ns = num(&digits)? * 10u32.pow(9 - digits.len() as u32);
        }
    }
    let secs = days_from_civil(y, mo, d) * 86400 + h as i64 * 3600 + mi as i64 * 60 + sec as i64 - off;
    Some((secs, ns))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn iso8601_forms() {
        assert_eq!(parse_iso8601("2024-05-01T10:00:00Z"), Some((1714557600, 0)));
        assert_eq!(parse_iso8601("2024-05-01T10:00:00.250Z"), Some((1714557600, 250_000_000)));
        assert_eq!(parse_iso8601("2024-05-01T12:00:00+02:00"), Some((1714557600, 0)));
        assert_eq!(parse_iso8601("2024-05-01T05:30:00-0430"), Some((1714557600, 0)));
        assert_eq!(parse_iso8601("2024-05-01T10:00:00.123456"), Some((1714557600, 123_456_000)));
        assert_eq!(parse_iso8601("1970-01-01"), Some((0, 0)));
        assert_eq!(parse_iso8601("yesterday"), None);
        assert_eq!(parse_iso8601("2024-13-01T00:00:00Z"), None);
        assert_eq!(parse_iso8601(""), None);
    }

    #[test]
    fn iso8601_hostile_never_panics() {
        for s in ["2024-05-01T10:00:00+aé1", "2024-05-01T10:00:00+0é1", "2024-05-01T10:00:00+é", "2024-05-01T10:00:00-é:1",
            "2024-05-01T10:00:00+12:3é", "2024-05-01T10:00:00.é", "2024-05-01T1é:00:00Z", "é", "-", "+", "T", "TZ", "T+",
            "2024-05-01T", "2024-05-01Té", "9999999999-01-01", "4294967295-12-31T23:59:60.999999999-9959",
            "2024-05-01T10:00:00.1234567890123Z", "2024-05-01T10:00:00+00:00:00", "2024-05-01T10:00:00+ab:cd"]
        {
            let _ = parse_iso8601(s);
        }
        assert_eq!(parse_iso8601("2024-05-01T10:00:00+aé1"), None);
        assert_eq!(parse_iso8601("2024-05-01T10:00:00+ab:cd"), None);
        // Every string of up to four characters from a hostile alphabet after a good date and time.
        let alpha = ['0', '9', '+', '-', ':', '.', 'Z', 'T', ' ', 'é', '€', '😀', 'a'];
        let mut n = 0;
        let mut each = |tail: &str| {
            let _ = parse_iso8601(&format!("2024-05-01T10:00:00{tail}"));
            let _ = parse_iso8601(&format!("2024-05-01T10:00{tail}"));
            let _ = parse_iso8601(&format!("2024-05-01{tail}"));
            let _ = parse_iso8601(tail);
            n += 1;
        };
        for a in alpha {
            for b in alpha {
                for c in alpha {
                    for d in alpha {
                        each(&format!("{a}{b}{c}{d}"));
                    }
                    each(&format!("{a}{b}{c}"));
                }
                each(&format!("{a}{b}"));
            }
            each(&a.to_string());
        }
        assert!(n > 28_000);
    }

    #[test]
    fn random_hex_is_32() {
        let a = random_hex();
        assert_eq!(a.len(), 32);
        assert!(a.chars().all(|c| c.is_ascii_hexdigit()));
        assert_ne!(a, random_hex());
    }
}
