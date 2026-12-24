//! The real CDN reads: open a track (relinking, file, audio key, CDN URL, size, header) and fetch decrypted blocks.
//! Called from the stream tasks in stream.rs (tokio, the runtime's one thread).
use std::{future::Future, sync::Mutex, time::Duration};

use aes::cipher::{KeyIvInit, StreamCipher, StreamCipherSeek};
use futures_util::StreamExt;
use http::header;
use http_body_util::BodyExt;
use librespot_core::{
    audio_key::{AudioKey, AudioKeyError}, cdn_url::CdnUrl, error::ErrorKind, session::Session, Error, FileId, SpotifyId, SpotifyUri,
};
use librespot_metadata::audio::AudioItem;
use tokio::time::Instant;

use crate::spot::{
    proto::ErrCode,
    session::Sessions,
    cache::{self, BLOCK, HEADER_END},
};

type Aes128Ctr = ctr::Ctr128BE<aes::Aes128>;
const AUDIO_AESIV: [u8; 16] = [
    0x72, 0xe0, 0x67, 0xfb, 0xdd, 0xcb, 0xcf, 0x77, 0xeb, 0xe8, 0xbc, 0x64, 0x3f, 0x63, 0x0d, 0x93,
];
/// One range request's limit (the R1 measured 731 ms at worst).
const RANGE_LIMIT: Duration = Duration::from_secs(10);

/// Waits before a key is asked for again after Spotify's code 2, its rate limit (librespot PR 1844).
const KEY_WAITS: [Duration; 2] = [Duration::from_secs(2), Duration::from_secs(4)];
/// No wait ends later than this after the open began: koto gives an open 10 s, and the key's answer (1.5 s at most),
/// the CDN's address and the file's header are still to come.
const KEY_WAITS_END: Duration = Duration::from_millis(7500);

/// An opened file on the CDN.
pub struct Remote {
    /// The session it was opened with, for its HTTP client only (the CDN needs no sign-in).
    http: Session,
    /// For resolving the URLs again: the live session, which a reconnect replaces.
    sessions: Sessions,
    file: FileId,
    cdn: Mutex<Cdn>,
    key: AudioKey,
    /// The encrypted file's size, header included.
    size: u64,
}

impl Remote {
    /// The bytes after the header.
    pub fn size(&self) -> u64 {
        self.size.saturating_sub(HEADER_END)
    }
}

/// The CDN URLs and the one that answered last.
struct Cdn {
    urls: CdnUrl,
    good: usize,
}

/// Metadata failures: the track does not exist or is not available; too many requests; anything else is the network.
fn meta_err(e: &Error) -> ErrCode {
    match e.kind {
        ErrorKind::Unavailable | ErrorKind::NotFound | ErrorKind::InvalidArgument => ErrCode::Unplayable,
        ErrorKind::ResourceExhausted => ErrCode::RateLimited,
        _ => ErrCode::Offline,
    }
}

/// The track itself, or (relinking) the first alternative with files; None: unplayable.
async fn playable(s: &Session, id: SpotifyId) -> Result<Option<AudioItem>, ErrCode> {
    let item = AudioItem::get_file(s, SpotifyUri::Track { id }).await.map_err(|e| meta_err(&e))?;
    if item.availability.is_err() {
        return Ok(None);
    }
    if !item.files.is_empty() {
        return Ok(Some(item));
    }
    let mut unknown = None;
    for alt in item.alternatives.map(|a| a.0).unwrap_or_default() {
        match AudioItem::get_file(s, alt).await {
            Ok(x) if x.availability.is_ok() && !x.files.is_empty() => return Ok(Some(x)),
            Ok(_) => {}
            Err(e) => unknown = Some(meta_err(&e)).filter(|c| *c != ErrCode::Unplayable).or(unknown),
        }
    }
    // An alternative we could not ask about may be the one that plays.
    unknown.map_or(Ok(None), Err)
}

async fn resolve(s: &Session, file: FileId) -> Result<CdnUrl, ErrCode> {
    CdnUrl::new(file).resolve_audio(s).await.map_err(|e| {
        // The kind only: never a URL (they carry a token).
        log::warn!("cdn resolve failed: {:?}", e.kind);
        if e.kind == ErrorKind::ResourceExhausted { ErrCode::RateLimited } else { ErrCode::Offline }
    })
}

/// A URL's host, for logs (the query carries a token).
fn host(url: &str) -> String {
    url.parse::<http::Uri>().ok().and_then(|u| u.host().map(str::to_string)).unwrap_or_default()
}

/// Encrypted bytes `[off, off + len)` and the file's total size (Content-Range); None on any failure (logged).
async fn range(s: &Session, url: String, off: u64, len: usize) -> Option<(Vec<u8>, Option<u64>)> {
    let fail = |what: &str| log::warn!("range {off}+{len} from {}: {what}", host(&url));
    let fut = async {
        let Ok(mut resp) = s.spclient().stream_from_cdn(url.as_str(), off as usize, len) else {
            return Err("bad request");
        };
        let r = match resp.next().await {
            Some(Ok(r)) => r,
            Some(Err(e)) if e.is_connect() => return Err("cannot connect"),
            _ => return Err("request failed"),
        };
        if !r.status().is_success() {
            return Err(r.status().canonical_reason().unwrap_or("HTTP error"));
        }
        let total = r
            .headers()
            .get(header::CONTENT_RANGE)
            .and_then(|v| v.to_str().ok())
            .and_then(|v| v.rsplit('/').next())
            .and_then(|v| v.parse().ok());
        let body = r.into_body().collect().await.map_err(|_| "body failed")?.to_bytes().to_vec();
        Ok((body, total))
    };
    match tokio::time::timeout(RANGE_LIMIT, fut).await {
        Ok(Ok(x)) => Some(x),
        Ok(Err(what)) => {
            fail(what);
            None
        }
        Err(_) => {
            fail("timed out");
            None
        }
    }
}

/// Tries `urls` in turn from `start`, wrapping: the first that answers, and its index.
async fn first_ok<T, F, Fut>(urls: &[String], start: usize, f: F) -> Option<(usize, T)>
where
    F: Fn(String) -> Fut,
    Fut: Future<Output = Option<T>>,
{
    for k in 0..urls.len() {
        let i = (start + k) % urls.len();
        if let Some(x) = f(urls[i].clone()).await {
            return Some((i, x));
        }
    }
    None
}

impl Remote {
    /// The URLs not expired, and the one to try first.
    fn urls(&self) -> (Vec<String>, usize) {
        let c = self.cdn.lock().unwrap();
        let urls: Vec<String> = c.urls.try_get_urls().map(|u| u.iter().map(|s| s.to_string()).collect()).unwrap_or_default();
        (urls, c.good)
    }

    /// A range from the URL that answered last, else the others; when none answers (or all expired), the URLs
    /// are resolved again once, through the live session.
    async fn range(&self, off: u64, len: usize) -> Result<(Vec<u8>, Option<u64>), ErrCode> {
        for again in [false, true] {
            if again {
                let s = self.sessions.session().await?;
                let fresh = resolve(&s, self.file).await?;
                *self.cdn.lock().unwrap() = Cdn { urls: fresh, good: 0 };
            }
            let (urls, start) = self.urls();
            if let Some((i, x)) = first_ok(&urls, start, |u| range(&self.http, u, off, len)).await {
                self.cdn.lock().unwrap().good = i;
                return Ok(x);
            }
        }
        Err(ErrCode::Offline)
    }

    fn decrypt(&self, off: u64, buf: &mut [u8]) {
        let mut c = Aes128Ctr::new(&self.key.0.into(), &AUDIO_AESIV.into());
        c.seek(off);
        c.apply_keystream(buf);
    }
}

/// Opens track `id` at the bitrate asked (or the nearest the track has): the file opened, its bitrate and
/// the header's gain.
pub async fn open_remote(
    s: &Session,
    sessions: &Sessions,
    id: SpotifyId,
    kbps: u32,
    began: Instant,
) -> Result<(Remote, u32, Option<[f32; 4]>), ErrCode> {
    let item = playable(s, id).await?.ok_or(ErrCode::Unplayable)?;
    let files: Vec<_> = item.files.iter().map(|(f, id)| (*f, *id)).collect();
    let (format, file) = cache::pick_format(&files, kbps).ok_or(ErrCode::Unplayable)?;
    let opened = cache::ogg_kbps(format).unwrap_or(kbps);
    // The key for the track the file belongs to (an alternative's own id); then the id listed, as
    // librespot's player asks.
    let own = SpotifyId::try_from(&item.track_id).unwrap_or(id);
    let ids = if own == id { vec![id] } else { vec![own, id] };
    let key = audio_key(&ids, &KEY_WAITS, began + KEY_WAITS_END, |id| async move { s.audio_key().request(id, file).await }).await?;
    let cdn = resolve(s, file).await?;
    let cdn = Mutex::new(Cdn { urls: cdn, good: 0 });
    let mut r = Remote { http: s.clone(), sessions: sessions.clone(), file, cdn, key, size: 0 };
    let (mut head, total) = r.range(0, HEADER_END as usize).await?;
    r.size = total.ok_or(ErrCode::Offline)?;
    if (head.len() as u64) < HEADER_END || r.size <= HEADER_END {
        return Err(ErrCode::Offline);
    }
    r.decrypt(0, &mut head);
    Ok((r, opened, cache::gain(&head)))
}

/// The key from the first of `ids` that `ask` has one for. Spotify's code 1 is the account's for good (Blocked) and code 2
/// passes, so it is waited out, but never past `by` (else RateLimited). No answer is the network's, not the account's: asked once more, then
/// Offline.
async fn audio_key<F, R>(ids: &[SpotifyId], waits: &[Duration], by: Instant, ask: F) -> Result<AudioKey, ErrCode>
where
    F: Fn(SpotifyId) -> R,
    R: Future<Output = Result<AudioKey, Error>>,
{
    let mut waits = waits.iter();
    let mut unanswered = false;
    let mut i = 0;
    loop {
        let e = match ask(ids[i]).await {
            Ok(k) => return Ok(k),
            Err(e) => e,
        };
        log::warn!("audio key refused: {e}");
        match e.error.downcast_ref::<AudioKeyError>() {
            Some(AudioKeyError::AesKey(2)) => match waits.next().filter(|w| Instant::now() + **w <= by) {
                Some(w) => tokio::time::sleep(*w).await,
                None => return Err(ErrCode::RateLimited),
            },
            Some(AudioKeyError::AesKey(_)) if i + 1 < ids.len() => i += 1,
            Some(AudioKeyError::AesKey(1)) => return Err(ErrCode::Blocked),
            Some(AudioKeyError::AesKey(_)) => return Err(ErrCode::Refused),
            _ if unanswered => return Err(ErrCode::Offline),
            _ => unanswered = true,
        }
    }
}

/// Block `block` of the bytes after the header, decrypted.
pub async fn fetch_block(r: &Remote, block: u64) -> Result<Vec<u8>, ErrCode> {
    let off = HEADER_END + block * BLOCK as u64;
    if off >= r.size {
        return Ok(Vec::new());
    }
    let len = (r.size - off).min(BLOCK as u64) as usize;
    let (mut b, _) = r.range(off, len).await?;
    if b.len() != len {
        log::warn!("block {block}: {} bytes of {len}", b.len());
        return Err(ErrCode::Offline);
    }
    r.decrypt(off, &mut b);
    Ok(b)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    #[tokio::test]
    async fn urls_fall_over_and_wrap() {
        let urls: Vec<String> = ["a", "b", "c"].iter().map(|s| s.to_string()).collect();
        let tried = Mutex::new(Vec::new());
        let only = |good: &'static str| {
            let tried = &tried;
            move |u: String| {
                tried.lock().unwrap().push(u.clone());
                async move { (u == good).then_some(u) }
            }
        };
        // The one that answered last is tried first; on failure the next, wrapping.
        assert_eq!(first_ok(&urls, 1, only("a")).await, Some((0, "a".to_string())));
        assert_eq!(*tried.lock().unwrap(), ["b", "c", "a"]);
        tried.lock().unwrap().clear();
        assert_eq!(first_ok(&urls, 2, only("c")).await, Some((2, "c".to_string())));
        assert_eq!(*tried.lock().unwrap(), ["c"]);
        // None answers: each tried once, then None (the caller resolves again).
        let n = AtomicUsize::new(0);
        let none = |_u: String| {
            n.fetch_add(1, Ordering::Relaxed);
            async { None::<()> }
        };
        assert_eq!(first_ok(&urls, 0, none).await, None);
        assert_eq!(n.load(Ordering::Relaxed), 3);
        assert_eq!(first_ok(&[], 0, |_u: String| async { Some(()) }).await, None);
    }

    /// What audio_key makes of these answers in turn, and the ids it asked for.
    async fn keyed(ids: &[u128], answers: Vec<Result<AudioKey, AudioKeyError>>) -> (Result<AudioKey, ErrCode>, Vec<u128>) {
        keyed_by(ids, Duration::from_secs(60), answers).await
    }

    /// The same, with no wait to end later than `by` from now.
    async fn keyed_by(ids: &[u128], by: Duration, answers: Vec<Result<AudioKey, AudioKeyError>>) -> (Result<AudioKey, ErrCode>, Vec<u128>) {
        let ids: Vec<SpotifyId> = ids.iter().map(|id| SpotifyId { id: *id }).collect();
        let answers = Mutex::new(answers.into_iter());
        let asked = Mutex::new(Vec::new());
        let r = audio_key(&ids, &[Duration::from_millis(20); 2], Instant::now() + by, |id| {
            asked.lock().unwrap().push(id.id);
            let a = answers.lock().unwrap().next().expect("asked too often");
            async move { a.map_err(Error::from) }
        })
        .await;
        (r, asked.into_inner().unwrap())
    }

    #[tokio::test]
    async fn audio_key_codes() {
        use AudioKeyError::{AesKey, Timeout};
        let key = AudioKey([7; 16]);
        // 1: the account's, at once, after the other id.
        assert_eq!(keyed(&[1], vec![Err(AesKey(1))]).await, (Err(ErrCode::Blocked), vec![1]));
        assert_eq!(keyed(&[1, 2], vec![Err(AesKey(1)), Err(AesKey(1))]).await, (Err(ErrCode::Blocked), vec![1, 2]));
        assert_eq!(keyed(&[1, 2], vec![Err(AesKey(1)), Ok(key)]).await, (Ok(key), vec![1, 2]));
        // 2: the rate limit, waited out.
        let t = std::time::Instant::now();
        assert_eq!(keyed(&[1], vec![Err(AesKey(2)), Err(AesKey(2)), Ok(key)]).await, (Ok(key), vec![1, 1, 1]));
        assert!(t.elapsed() >= Duration::from_millis(40));
        let busy = vec![Err(AesKey(2)), Err(AesKey(2)), Err(AesKey(2))];
        assert_eq!(keyed(&[1], busy).await, (Err(ErrCode::RateLimited), vec![1, 1, 1]));
        // A wait that would end too late is not begun.
        assert_eq!(keyed_by(&[1], Duration::from_millis(5), vec![Err(AesKey(2))]).await, (Err(ErrCode::RateLimited), vec![1]));
        // No answer: the network's.
        assert_eq!(keyed(&[1], vec![Err(Timeout), Ok(key)]).await, (Ok(key), vec![1, 1]));
        assert_eq!(keyed(&[1], vec![Err(Timeout), Err(Timeout)]).await, (Err(ErrCode::Offline), vec![1, 1]));
        // Any other code.
        assert_eq!(keyed(&[1], vec![Err(AesKey(5))]).await, (Err(ErrCode::Refused), vec![1]));
    }

    #[test]
    fn metadata_errors() {
        assert_eq!(meta_err(&Error::resource_exhausted("429")), ErrCode::RateLimited);
        assert_eq!(meta_err(&Error::not_found("404")), ErrCode::Unplayable);
        assert_eq!(meta_err(&Error::deadline_exceeded("slow")), ErrCode::Offline);
    }

    #[test]
    fn host_hides_the_token() {
        let u = "https://audio4-fa.scdn.co/audio/abc?1700000000___token__=exp=1~hmac=deadbeef";
        assert_eq!(host(u), "audio4-fa.scdn.co");
        assert_eq!(host("not a url"), "");
    }
}
