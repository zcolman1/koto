//! `get <url> <path> [<max-bytes> [<deadline-s> [<stall-s>]]]`: a download to `<path>.part`, resumed when the part
//! exists, renamed to `<path>` when complete. The limits (0: none, or the default stall): the file's largest size
//! (`too-big` as soon as the length given or the bytes that came pass it), the whole job's time (`deadline`) and the
//! time without data (`stalled`). Over the size or the time the part is removed; a stalled one stays, to be resumed.
use super::{content_length, out, Done, Error, Net};
use crate::card::Flusher;
use bytes::Bytes;
use hyper::body::Incoming;
use hyper::Response;
use serde::Serialize;
use std::ffi::OsString;
use std::io::Write;
use std::os::unix::fs::FileExt;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

/// The time between progress lines, at least.
const PROGRESS_EVERY: Duration = Duration::from_millis(500);

/// The bytes gathered before each write.
const BUF: usize = 64 << 10;

/// The end of a part (half of one shorter than twice this) asked for again when it is resumed, and compared: a podcast's
/// server can give another file each time (its ads), whose rest must not go on from this one's start.
const OVERLAP: u64 = 4096;

/// The part, its dirty pages bounded.
struct Part {
    file: std::fs::File,
    card: Flusher,
    /// Why a sync failed. What was written may not be on the card, so nothing more is written, and the part goes.
    failed: Option<String>,
}

impl Write for Part {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        if let Some(e) = &self.failed {
            return Err(std::io::Error::other(e.clone()));
        }
        let n = self.file.write(b)?;
        // Not answered here: these bytes are written, and an error would make the BufWriter write them again.
        self.failed = self.card.wrote(&self.file, n).err().map(|e| e.to_string());
        Ok(n)
    }

    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

#[derive(Serialize)]
struct Have {
    have: u64,
    /// 0 unknown.
    total: u64,
}

#[derive(Serialize)]
struct Progress {
    progress: Have,
}

/// A download's bounds.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Limits {
    /// The file's largest size in bytes (the part's included); 0 none.
    pub max: u64,
    /// The whole job's time; None none.
    pub deadline: Option<Duration>,
}

impl Limits {
    /// From the command line's optional numbers: `[<max-bytes> [<deadline-s> [<stall-s>]]]`; also answers the stall
    /// time given (None: the default).
    pub fn parse(args: &[String]) -> Result<(Limits, Option<Duration>), Error> {
        let mut n = [0u64; 3];
        if args.len() > n.len() {
            return Err(Error::Usage("get <url> <path> [<max-bytes> [<deadline-s> [<stall-s>]]]".into()));
        }
        for (i, a) in args.iter().enumerate() {
            n[i] = a.parse().map_err(|_| Error::Usage(format!("get: {a}: not a number")))?;
        }
        let secs = |s: u64| (s > 0).then(|| Duration::from_secs(s));
        Ok((Limits { max: n[0], deadline: secs(n[1]) }, secs(n[2])))
    }
}

pub async fn run(net: &Net, url: &str, path: &Path, lim: Limits, w: &mut dyn Write) -> Result<Done, Error> {
    fetch(net, url, path, lim, OVERLAP, &|_| Ok(()), w).await
}

/// What the whole part must pass before it gets its name.
type Check<'a> = &'a dyn Fn(&Path) -> Result<(), Error>;

/// As `run`, with `check` asked about the whole part before it gets its name: its error ends the job, the part removed.
/// A part is resumed as it is: `check` tells one of another file.
pub async fn run_checked(net: &Net, url: &str, path: &Path, lim: Limits, check: Check<'_>, w: &mut dyn Write) -> Result<Done, Error> {
    fetch(net, url, path, lim, 0, check, w).await
}

async fn fetch(net: &Net, url: &str, path: &Path, lim: Limits, overlap: u64, check: Check<'_>, w: &mut dyn Write) -> Result<Done, Error> {
    super::check_url(url)?;
    let mut part = OsString::from(path);
    part.push(".part");
    let part = PathBuf::from(part);
    let job = download(net, url, path, &part, lim.max, overlap, check, w);
    let r = match lim.deadline {
        Some(d) => tokio::time::timeout(d, job).await.unwrap_or(Err(Error::Deadline(d.as_secs()))),
        None => job.await,
    };
    // Over the size or the time, what came is not worth resuming (an endless or trickling answer).
    if matches!(r, Err(Error::TooBig(_) | Error::Deadline(_))) {
        let _ = std::fs::remove_file(&part);
    }
    r
}

#[allow(clippy::too_many_arguments)]
async fn download(net: &Net, url: &str, path: &Path, part: &Path, max: u64, overlap: u64, check: Check<'_>, w: &mut dyn Write) -> Result<Done, Error> {
    let over = |n: u64| max > 0 && n > max;
    let have = std::fs::metadata(part).map(|m| m.len()).unwrap_or(0);
    if over(have) {
        return Err(Error::TooBig(max));
    }

    // A part is resumed only when the server sends the rest from its end (or from `back` before it, the same bytes);
    // otherwise it is written again.
    let back = overlap.min(have / 2);
    let mut first = None;
    let (mut resp, mut have, total) = match have {
        0 => whole(net.get(url, None).await?)?,
        _ => match net.get(url, Some(have - back)).await {
            Ok(mut r) if r.status() == 206 => match content_range(&r) {
                // (a shorter file than the part is another one)
                    Some((from, total)) if from == have - back && (total == 0 || total >= have) => {
                    first = goes_on(net, &mut r, part, from, back as usize).await?;
                    match first {
                        Some(_) => (r, have, total),
                        None => whole(net.get(url, None).await?)?,
                    }
                }
                _ => whole(net.get(url, None).await?)?,
            },
            Ok(r) => whole(r)?,
            Err(Error::Http(416)) => whole(net.get(url, None).await?)?,
            Err(e) => return Err(e),
        },
    };
    if over(total) {
        return Err(Error::TooBig(max));
    }
    let file = std::fs::OpenOptions::new()
        .create(true)
        .write(true)
        .append(have > 0)
        .truncate(have == 0)
        .open(part)
        .map_err(|e| Error::Io(format!("{}: {e}", part.display())))?;
    let mut file = std::io::BufWriter::with_capacity(BUF, Part { card: Flusher::new(have), file, failed: None });
    let mut shown: Option<Instant> = None;
    // The part keeps what arrived when the download fails, to be resumed.
    let r: Result<(), Error> = async {
        loop {
            if shown.is_none_or(|t| t.elapsed() >= PROGRESS_EVERY) {
                out::line(w, &Progress { progress: Have { have, total } })?;
                shown = Some(Instant::now());
            }
            let data = match first.take() {
                Some(data) => data,
                None => match net.data(resp.body_mut()).await? {
                    Some(data) => data,
                    None => break,
                },
            };
            // Never more than the limit on the card: a body without a length can be endless.
            if over(have + data.len() as u64) {
                return Err(Error::TooBig(max));
            }
            file.write_all(&data)?;
            have += data.len() as u64;
        }
        Ok(())
    }
    .await;
    // What arrived is written out before any error is answered; the download's own error comes first.
    let flushed = file.flush();
    let Part { file, failed, .. } = file.into_parts().0;
    if let Some(e) = failed {
        let _ = std::fs::remove_file(part);
        return Err(Error::Io(e));
    }
    r?;
    flushed?;
    // A body shorter than its length is never renamed into place: the part stays, to be resumed. A body without a
    // length (neither Content-Length nor chunked: it ends when the server closes) cannot be told from one cut
    // short, so it counts as complete; the app can compare its size with the feed's enclosure length.
    if total > 0 && have != total {
        return Err(Error::Network(format!("{have} of {total} bytes")));
    }
    file.sync_all()?;
    if let Err(e) = check(part) {
        let _ = std::fs::remove_file(part);
        return Err(e);
    }
    std::fs::rename(part, path).map_err(|e| Error::Io(format!("{}: {e}", path.display())))?;
    Ok(Done::Size(have))
}

/// Reads a resumed answer's first `back` bytes and compares them with the part's from `from` to its end: what came past
/// them (maybe nothing), or None when they differ.
async fn goes_on(net: &Net, r: &mut Response<Incoming>, part: &Path, from: u64, back: usize) -> Result<Option<Bytes>, Error> {
    let mut end = vec![0; back];
    std::fs::File::open(part)?.read_exact_at(&mut end, from)?;
    let mut at = 0;
    while at < back {
        let Some(mut data) = net.data(r.body_mut()).await? else {
            return Err(Error::Network("the answer ended early".into()));
        };
        let n = data.len().min(back - at);
        if data[..n] != end[at..at + n] {
            return Ok(None);
        }
        at += n;
        if at == back {
            return Ok(Some(data.split_off(n)));
        }
    }
    Ok(Some(Bytes::new()))
}

/// A response to a request for the whole file: nothing yet, and the file's length when given. A 206 (a server
/// sending a part unasked) is taken only from byte 0 with the file's length, so a short one is never complete.
fn whole(r: Response<Incoming>) -> Result<(Response<Incoming>, u64, u64), Error> {
    if r.status() != 206 {
        let total = content_length(&r).unwrap_or(0);
        return Ok((r, 0, total));
    }
    match content_range(&r) {
        Some((0, total)) if total > 0 => Ok((r, 0, total)),
        _ => Err(Error::Network("a part of the file, unasked".into())),
    }
}

/// A 206's Content-Range (`bytes <from>-<to>/<total>`): its first byte and the file's length (0 unknown).
fn content_range(r: &Response<Incoming>) -> Option<(u64, u64)> {
    let v = r.headers().get("content-range")?.to_str().ok()?;
    let (range, total) = v.strip_prefix("bytes ")?.split_once('/')?;
    let from = range.split_once('-')?.0.trim().parse().ok()?;
    Some((from, total.trim().parse().unwrap_or(0)))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::testing::{full, serve, stalling};
    use crate::net::{Done, Error, Net, MAX_REDIRECTS};
    use hyper::Response;
    use std::path::PathBuf;
    use std::sync::{Arc, Mutex};
    use std::time::Duration;

    fn tmpdir() -> PathBuf {
        static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let d = std::env::temp_dir().join(format!("r1net-get-{}-{n}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    /// A server that answers every request with `answer` as written, then closes the connection.
    async fn raw(answer: Vec<u8>) -> String {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let base = format!("http://{}", l.local_addr().unwrap());
        tokio::spawn(async move {
            while let Ok((mut s, _)) = l.accept().await {
                let mut req = [0u8; 4096];
                let _ = s.read(&mut req).await;
                let _ = s.write_all(&answer).await;
            }
        });
        base
    }

    fn answer(head: &str, body: &[u8]) -> Vec<u8> {
        [format!("HTTP/1.1 {head}\r\n\r\n").as_bytes(), body].concat()
    }

    fn content() -> Vec<u8> {
        (0..1000u32).map(|i| (i % 251) as u8).collect()
    }

    /// The progress lines' (have, total).
    fn progress(out: &[u8]) -> Vec<(u64, u64)> {
        let out = std::str::from_utf8(out).unwrap();
        out.lines()
            .map(|l| {
                let v: serde_json::Value = serde_json::from_str(l).unwrap();
                (v["progress"]["have"].as_u64().unwrap(), v["progress"]["total"].as_u64().unwrap())
            })
            .collect()
    }

    /// After a failed sync nothing more is written: the bytes before it are never written twice.
    #[test]
    fn part_stops_at_a_failed_sync() {
        let null = std::fs::OpenOptions::new().write(true).open("/dev/null").unwrap(); // fdatasync: EINVAL
        let mut w = std::io::BufWriter::with_capacity(BUF, Part { file: null, card: Flusher::new(0), failed: None });
        let mut ok = 0;
        while w.write_all(&[7; 4096]).is_ok() && ok < 64 << 20 {
            ok += 4096;
        }
        assert!((2 << 20..3 << 20).contains(&ok), "{ok}");
        assert!(w.flush().is_err());
        assert!(w.into_parts().0.failed.is_some());
    }

    #[tokio::test]
    async fn get_resumes_with_range() {
        let ranges = Arc::new(Mutex::new(Vec::new()));
        let seen = ranges.clone();
        let base = serve(move |r| {
            let range = r.headers().get("range").map(|v| v.to_str().unwrap().to_string());
            seen.lock().unwrap().push(range.clone());
            async move {
                let body = content();
                let from: usize = range.unwrap().strip_prefix("bytes=").unwrap().trim_end_matches('-').parse().unwrap();
                Response::builder()
                    .status(206)
                    .header("content-range", format!("bytes {from}-999/1000"))
                    .body(full(body[from..].to_vec()))
                    .unwrap()
            }
        })
        .await;
        let dir = tmpdir();
        let path = dir.join("ep.mp3");
        std::fs::write(dir.join("ep.mp3.part"), &content()[..400]).unwrap();
        let mut out = Vec::new();
        assert_eq!(run(&Net::new(), &format!("{base}/ep.mp3"), &path, Limits::default(), &mut out).await, Ok(Done::Size(1000)));
        assert_eq!(std::fs::read(&path).unwrap(), content());
        assert!(!dir.join("ep.mp3.part").exists());
        assert_eq!(*ranges.lock().unwrap(), [Some("bytes=200-".to_string())]);
        let p = progress(&out);
        assert!(!p.is_empty() && p.iter().all(|&(have, total)| have >= 400 && total == 1000), "{p:?}");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    // An episode whose ads are put in for each download, or that was replaced: its rest never goes on from another's start.
    #[tokio::test]
    async fn get_starts_again_when_the_file_changed() {
        let new: Vec<u8> = content().iter().map(|b| b ^ 0x55).chain([1; 200]).collect();
        let sent = new.clone();
        let base = serve(move |r| {
            let from = r.headers().get("range").map(|v| v.to_str().unwrap()[6..].trim_end_matches('-').parse::<usize>().unwrap());
            let new = sent.clone();
            async move {
                let Some(from) = from else { return Response::new(full(new)) };
                let range = format!("bytes {from}-1199/1200");
                Response::builder().status(206).header("content-range", range).body(full(new[from..].to_vec())).unwrap()
            }
        })
        .await;
        let dir = tmpdir();
        let path = dir.join("ep.mp3");
        std::fs::write(dir.join("ep.mp3.part"), &content()[..400]).unwrap();
        let r = run(&Net::new(), &format!("{base}/ep.mp3"), &path, Limits::default(), &mut Vec::new()).await;
        assert_eq!(r, Ok(Done::Size(1200)));
        assert!(std::fs::read(&path).unwrap() == new, "spliced");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    /// A shorter file whose bytes match the part's as far as they go: the part is not kept, or it would fail each time.
    #[tokio::test]
    async fn get_starts_again_when_the_file_is_shorter() {
        let base = serve(|r| {
            let from = r.headers().get("range").map(|v| v.to_str().unwrap()[6..].trim_end_matches('-').parse::<usize>().unwrap());
            async move {
                let new = content()[..390].to_vec();
                let Some(from) = from else { return Response::new(full(new)) };
                let range = format!("bytes {from}-389/390");
                Response::builder().status(206).header("content-range", range).body(full(new[from..].to_vec())).unwrap()
            }
        })
        .await;
        let dir = tmpdir();
        let path = dir.join("ep.mp3");
        std::fs::write(dir.join("ep.mp3.part"), &content()[..400]).unwrap();
        let r = run(&Net::new(), &format!("{base}/ep.mp3"), &path, Limits::default(), &mut Vec::new()).await;
        assert_eq!(r, Ok(Done::Size(390)));
        assert!(std::fs::read(&path).unwrap() == content()[..390]);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn get_restarts_without_range() {
        // The server ignores the range and sends the whole file: the part is written again.
        let base = serve(|_| async { Response::new(full(content())) }).await;
        let dir = tmpdir();
        let path = dir.join("ep.mp3");
        std::fs::write(dir.join("ep.mp3.part"), vec![b'x'; 400]).unwrap();
        let mut out = Vec::new();
        assert_eq!(run(&Net::new(), &format!("{base}/ep.mp3"), &path, Limits::default(), &mut out).await, Ok(Done::Size(1000)));
        assert_eq!(std::fs::read(&path).unwrap(), content());
        assert!(!dir.join("ep.mp3.part").exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn get_short_body_is_never_complete() {
        let dir = tmpdir();
        let path = dir.join("ep.mp3");
        let part = dir.join("ep.mp3.part");
        let half = &content()[..500];
        // Cut short of its Content-Length: the part keeps what came, to be resumed.
        let base = raw(answer("200 OK\r\nContent-Length: 1000", half)).await;
        let r = run(&Net::new(), &format!("{base}/ep.mp3"), &path, Limits::default(), &mut Vec::new()).await;
        assert!(matches!(r, Err(Error::Network(_))), "{r:?}");
        assert_eq!(std::fs::read(&part).unwrap(), half);
        assert!(!path.exists());
        // A 206 unasked, from byte 0 and whole as sent, is still only half the file.
        std::fs::remove_file(&part).unwrap();
        let base =
            raw(answer("206 Partial Content\r\nContent-Range: bytes 0-499/1000\r\nContent-Length: 500", half)).await;
        let r = run(&Net::new(), &format!("{base}/ep.mp3"), &path, Limits::default(), &mut Vec::new()).await;
        assert_eq!(r, Err(Error::Network("500 of 1000 bytes".into())));
        assert_eq!(std::fs::read(&part).unwrap(), half);
        assert!(!path.exists());
        // A 206 unasked from elsewhere in the file is refused before anything is written.
        std::fs::remove_file(&part).unwrap();
        let base =
            raw(answer("206 Partial Content\r\nContent-Range: bytes 500-999/1000\r\nContent-Length: 500", half)).await;
        let r = run(&Net::new(), &format!("{base}/ep.mp3"), &path, Limits::default(), &mut Vec::new()).await;
        assert!(matches!(r, Err(Error::Network(_))), "{r:?}");
        assert!(!part.exists() && !path.exists());
        // The known limit: a body without a length ends when the server closes, so it counts as complete.
        let base = raw(answer("200 OK\r\nConnection: close", half)).await;
        let r = run(&Net::new(), &format!("{base}/ep.mp3"), &path, Limits::default(), &mut Vec::new()).await;
        assert_eq!(r, Ok(Done::Size(500)));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn get_stall_fails() {
        let base = serve(|_| async {
            Response::builder().header("content-length", "1000").body(stalling(content()[..100].to_vec())).unwrap()
        })
        .await;
        let dir = tmpdir();
        let path = dir.join("ep.mp3");
        let mut net = Net::new();
        net.stall = Duration::from_millis(300);
        let r = run(&net, &format!("{base}/ep.mp3"), &path, Limits::default(), &mut Vec::new()).await;
        assert_eq!(r, Err(Error::Stalled));
        assert_eq!(r.unwrap_err().code(), "stalled");
        // The part stays, to be resumed.
        assert_eq!(std::fs::read(dir.join("ep.mp3.part")).unwrap(), &content()[..100]);
        assert!(!path.exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn get_refuses_file_scheme() {
        let dir = tmpdir();
        let path = dir.join("passwd");
        let r = run(&Net::new(), "file:///etc/passwd", &path, Limits::default(), &mut Vec::new()).await;
        assert!(matches!(r, Err(Error::Scheme(_))), "{r:?}");
        assert_eq!(r.unwrap_err().code(), "scheme");
        assert!(!path.exists() && !dir.join("passwd.part").exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn get_follows_max_redirects_not_one_more() {
        // /r/<n> redirects to /r/<n-1> (a relative address); /r/0 is the file.
        let base = serve(|r| async move {
            let n: u32 = r.uri().path().strip_prefix("/r/").unwrap().parse().unwrap();
            match n {
                0 => Response::new(full("ok")),
                _ => Response::builder().status(302).header("location", format!("{}", n - 1)).body(full("")).unwrap(),
            }
        })
        .await;
        let dir = tmpdir();
        let path = dir.join("f");
        assert_eq!(run(&Net::new(), &format!("{base}/r/{MAX_REDIRECTS}"), &path, Limits::default(), &mut Vec::new()).await, Ok(Done::Size(2)));
        assert_eq!(std::fs::read(&path).unwrap(), b"ok");
        std::fs::remove_file(&path).unwrap();
        let r = run(&Net::new(), &format!("{base}/r/{}", MAX_REDIRECTS + 1), &path, Limits::default(), &mut Vec::new()).await;
        assert!(matches!(r, Err(Error::Network(_))), "{r:?}");
        assert!(!path.exists());
        // Every hop's scheme is checked: a redirect to a file is refused.
        let base = raw(answer("302 Found\r\nLocation: file:///etc/passwd\r\nContent-Length: 0", b"")).await;
        let r = run(&Net::new(), &format!("{base}/f"), &path, Limits::default(), &mut Vec::new()).await;
        assert!(matches!(r, Err(Error::Scheme(_))), "{r:?}");
        assert!(!path.exists() && !dir.join("f.part").exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }
    /// A chunked body of `n` pieces of `size` bytes, a piece every `every`: as good as endless or trickling for a
    /// test, and still bounded (never more than n × size bytes, whatever the client does).
    fn pieces(n: usize, size: usize, every: Duration) -> crate::net::testing::Body {
        use futures_util::StreamExt;
        use http_body_util::{BodyExt, StreamBody};
        let s = futures_util::stream::iter(0..n).then(move |_| async move {
            if !every.is_zero() {
                tokio::time::sleep(every).await;
            }
            Ok::<_, std::convert::Infallible>(hyper::body::Frame::data(bytes::Bytes::from(vec![7u8; size])))
        });
        BodyExt::boxed(StreamBody::new(s))
    }

    #[tokio::test]
    async fn get_endless_body_stops_at_the_limit() {
        // Chunked, no length: at most 8 MB from the server, refused at 100 KB.
        let base = serve(|_| async { Response::new(pieces(512, 16 << 10, Duration::ZERO)) }).await;
        let dir = tmpdir();
        let path = dir.join("logo");
        let lim = Limits { max: 100_000, deadline: None };
        let r = run(&Net::new(), &format!("{base}/logo"), &path, lim, &mut Vec::new()).await;
        assert_eq!(r, Err(Error::TooBig(100_000)));
        assert_eq!(r.unwrap_err().code(), "too-big");
        assert!(!path.exists() && !dir.join("logo.part").exists());
        // Under the limit the same kind of body is whole.
        let base = serve(|_| async { Response::new(pieces(4, 1000, Duration::ZERO)) }).await;
        let r = run(&Net::new(), &format!("{base}/logo"), &path, lim, &mut Vec::new()).await;
        assert_eq!(r, Ok(Done::Size(4000)));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn get_length_over_the_limit_is_refused_unread() {
        let base = serve(|_| async { Response::new(full(content())) }).await;
        let dir = tmpdir();
        let path = dir.join("cover");
        let lim = Limits { max: 999, deadline: None };
        let r = run(&Net::new(), &format!("{base}/cover"), &path, lim, &mut Vec::new()).await;
        assert_eq!(r, Err(Error::TooBig(999)));
        assert!(!path.exists() && !dir.join("cover.part").exists());
        // A part already over the limit is removed, unasked for.
        std::fs::write(dir.join("cover.part"), vec![0u8; 1000]).unwrap();
        let r = run(&Net::new(), &format!("{base}/cover"), &path, lim, &mut Vec::new()).await;
        assert_eq!(r, Err(Error::TooBig(999)));
        assert!(!dir.join("cover.part").exists());
        // Exactly the limit is fine.
        let lim = Limits { max: 1000, deadline: None };
        let r = run(&Net::new(), &format!("{base}/cover"), &path, lim, &mut Vec::new()).await;
        assert_eq!(r, Ok(Done::Size(1000)));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn get_trickle_ends_at_the_deadline() {
        // A piece every 50 ms never stalls, and never ends within the deadline.
        let base = serve(|_| async { Response::new(pieces(200, 10, Duration::from_millis(50))) }).await;
        let dir = tmpdir();
        let path = dir.join("logo");
        let mut net = Net::new();
        net.stall = Duration::from_secs(5);
        let lim = Limits { max: 1 << 20, deadline: Some(Duration::from_millis(400)) };
        let t = Instant::now();
        let r = run(&net, &format!("{base}/logo"), &path, lim, &mut Vec::new()).await;
        assert_eq!(r, Err(Error::Deadline(0)));
        assert_eq!(r.unwrap_err().code(), "deadline");
        assert!(t.elapsed() < Duration::from_secs(3), "{:?}", t.elapsed());
        assert!(!path.exists() && !dir.join("logo.part").exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn limits_from_the_command_line() {
        let a = |v: &[&str]| Limits::parse(&v.iter().map(|s| s.to_string()).collect::<Vec<_>>());
        assert_eq!(a(&[]), Ok((Limits::default(), None)));
        assert_eq!(a(&["2097152"]), Ok((Limits { max: 2 << 20, deadline: None }, None)));
        assert_eq!(
            a(&["2097152", "30", "15"]),
            Ok((Limits { max: 2 << 20, deadline: Some(Duration::from_secs(30)) }, Some(Duration::from_secs(15))))
        );
        assert_eq!(a(&["0", "0", "20"]), Ok((Limits::default(), Some(Duration::from_secs(20)))));
        assert!(matches!(a(&["-1"]), Err(Error::Usage(_))));
        assert!(matches!(a(&["1x"]), Err(Error::Usage(_))));
        assert!(matches!(a(&["1", "2", "3", "4"]), Err(Error::Usage(_))));
    }
}
