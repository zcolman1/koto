//! Stream channel (fd 4) OPEN/READ/CLOSE and the app channel's PREPARE/QUALITY. main.rs and app.rs call these on
//! the runtime's one thread; each request is answered from a task it spawns.
//! At most two streams are open (the current track and the next). Each has a task that opens it (fetch.rs) and
//! then fetches its blocks one at a time into its cache (cache.rs): first blocks 0, 1 and the last (what the
//! decoder reads at open, and what PREPARE waits for), then the read-ahead from the latest READ, in bursts.
//! With --fake, a stream is a fixture file (fake_stream.rs).
use std::{
    future::Future,
    sync::{Arc, Mutex, OnceLock},
    time::Duration,
};

use librespot_core::SpotifyId;
use tokio::{
    sync::{watch, Notify},
    task::AbortHandle,
    time::Instant,
};

use crate::spot::{
    cache::{self, Cache},
    fake_stream, fetch,
    proto::{self, ErrCode, Frame, Type},
    Ctx,
};

const MAX_STREAMS: usize = 2;
/// An open that takes longer is offline (session, metadata, key, CDN and header together).
const OPEN_LIMIT: Duration = Duration::from_secs(20);
/// After a failed block fetch, before the next try while a READ waits.
const RETRY: Duration = Duration::from_secs(1);
/// With nothing waiting, the tries back off from RETRY, doubling, to this.
const BACKOFF_MAX: Duration = Duration::from_secs(60);

/// How long a READ (or PREPARE's blocks) may wait: `R1SPOT_READ_LIMIT_MS`, default 10 s.
pub fn read_limit() -> Duration {
    static LIMIT: OnceLock<Duration> = OnceLock::new();
    *LIMIT.get_or_init(|| {
        let ms = std::env::var("R1SPOT_READ_LIMIT_MS").ok().and_then(|v| v.parse().ok()).unwrap_or(10_000);
        Duration::from_millis(ms)
    })
}

pub struct State {
    inner: Mutex<Inner>,
}

struct Inner {
    /// QUALITY: the bitrate asked for at the next open.
    kbps: u32,
    next_handle: u32,
    /// The LRU clock.
    tick: u64,
    streams: Vec<Entry>,
}

impl State {
    /// `kbps`: the bitrate asked for until a QUALITY (main.rs's --quality).
    pub fn new(kbps: u32) -> State {
        State { inner: Mutex::new(Inner { kbps, next_handle: 1, tick: 0, streams: Vec::new() }) }
    }
}

/// The stream's open: None while opening.
type Ready = Option<Result<Arc<Open>, ErrCode>>;

/// One open (or opening, or prepared) stream. Dropping it stops its task.
struct Entry {
    id: String,
    /// The bitrate asked when it was opened.
    kbps: u32,
    used: u64,
    serial: u64,
    /// OPEN's handles on it; none for a stream only prepared.
    handles: Vec<u32>,
    ready: watch::Receiver<Ready>,
    task: AbortHandle,
}

impl Drop for Entry {
    fn drop(&mut self) {
        self.task.abort();
    }
}

impl Entry {
    /// Opened, or still opening (the task alive).
    fn alive(&self) -> bool {
        match &*self.ready.borrow() {
            Some(Ok(_)) => true,
            Some(Err(_)) => false,
            None => self.ready.has_changed().is_ok(),
        }
    }
}

struct Open {
    kbps: u32,
    gain: Option<[f32; 4]>,
    size: u64,
    src: Src,
}

enum Src {
    Remote(Blocks),
    Fake(fake_stream::File),
}

/// A remote stream: its file on the CDN and its blocks.
struct Blocks {
    remote: Remote,
    /// What the decoder reads at open, and what PREPARE waits for.
    first: Vec<u64>,
    feed: Feed,
}

enum Remote {
    Spotify(fetch::Remote),
    Tidal(crate::tidal::stream::Remote),
}

impl Remote {
    async fn block(&self, block: u64) -> Result<Vec<u8>, ErrCode> {
        match self {
            Remote::Spotify(r) => fetch::fetch_block(r, block).await,
            Remote::Tidal(r) => r.block(block).await,
        }
    }
}

/// One stream's blocks, shared by its READs and its fetcher. `landed` counts blocks fetched; its sender lives in
/// the fetcher, so a closed stream's waiters see the channel close.
struct Feed {
    place: Mutex<Place>,
    kick: Notify,
    landed: watch::Receiver<u64>,
}

struct Place {
    cache: Cache,
    /// The latest READ's offset; the read-ahead runs from it.
    at: Option<u64>,
    /// Blocks to fetch before any read-ahead: 0, 1 and the last.
    first: Vec<u64>,
    /// READs and PREPAREs waiting on a block.
    waiting: u32,
    /// Filling the read-ahead to full.
    burst: bool,
    /// Failed fetches in a row, and when the last one failed.
    fails: u32,
    failed_at: Option<Instant>,
}

/// What the fetcher does next.
#[derive(Debug, PartialEq, Eq)]
enum Next {
    Fetch(u64),
    /// Until a kick, or the time given (a READ waits on a failed fetch: try again then).
    Wait(Option<Instant>),
}

/// The wait before the next try after `fails` failures in a row with nothing waiting: 1 s, 2 s, 4 s ... 60 s.
fn backoff(fails: u32) -> Duration {
    RETRY.saturating_mul(1 << fails.saturating_sub(1).min(6)).min(BACKOFF_MAX)
}

impl Place {
    fn new(cache: Cache, first: Vec<u64>) -> Place {
        Place { cache, at: None, first, waiting: 0, burst: false, fails: 0, failed_at: None }
    }

    /// A READ: the read place moves to `off` (for the read-ahead and the cache's keeping alike). The bytes if
    /// held, and whether the fetcher must look again: a miss, or the read-ahead under half full.
    fn read(&mut self, off: u64, len: usize) -> (Option<Vec<u8>>, bool) {
        self.at = Some(off);
        let low = self.cache.low(off);
        (self.cache.get(off, len).map(<[u8]>::to_vec), low)
    }

    /// The next block to fetch (marked in flight), or how long to wait.
    fn next(&mut self, now: Instant) -> Next {
        let cache = &self.cache;
        self.first.retain(|&b| !cache.holds(b));
        let wanted = self.at.map(|at| self.cache.wanted(at)).unwrap_or_default();
        let at_block = self.at.map(|at| at / cache::BLOCK as u64);
        let b = if wanted.first().is_some() && wanted.first() == at_block.as_ref() {
            // A READ waits on it: before the first blocks.
            at_block
        } else if let Some(&b) = self.first.first() {
            Some(b)
        } else if wanted.is_empty() {
            self.burst = false;
            None
        } else if self.burst || self.at.is_some_and(|at| self.cache.low(at)) {
            // Under half full: fill it to full.
            self.burst = true;
            wanted.first().copied()
        } else {
            None
        };
        let Some(b) = b else { return Next::Wait(None) };
        if let Some(t) = self.failed_at {
            // After a failure: soon while someone waits; else backing off, and only when a READ looks again
            // (no timer: a paused stream with the network gone stays quiet).
            if self.waiting > 0 && now < t + RETRY {
                return Next::Wait(Some(t + RETRY));
            }
            if self.waiting == 0 && now < t + backoff(self.fails) {
                return Next::Wait(None);
            }
        }
        self.cache.mark_in_flight(b);
        Next::Fetch(b)
    }

    /// A fetch of `block` ended.
    fn landed(&mut self, block: u64, r: Result<Vec<u8>, ErrCode>, now: Instant) {
        self.cache.clear_in_flight(block);
        match r {
            Ok(d) => {
                // Fetched once, even if the cache drops it again at once.
                self.first.retain(|&x| x != block);
                self.cache.insert(block, d);
                (self.fails, self.failed_at) = (0, None);
            }
            Err(_) => {
                self.fails += 1;
                self.failed_at = Some(now);
                self.burst = false;
            }
        }
    }
}

/// Counts a READ or PREPARE as waiting while it lives.
struct Waiting<'a>(&'a Feed);

impl<'a> Waiting<'a> {
    fn new(feed: &'a Feed) -> Waiting<'a> {
        feed.place.lock().unwrap().waiting += 1;
        feed.kick.notify_one();
        Waiting(feed)
    }
}

impl Drop for Waiting<'_> {
    fn drop(&mut self) {
        self.0.place.lock().unwrap().waiting -= 1;
    }
}

fn bad(out: &crate::spot::Out, id: u32) {
    let _ = out.send(proto::err(id, ErrCode::BadRequest.as_str(), "bad request"));
}

/// OPEN/READ/CLOSE from fd 4; replies on `ctx.stream_out`.
pub fn handle(ctx: &Arc<Ctx>, f: Frame) {
    if f.ty == Type::Open as u8 {
        open(ctx, f)
    } else if f.ty == Type::Read as u8 {
        read(ctx, f)
    } else if f.ty == Type::Close as u8 {
        close(ctx, f)
    } else {
        bad(&ctx.stream_out, f.id)
    }
}

/// The track id of an OPEN or PREPARE, if well formed.
fn track_id(ctx: &Ctx, f: &Frame) -> Option<String> {
    let fields = proto::fields(&f.payload);
    match fields.as_slice() {
        [id] if ctx.tidal.is_some() => crate::tidal::valid_id(id).then(|| id.to_string()),
        [id] if SpotifyId::from_base62(id).is_ok() => Some(id.to_string()),
        _ => None,
    }
}

/// Which stream a new one closes, given each open stream's (last use, has OPEN handles): Some(None) when there is
/// room, Some(Some(i)) to close stream i, None when the new one is a PREPARE (`open` false) and every stream is in
/// use. The least recently used without handles goes first: a paused track's stream is not read, so its last use
/// says nothing, and a PREPARE (a Quality pick, a shuffle) must never close it. An OPEN with both in use closes the
/// least recently used; that stream's READs then answer offline (koto pauses and opens it again).
fn victim(streams: &[(u64, bool)], open: bool) -> Option<Option<usize>> {
    if streams.len() < MAX_STREAMS {
        return Some(None);
    }
    let oldest = |in_use: bool| (0..streams.len()).filter(|&i| streams[i].1 == in_use).min_by_key(|&i| streams[i].0);
    match oldest(false) {
        Some(i) => Some(Some(i)),
        None if open => Some(oldest(true)),
        None => None,
    }
}

/// The stream for `id` at the current quality: the one open or opening, else a new one (closing one beyond two, as
/// `victim` picks). Its serial and its open; None for a PREPARE dropped because both streams are in use.
fn stream_for(ctx: &Arc<Ctx>, id: &str, open: bool) -> Option<(u64, watch::Receiver<Ready>)> {
    let mut g = ctx.stream.inner.lock().unwrap();
    g.tick += 1;
    let (tick, kbps) = (g.tick, g.kbps);
    g.streams.retain(Entry::alive);
    if let Some(e) = g.streams.iter_mut().find(|e| e.id == id && e.kbps == kbps) {
        e.used = tick;
        return Some((e.serial, e.ready.clone()));
    }
    loop {
        let slots: Vec<(u64, bool)> = g.streams.iter().map(|e| (e.used, !e.handles.is_empty())).collect();
        match victim(&slots, open)? {
            Some(i) => drop(g.streams.remove(i)),
            None => break,
        }
    }
    let (tx, rx) = watch::channel(None);
    let task = tokio::spawn(run(ctx.clone(), id.to_string(), kbps, tx)).abort_handle();
    g.streams.push(Entry { id: id.to_string(), kbps, used: tick, serial: tick, handles: Vec::new(), ready: rx.clone(), task });
    Some((tick, rx))
}

async fn opened(rx: &mut watch::Receiver<Ready>) -> Result<Arc<Open>, ErrCode> {
    match rx.wait_for(Option::is_some).await {
        Ok(r) => r.clone().unwrap_or(Err(ErrCode::Offline)),
        // The stream was closed while opening.
        Err(_) => Err(ErrCode::Offline),
    }
}

/// A stream's task: open it, then (remote) fetch its blocks until it is closed.
async fn run(ctx: Arc<Ctx>, id: String, kbps: u32, tx: watch::Sender<Ready>) {
    match tokio::time::timeout(OPEN_LIMIT, open_src(&ctx, &id, kbps)).await.unwrap_or(Err(ErrCode::Offline)) {
        Err(e) => {
            tx.send_replace(Some(Err(e)));
        }
        Ok((o, landed)) => {
            tx.send_replace(Some(Ok(o.clone())));
            if let (Src::Remote(b), Some(landed)) = (&o.src, landed) {
                let remote = &b.remote;
                fetch_loop(&b.feed, landed, |block| remote.block(block)).await;
            }
        }
    }
}

async fn open_src(ctx: &Ctx, id: &str, kbps: u32) -> Result<(Arc<Open>, Option<watch::Sender<u64>>), ErrCode> {
    if ctx.fake.is_some() {
        let f = fake_stream::open(ctx, id).await?;
        let o = Open { kbps, gain: Some(fake_stream::GAIN), size: f.size, src: Src::Fake(f) };
        return Ok((Arc::new(o), None));
    }
    let (remote, size, opened, gain, ends) = if let Some(t) = &ctx.tidal {
        let (r, opened, gain) = crate::tidal::stream::open(t, &ctx.sessions, id, kbps).await?;
        // A FLAC is read from its start only; an MP4's index may be at its end.
        let (size, ends) = (r.size(), opened <= 320);
        (Remote::Tidal(r), size, opened, gain, ends)
    } else {
        let sid = SpotifyId::from_base62(id).map_err(|_| ErrCode::BadRequest)?;
        let began = Instant::now();
        let s = ctx.sessions.session().await?;
        let (r, opened, gain) = fetch::open_remote(&s, &ctx.sessions, sid, kbps, began).await?;
        let size = r.size();
        (Remote::Spotify(r), size, opened, gain, true)
    };
    let cache = Cache::new(size, opened);
    let last = cache.last_block();
    let mut first = vec![0, 1.min(last)];
    if ends {
        first.push(last);
    }
    first.dedup();
    let (landed_tx, landed) = watch::channel(0);
    let feed = Feed { place: Mutex::new(Place::new(cache, first.clone())), kick: Notify::new(), landed };
    let o = Open { kbps: opened, gain, size, src: Src::Remote(Blocks { remote, first, feed }) };
    Ok((Arc::new(o), Some(landed_tx)))
}

/// A remote stream's fetcher: one block at a time, from `fetch` (fetch.rs; a stub in the tests).
async fn fetch_loop<F, Fut>(feed: &Feed, landed: watch::Sender<u64>, fetch: F)
where
    F: Fn(u64) -> Fut,
    Fut: Future<Output = Result<Vec<u8>, ErrCode>>,
{
    loop {
        let next = feed.place.lock().unwrap().next(Instant::now());
        match next {
            Next::Fetch(block) => {
                let r = fetch(block).await;
                let ok = r.is_ok();
                feed.place.lock().unwrap().landed(block, r, Instant::now());
                if ok {
                    landed.send_modify(|n| *n += 1);
                }
            }
            Next::Wait(None) => feed.kick.notified().await,
            Next::Wait(Some(t)) => {
                tokio::select! {
                    _ = feed.kick.notified() => {}
                    _ = tokio::time::sleep_until(t) => {}
                }
            }
        }
    }
}

fn gain_fields(g: Option<[f32; 4]>) -> [String; 4] {
    match g {
        Some(g) => g.map(|v| v.to_string()),
        None => Default::default(),
    }
}

fn open(ctx: &Arc<Ctx>, f: Frame) {
    let Some(id) = track_id(ctx, &f) else { return bad(&ctx.stream_out, f.id) };
    if ctx.fake.is_none() {
        ctx.sessions.recheck();
    }
    // (an OPEN always gets a stream: `victim` closes one for it)
    let Some((serial, mut rx)) = stream_for(ctx, &id, true) else { return bad(&ctx.stream_out, f.id) };
    let c = ctx.clone();
    tokio::spawn(async move {
        let reply = match opened(&mut rx).await {
            Ok(o) => {
                let mut g = c.stream.inner.lock().unwrap();
                g.tick += 1;
                let (h, tick) = (g.next_handle, g.tick);
                g.next_handle = g.next_handle.wrapping_add(1).max(1);
                match g.streams.iter_mut().find(|e| e.serial == serial) {
                    Some(e) => {
                        e.handles.push(h);
                        e.used = tick;
                        let [td, tp, ad, ap] = gain_fields(o.gain);
                        let (h, size, kbps) = (h.to_string(), o.size.to_string(), o.kbps.to_string());
                        proto::ok(f.id, proto::join_fields(&[&h, &size, &kbps, &td, &tp, &ad, &ap]))
                    }
                    // Closed by a third open meanwhile.
                    None => proto::err(f.id, ErrCode::Offline.as_str(), "stream closed"),
                }
            }
            Err(e) => proto::err(f.id, e.as_str(), "cannot open"),
        };
        let _ = c.stream_out.send(reply);
    });
}

fn read(ctx: &Arc<Ctx>, f: Frame) {
    let fields = proto::fields(&f.payload);
    let parsed = match fields.as_slice() {
        [h, off, len] => h.parse::<u32>().ok().zip(off.parse::<u64>().ok()).zip(len.parse::<usize>().ok()),
        _ => None,
    };
    // 0 bytes means the end, so a READ asks for at least one.
    let Some(((handle, off), len)) = parsed.filter(|&(_, len)| len > 0) else { return bad(&ctx.stream_out, f.id) };
    let o = {
        let mut g = ctx.stream.inner.lock().unwrap();
        g.tick += 1;
        let tick = g.tick;
        g.streams.iter_mut().find(|e| e.handles.contains(&handle)).and_then(|e| {
            e.used = tick;
            e.ready.borrow().clone().and_then(Result::ok)
        })
    };
    // A handle we do not know (its stream closed under it by an OPEN): the source is lost, so koto pauses and
    // opens the track again at its place rather than skipping it.
    let Some(o) = o else {
        let _ = ctx.stream_out.send(proto::err(f.id, ErrCode::Offline.as_str(), "no such stream"));
        return;
    };
    let len = len.min(proto::MAX_FRAME);
    let c = ctx.clone();
    tokio::spawn(async move {
        let r = match &o.src {
            Src::Remote(b) => read_remote(&b.feed, off, len, read_limit()).await,
            Src::Fake(file) => fake_stream::read(&c, handle, file, off, len).await,
        };
        let _ = c.stream_out.send(match r {
            Ok(bytes) => proto::ok(f.id, bytes),
            Err(e) => proto::err(f.id, e.as_str(), "read failed"),
        });
    });
}

/// The bytes at `off` (to the end of its block), as soon as its block lands; offline past `limit`.
async fn read_remote(feed: &Feed, off: u64, len: usize, limit: Duration) -> Result<Vec<u8>, ErrCode> {
    let deadline = Instant::now() + limit;
    let mut landed = feed.landed.clone();
    let mut waiting = None;
    loop {
        landed.borrow_and_update();
        let (bytes, look) = feed.place.lock().unwrap().read(off, len);
        if let Some(bytes) = bytes {
            if look {
                feed.kick.notify_one();
            }
            return Ok(bytes);
        }
        if waiting.is_none() {
            waiting = Some(Waiting::new(feed));
        }
        match tokio::time::timeout_at(deadline, landed.changed()).await {
            Ok(Ok(())) => {}
            // The limit, or the stream closed under the READ.
            _ => return Err(ErrCode::Offline),
        }
    }
}

/// PREPARE's wait: the stream's first blocks cached.
async fn read_first(feed: &Feed, first: &[u64]) -> Result<(), ErrCode> {
    let deadline = Instant::now() + read_limit();
    let mut landed = feed.landed.clone();
    let _waiting = Waiting::new(feed);
    loop {
        landed.borrow_and_update();
        {
            let p = feed.place.lock().unwrap();
            if first.iter().all(|&x| p.cache.holds(x)) {
                return Ok(());
            }
        }
        match tokio::time::timeout_at(deadline, landed.changed()).await {
            Ok(Ok(())) => {}
            _ => return Err(ErrCode::Offline),
        }
    }
}

fn close(ctx: &Arc<Ctx>, f: Frame) {
    let fields = proto::fields(&f.payload);
    let Some(handle) = fields.first().and_then(|h| h.parse::<u32>().ok()).filter(|_| fields.len() == 1) else {
        return bad(&ctx.stream_out, f.id);
    };
    {
        let mut g = ctx.stream.inner.lock().unwrap();
        if let Some(i) = g.streams.iter().position(|e| e.handles.contains(&handle)) {
            g.streams[i].handles.retain(|&h| h != handle);
            if g.streams[i].handles.is_empty() {
                g.streams.remove(i);
            }
        }
    }
    let _ = ctx.stream_out.send(proto::ok(f.id, Vec::new()));
}

/// PREPARE from fd 3; replies on `ctx.app_out` once the stream's first blocks and last block are cached (at once
/// when it is dropped: both streams in use).
pub fn prepare(ctx: &Arc<Ctx>, f: Frame) {
    let Some(id) = track_id(ctx, &f) else { return bad(&ctx.app_out, f.id) };
    // Both streams in use (the playing track and the next): nothing to prepare now; the OPEN will open it.
    let Some((_, mut rx)) = stream_for(ctx, &id, false) else {
        let _ = ctx.app_out.send(proto::ok(f.id, Vec::new()));
        return;
    };
    let c = ctx.clone();
    tokio::spawn(async move {
        let r = match opened(&mut rx).await {
            Ok(o) => match &o.src {
                Src::Remote(b) => read_first(&b.feed, &b.first).await,
                Src::Fake(_) => Ok(()),
            },
            Err(e) => Err(e),
        };
        let _ = c.app_out.send(match r {
            Ok(()) => proto::ok(f.id, Vec::new()),
            Err(e) => proto::err(f.id, e.as_str(), "cannot prepare"),
        });
    });
}

/// QUALITY from fd 3; replies on `ctx.app_out`. Applies from the next OPEN or PREPARE.
pub fn quality(ctx: &Arc<Ctx>, f: Frame) {
    match proto::fields(&f.payload).as_slice() {
        [k @ ("320" | "160" | "96" | "1411")] if *k != "1411" || ctx.tidal.is_some() => {
            ctx.stream.inner.lock().unwrap().kbps = k.parse().unwrap();
            let _ = ctx.app_out.send(proto::ok(f.id, Vec::new()));
        }
        _ => bad(&ctx.app_out, f.id),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use cache::BLOCK;
    use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};

    const B: u64 = BLOCK as u64;

    /// Fetch what `next` names until it says wait; the blocks in order.
    fn drain(p: &mut Place) -> Vec<u64> {
        let mut got = Vec::new();
        while let Next::Fetch(b) = p.next(Instant::now()) {
            p.landed(b, Ok(vec![0; BLOCK]), Instant::now());
            got.push(b);
        }
        got
    }

    #[test]
    fn a_prepare_never_closes_a_stream_in_use() {
        // (used, has handles): the playing stream (1, read long ago, paused) and a prepared one (5).
        let both = [(1, true), (5, false)];
        assert_eq!(victim(&both, false), Some(Some(1)), "a PREPARE closes the prepared stream, not the playing one");
        assert_eq!(victim(&both, true), Some(Some(1)), "so does an OPEN");
        // Both in use (the playing track and the next, opened): a PREPARE is dropped, an OPEN closes the older.
        let busy = [(7, true), (3, true)];
        assert_eq!(victim(&busy, false), None);
        assert_eq!(victim(&busy, true), Some(Some(1)));
        // Room left: nothing closed.
        assert_eq!(victim(&[(1, true)], false), Some(None));
        assert_eq!(victim(&[], true), Some(None));
        // Two prepared: the older goes.
        assert_eq!(victim(&[(9, false), (4, false)], false), Some(Some(1)));
    }

    #[test]
    fn fetch_order_and_bursts() {
        let mut p = Place::new(Cache::new(300 * B, 320), vec![0, 1, 299]);
        // Before any READ: the first blocks and the last only.
        assert_eq!(drain(&mut p), vec![0, 1, 299]);
        // A READ at 0: the read-ahead to full (blocks 2..=30).
        assert_eq!(p.read(0, 1), (Some(vec![0]), true));
        assert_eq!(drain(&mut p), (2..=30).collect::<Vec<_>>());
        // Reading on through held blocks: nothing to fetch while the window is at least half held, and the READ
        // does not ask the fetcher to look...
        assert_eq!(p.read(15 * B, 1), (Some(vec![0]), false));
        assert!(drain(&mut p).is_empty());
        // ...then under half full a READ hit asks it to look, and a burst fills it to full again.
        assert_eq!(p.read(16 * B, 1), (Some(vec![0]), true));
        assert_eq!(drain(&mut p), (31..=46).collect::<Vec<_>>());
        // A seek: the READ's block before anything else, then the read-ahead from there.
        assert_eq!(p.read(200 * B, 1), (None, true));
        let mut p2 = Place::new(Cache::new(300 * B, 320), vec![0, 1, 299]);
        assert_eq!(p2.read(200 * B, 1).0, None);
        assert_eq!(p2.next(Instant::now()), Next::Fetch(200));
        assert_eq!(drain(&mut p).first(), Some(&200));
        assert!(p.cache.wanted(200 * B).is_empty());
    }

    #[test]
    fn failures_back_off_unless_a_read_waits() {
        let mut p = Place::new(Cache::new(300 * B, 320), vec![]);
        p.read(0, 1);
        let t0 = Instant::now();
        assert_eq!(p.next(t0), Next::Fetch(0));
        p.landed(0, Err(ErrCode::Offline), t0);
        // Nobody waiting: no timer (a paused stream stays quiet), and not before the backoff.
        assert_eq!(p.next(t0), Next::Wait(None));
        assert_eq!(p.next(t0 + Duration::from_millis(900)), Next::Wait(None));
        // A READ waiting: again a second after the failure.
        p.waiting = 1;
        assert_eq!(p.next(t0), Next::Wait(Some(t0 + RETRY)));
        assert_eq!(p.next(t0 + RETRY), Next::Fetch(0));
        p.landed(0, Err(ErrCode::Offline), t0 + RETRY);
        p.waiting = 0;
        // The backoff doubles to 60 s.
        assert_eq!(p.fails, 2);
        assert_eq!(p.next(t0 + RETRY + Duration::from_millis(1999)), Next::Wait(None));
        assert_eq!(p.next(t0 + RETRY + Duration::from_secs(2)), Next::Fetch(0));
        assert_eq!(backoff(1), RETRY);
        assert_eq!(backoff(3), Duration::from_secs(4));
        assert_eq!(backoff(7), BACKOFF_MAX);
        assert_eq!(backoff(40), BACKOFF_MAX);
        // A success ends it.
        p.landed(0, Ok(vec![0; BLOCK]), t0);
        assert_eq!((p.fails, p.failed_at), (0, None));
    }

    /// A feed with a fetcher task over a stub fetch; the count of fetches and a switch to make them fail.
    fn feed(blocks: u64) -> (Arc<Feed>, Arc<AtomicUsize>, Arc<AtomicBool>) {
        let (tx, landed) = watch::channel(0);
        let f = Arc::new(Feed { place: Mutex::new(Place::new(Cache::new(blocks * B, 320), vec![])), kick: Notify::new(), landed });
        let (n, fail) = (Arc::new(AtomicUsize::new(0)), Arc::new(AtomicBool::new(false)));
        let (f2, n2, fail2) = (f.clone(), n.clone(), fail.clone());
        tokio::spawn(async move {
            fetch_loop(&f2, tx, |_| {
                n2.fetch_add(1, Ordering::Relaxed);
                let fail = fail2.load(Ordering::Relaxed);
                async move { if fail { Err(ErrCode::Offline) } else { Ok(vec![0; BLOCK]) } }
            })
            .await
        });
        (f, n, fail)
    }

    async fn until(what: impl Fn() -> bool) {
        for _ in 0..200 {
            if what() {
                return;
            }
            tokio::time::sleep(Duration::from_millis(5)).await;
        }
    }

    #[tokio::test]
    async fn reads_from_cache_refill_the_read_ahead() {
        let (f, n, _) = feed(300);
        let limit = Duration::from_secs(2);
        read_remote(&f, 0, 1, limit).await.unwrap();
        until(|| n.load(Ordering::Relaxed) == 31).await;
        assert_eq!(n.load(Ordering::Relaxed), 31, "the first burst: blocks 0..=30");
        // Read on through the cache: no fetch while at least half is held.
        for k in 1..=15 {
            assert!(f.place.lock().unwrap().cache.holds(k));
            read_remote(&f, k * B, 1, limit).await.unwrap();
        }
        tokio::time::sleep(Duration::from_millis(50)).await;
        assert_eq!(n.load(Ordering::Relaxed), 31);
        // Past the half mark, a READ served from the cache wakes the fetcher: refilled to full, no miss.
        assert!(f.place.lock().unwrap().cache.holds(16));
        read_remote(&f, 16 * B, 1, limit).await.unwrap();
        until(|| n.load(Ordering::Relaxed) == 47).await;
        assert_eq!(n.load(Ordering::Relaxed), 47, "refilled: blocks 31..=46");
        assert!(f.place.lock().unwrap().cache.wanted(16 * B).is_empty());
    }

    #[tokio::test]
    async fn failed_fetches_retry_only_while_a_read_waits() {
        let (f, n, fail) = feed(300);
        fail.store(true, Ordering::Relaxed);
        // A READ that cannot be served: tried at once and a second later, then offline at its limit.
        let t = Instant::now();
        assert_eq!(read_remote(&f, 0, 1, Duration::from_millis(1500)).await, Err(ErrCode::Offline));
        assert!(t.elapsed() >= Duration::from_millis(1500));
        assert_eq!(n.load(Ordering::Relaxed), 2);
        // Nobody waiting: no more tries (the backoff waits for a READ to look again).
        tokio::time::sleep(Duration::from_millis(1500)).await;
        assert_eq!(n.load(Ordering::Relaxed), 2);
        // The network back: the next READ is served.
        fail.store(false, Ordering::Relaxed);
        assert_eq!(read_remote(&f, 0, 1, Duration::from_secs(2)).await, Ok(vec![0]));
    }
}
