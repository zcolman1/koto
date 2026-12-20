//! `radio-search <text>`: stations from Radio Browser. `radio-play <url> [<uuid>]`: a station's audio to a pipe.
//!
//! radio-play has its own small HTTP client: hyper refuses the `ICY 200 OK` status line that Shoutcast servers
//! answer, and a live stream is read as it comes, not as a body. It asks for `Icy-MetaData: 1`, takes the song
//! titles out of the audio and prints them.
use super::{check_url, out, Done, Error, Net, CONNECT, MAX_REDIRECTS, USER_AGENT};
use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::fs::File;
use std::io::Write;
use std::mem::ManuallyDrop;
use std::os::fd::{FromRawFd, RawFd};
use std::time::Duration;
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};
use tokio::net::TcpStream;
use tokio::time::timeout;
use url::Url;

/// Radio Browser's address (a name over its mirrors); `R1NET_RADIO_URL` replaces it (tests).
pub const BASE: &str = "https://all.api.radio-browser.info";
/// The time without bytes after which radio-play gives up on a station.
pub const STALL: Duration = Duration::from_secs(15);
/// The most stations a search answers.
const MAX_STATIONS: usize = 50;
/// The longest header block read.
const HEADERS_MAX: usize = 16 << 10;
/// The longest playlist read.
const PLAYLIST_MAX: usize = 64 << 10;
/// The time the click on a station may take: the play does not wait longer for it.
const CLICK: Duration = Duration::from_secs(5);

#[derive(Debug, Serialize, PartialEq)]
pub struct Station {
    pub uuid: String,
    pub name: String,
    pub url: String,
    pub codec: String,
    pub bitrate: u32,
    pub country: String,
    pub favicon: String,
    /// The station's website: its logo is looked for there when the favicon cannot be made.
    pub homepage: String,
}

#[derive(Serialize)]
struct Found<'a> {
    station: &'a Station,
}

#[derive(Deserialize)]
struct Item {
    #[serde(default)]
    stationuuid: String,
    #[serde(default)]
    name: String,
    #[serde(default)]
    url_resolved: String,
    #[serde(default)]
    codec: String,
    #[serde(default)]
    bitrate: u32,
    #[serde(default)]
    hls: u8,
    #[serde(default)]
    country: String,
    #[serde(default)]
    favicon: String,
    #[serde(default)]
    homepage: String,
    #[serde(default)]
    clickcount: i64,
}

/// The name search and the tag search, merged.
pub async fn search(net: &Net, base: &str, text: &str, w: &mut dyn Write) -> Result<Done, Error> {
    let by_name = net.fetch(&address(base, "name", text)?).await?;
    let by_tag = net.fetch(&address(base, "tag", text)?).await?;
    let found = stations(&[&by_name, &by_tag])?;
    for s in &found {
        out::line(w, &Found { station: s })?;
    }
    Ok(Done::Count(found.len()))
}

/// A search's address: `field` (name or tag) matching `text`, the most played first.
fn address(base: &str, field: &str, text: &str) -> Result<String, Error> {
    let mut url = Url::parse(base).map_err(|e| Error::Scheme(format!("{base}: {e}")))?;
    url.path_segments_mut().map_err(|_| Error::Scheme(format!("{base}: not a base")))?.pop_if_empty().extend([
        "json",
        "stations",
        "search",
    ]);
    url.query_pairs_mut()
        .append_pair(field, text)
        .append_pair("hidebroken", "true")
        .append_pair("order", "clickcount")
        .append_pair("reverse", "true")
        .append_pair("limit", &MAX_STATIONS.to_string());
    Ok(url.into())
}

/// The stations in the answers (JSON arrays), once each, the most clicked first, at most 50; those that are HLS, of
/// a codec the player does not decode, or without a stream address left out.
pub fn stations(answers: &[&[u8]]) -> Result<Vec<Station>, Error> {
    let mut seen = HashSet::new();
    let mut all = Vec::new();
    for json in answers {
        let items: Vec<Item> = serde_json::from_slice(json).map_err(|e| Error::BadFeed(e.to_string()))?;
        for i in items {
            let codec_ok = ["MP3", "AAC", "AAC+", "OGG", "OPUS"].iter().any(|c| i.codec.eq_ignore_ascii_case(c));
            if i.hls == 1 || !codec_ok || i.url_resolved.is_empty() || !seen.insert(i.stationuuid.clone()) {
                continue;
            }
            let clicks = i.clickcount;
            let s = Station {
                uuid: i.stationuuid,
                name: i.name.trim().into(),
                url: i.url_resolved,
                codec: i.codec,
                bitrate: i.bitrate,
                country: i.country,
                favicon: i.favicon,
                homepage: i.homepage,
            };
            all.push((clicks, s));
        }
    }
    all.sort_by_key(|(clicks, _)| std::cmp::Reverse(*clicks));
    Ok(all.into_iter().take(MAX_STATIONS).map(|(_, s)| s).collect())
}

/// The stream's format: from its Content-Type, else from its first bytes. None when it is neither.
pub fn format_of(content_type: Option<&str>, first: &[u8]) -> Option<&'static str> {
    let mime = content_type.and_then(|c| c.split(';').next()).unwrap_or("").trim().to_ascii_lowercase();
    match mime.as_str() {
        "audio/mpeg" | "audio/mp3" => return Some("mp3"),
        "audio/aac" | "audio/aacp" | "audio/x-aac" => return Some("aac"),
        "audio/ogg" | "application/ogg" => return Some("ogg"),
        _ => {}
    }
    if first.starts_with(b"ID3") {
        Some("mp3")
    } else if first.starts_with(b"OggS") {
        Some("ogg")
    } else if first.len() >= 2 && first[0] == 0xFF && first[1] & 0xE0 == 0xE0 {
        // The layer bits: 00 is ADTS, the others MPEG audio.
        Some(if first[1] & 0x06 == 0 { "aac" } else { "mp3" })
    } else {
        None
    }
}

/// The first http(s) address of a `.pls` or `.m3u` playlist.
pub fn parse_playlist(body: &str) -> Option<String> {
    body.lines().map(str::trim).find_map(|line| {
        let value = match line.split_once('=') {
            Some((key, v)) if key.get(..4).is_some_and(|k| k.eq_ignore_ascii_case("file")) => v.trim(),
            _ => line,
        };
        let head = value.get(..8).unwrap_or(value).to_ascii_lowercase();
        (head.starts_with("http://") || head.starts_with("https://")).then(|| value.to_string())
    })
}

/// Takes the metadata out of a stream that has a block after every `metaint` bytes of audio: a length byte (times
/// 16) and that much text (`StreamTitle='...';`, NUL padded).
pub struct Strip {
    metaint: usize,
    state: State,
    last: Option<String>,
}

enum State {
    /// Audio bytes before the next length byte.
    Audio(usize),
    Len,
    Meta { left: usize, buf: Vec<u8> },
}

impl Strip {
    pub fn new(metaint: usize) -> Strip {
        Strip { metaint, state: State::Audio(metaint), last: None }
    }

    /// Adds the audio in `input` to `audio`; answers the titles that changed.
    pub fn feed(&mut self, input: &[u8], audio: &mut Vec<u8>) -> Vec<String> {
        let mut titles = Vec::new();
        let mut i = 0;
        while i < input.len() {
            match &mut self.state {
                State::Audio(n) => {
                    let k = (*n).min(input.len() - i);
                    audio.extend_from_slice(&input[i..i + k]);
                    i += k;
                    *n -= k;
                    if *n == 0 {
                        self.state = State::Len;
                    }
                }
                State::Len => {
                    let len = input[i] as usize * 16;
                    i += 1;
                    self.state = if len == 0 {
                        State::Audio(self.metaint)
                    } else {
                        State::Meta { left: len, buf: Vec::with_capacity(len) }
                    };
                }
                State::Meta { left, buf } => {
                    let k = (*left).min(input.len() - i);
                    buf.extend_from_slice(&input[i..i + k]);
                    i += k;
                    *left -= k;
                    if *left == 0 {
                        let block = std::mem::take(buf);
                        self.state = State::Audio(self.metaint);
                        if let Some(t) = self.title(&block) {
                            titles.push(t);
                        }
                    }
                }
            }
        }
        titles
    }

    /// The block's title, unless it is the last one reported.
    fn title(&mut self, block: &[u8]) -> Option<String> {
        let text = match std::str::from_utf8(block) {
            Ok(s) => s.to_string(),
            Err(_) => block.iter().map(|&b| b as char).collect(),
        };
        let text = text.trim_end_matches('\0');
        let rest = &text[text.find("StreamTitle='")? + "StreamTitle='".len()..];
        // The title may hold quotes and semicolons: it ends at the quote before the next field, or the last one.
        let end = rest
            .find("';StreamUrl=")
            .or_else(|| rest.trim_end().strip_suffix("';").map(str::len))
            .or_else(|| rest.trim_end().strip_suffix('\'').map(str::len))
            .unwrap_or(rest.len());
        let title = rest[..end].to_string();
        if self.last.as_ref() == Some(&title) {
            return None;
        }
        self.last = Some(title.clone());
        Some(title)
    }
}

type Conn = Box<dyn AsyncRead + Unpin + Send>;

/// A station's answer: the status line, the headers (names lower case) and the connection after them.
struct Reply {
    status: u16,
    headers: Vec<(String, String)>,
    /// The bytes read past the headers.
    extra: Vec<u8>,
    conn: Conn,
}

impl Reply {
    fn header(&self, name: &str) -> Option<&str> {
        self.headers.iter().find(|(k, _)| k == name).map(|(_, v)| v.as_str())
    }
}

/// One read, `stalled` when nothing comes in `stall`.
async fn read(conn: &mut Conn, buf: &mut [u8], stall: Duration) -> Result<usize, Error> {
    match timeout(stall, conn.read(buf)).await {
        Err(_) => Err(Error::Stalled),
        Ok(Err(e)) => Err(Error::Network(e.to_string())),
        Ok(Ok(n)) => Ok(n),
    }
}

/// Connects to `url` and asks for it (`GET`, HTTP/1.0: no chunked body), answering once its headers are in.
async fn open(net: &Net, url: &Url, stall: Duration) -> Result<Reply, Error> {
    let host = url.host_str().unwrap_or_default().trim_matches(['[', ']']).to_string();
    let port = url.port_or_known_default().unwrap_or(80);
    let tcp = timeout(CONNECT, TcpStream::connect((host.as_str(), port)))
        .await
        .map_err(|_| Error::Network(format!("{host}: connect timed out")))?
        .map_err(|e| Error::Network(format!("{host}: {e}")))?;
    let _ = tcp.set_nodelay(true);
    let authority = match url.port() {
        Some(p) => format!("{}:{p}", url.host_str().unwrap_or_default()),
        None => url.host_str().unwrap_or_default().to_string(),
    };
    let mut target = url.path().to_string();
    if let Some(q) = url.query() {
        target = format!("{target}?{q}");
    }
    let request = format!(
        "GET {target} HTTP/1.0\r\nHost: {authority}\r\nUser-Agent: {USER_AGENT}\r\nIcy-MetaData: 1\r\nAccept: */*\r\n\r\n"
    );
    if url.scheme() == "https" {
        let name = tokio_rustls::rustls::pki_types::ServerName::try_from(host.clone())
            .map_err(|e| Error::Network(format!("{host}: {e}")))?;
        let s = timeout(CONNECT, tokio_rustls::TlsConnector::from(net.tls.clone()).connect(name, tcp))
            .await
            .map_err(|_| Error::Network(format!("{host}: TLS timed out")))?
            .map_err(|e| super::failed(&e, format!("{host}: {e}")))?;
        exchange(s, &request, stall).await
    } else {
        exchange(tcp, &request, stall).await
    }
}

async fn exchange<S>(mut s: S, request: &str, stall: Duration) -> Result<Reply, Error>
where
    S: AsyncRead + AsyncWrite + Unpin + Send + 'static,
{
    timeout(stall, s.write_all(request.as_bytes()))
        .await
        .map_err(|_| Error::Stalled)?
        .map_err(|e| Error::Network(e.to_string()))?;
    let mut conn: Conn = Box::new(s);
    let mut buf = Vec::new();
    let mut chunk = [0u8; 2048];
    let end = loop {
        if let Some(p) = buf.windows(4).position(|w| w == b"\r\n\r\n") {
            break p;
        }
        if buf.len() > HEADERS_MAX {
            return Err(Error::Network("the answer's headers are too long".into()));
        }
        let n = read(&mut conn, &mut chunk, stall).await?;
        if n == 0 {
            return Err(Error::Network("closed before the answer's headers".into()));
        }
        buf.extend_from_slice(&chunk[..n]);
    };
    let head = String::from_utf8_lossy(&buf[..end]).into_owned();
    let mut lines = head.split("\r\n");
    let status_line = lines.next().unwrap_or_default();
    let mut parts = status_line.split_whitespace();
    let status = match (parts.next(), parts.next().and_then(|c| c.parse::<u16>().ok())) {
        (Some(proto), Some(code)) if proto == "ICY" || proto.starts_with("HTTP/1.") => code,
        _ => return Err(Error::Network(format!("not an HTTP answer: {status_line}"))),
    };
    let headers = lines
        .filter_map(|l| l.split_once(':'))
        .map(|(k, v)| (k.trim().to_ascii_lowercase(), v.trim().to_string()))
        .collect();
    Ok(Reply { status, headers, extra: buf[end + 4..].to_vec(), conn })
}

#[derive(Serialize)]
struct Format {
    format: &'static str,
    bitrate: u32,
}

#[derive(Serialize)]
struct Title {
    title: String,
}

/// Plays `url` to `fd`: counts the click when given a `uuid` (alongside the connect, never before it), connects
/// (redirects and one playlist followed), prints the format, then the audio goes to `fd` and the titles to `w` until
/// the station ends, stalls (after `stall` without bytes) or `fd` is closed (a quiet end).
pub async fn play(
    net: &Net,
    base: &str,
    url: &str,
    uuid: Option<&str>,
    fd: RawFd,
    stall: Duration,
    w: &mut dyn Write,
) -> Result<Done, Error> {
    let url = check_url(url)?;
    // Counted for the directory; its failure is none of the listener's concern. An end of the play before it is
    // answered waits for it (CLICK at most).
    let click = async {
        let Some(uuid) = uuid else { return };
        if let Ok(click) = Url::parse(base).map(|mut b| {
            if let Ok(mut p) = b.path_segments_mut() {
                p.pop_if_empty().extend(["json", "url", uuid]);
            }
            b
        }) {
            let _ = timeout(CLICK, net.fetch(click.as_str())).await;
        }
    };
    let ((), r) = tokio::join!(click, tune(net, url, fd, stall, w));
    r
}

/// `play` from the connect on.
async fn tune(net: &Net, mut url: Url, fd: RawFd, stall: Duration, w: &mut dyn Write) -> Result<Done, Error> {
    let mut redirects = 0;
    let mut playlist = false;
    loop {
        let mut reply = open(net, &url, stall).await?;
        let next = if (300..400).contains(&reply.status) {
            let to = reply.header("location").ok_or(Error::Http(reply.status))?;
            url.join(to).map_err(|e| Error::Network(format!("redirect to {to}: {e}")))?
        } else if !(200..300).contains(&reply.status) {
            return Err(Error::Http(reply.status));
        } else {
            let mut first = std::mem::take(&mut reply.extra);
            let mut chunk = [0u8; 4096];
            while first.len() < 16 {
                let n = read(&mut reply.conn, &mut chunk, stall).await?;
                if n == 0 {
                    break;
                }
                first.extend_from_slice(&chunk[..n]);
            }
            if let Some(format) = format_of(reply.header("content-type"), &first) {
                return stream(reply, first, format, fd, stall, w).await;
            }
            // Not audio: a playlist to follow once, or the end.
            while first.len() < PLAYLIST_MAX {
                let n = read(&mut reply.conn, &mut chunk, stall).await?;
                if n == 0 {
                    break;
                }
                first.extend_from_slice(&chunk[..n]);
            }
            let found = parse_playlist(&String::from_utf8_lossy(&first));
            match found {
                Some(to) if !playlist => {
                    playlist = true;
                    url.join(&to).map_err(|e| Error::Network(format!("playlist address {to}: {e}")))?
                }
                _ => return Err(Error::Format(format!("{url}: not audio the player decodes"))),
            }
        };
        if redirects == MAX_REDIRECTS {
            return Err(Error::Network(format!("more than {MAX_REDIRECTS} redirects")));
        }
        redirects += 1;
        url = check_url(next.as_str())?;
    }
}

/// The format line, then the audio (metadata out) to `fd` and the titles to `w`.
async fn stream(
    mut reply: Reply,
    first: Vec<u8>,
    format: &'static str,
    fd: RawFd,
    stall: Duration,
    w: &mut dyn Write,
) -> Result<Done, Error> {
    let bitrate = reply
        .header("icy-br")
        .and_then(|b| b.split(|c: char| !c.is_ascii_digit()).next()?.parse().ok())
        .unwrap_or(0);
    let metaint: Option<usize> = reply.header("icy-metaint").and_then(|m| m.trim().parse().ok()).filter(|&m| m > 0);
    out::line(w, &Format { format, bitrate })?;
    // The app owns the pipe; it is not closed here.
    // SAFETY: `fd` is open for the whole run (the app made it for this child).
    let mut pipe = ManuallyDrop::new(unsafe { File::from_raw_fd(fd) });
    let mut strip = metaint.map(Strip::new);
    let mut audio = Vec::new();
    let mut buf = vec![0u8; 8192];
    let mut chunk = first;
    loop {
        let bytes: &[u8] = match &mut strip {
            Some(s) => {
                audio.clear();
                for title in s.feed(&chunk, &mut audio) {
                    out::line(w, &Title { title })?;
                }
                &audio
            }
            None => &chunk,
        };
        // A full pipe blocks here and so slows the reading, as it should; a closed one ends the job.
        if pipe.write_all(bytes).is_err() {
            return Ok(Done::Quiet);
        }
        let n = read(&mut reply.conn, &mut buf, stall).await?;
        if n == 0 {
            return Err(Error::Network("the station ended the stream".into()));
        }
        chunk.clear();
        chunk.extend_from_slice(&buf[..n]);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::testing::{full, serve};
    use std::sync::Arc;
    use std::io::Read;
    use std::sync::atomic::{AtomicBool, Ordering};

    fn strip(metaint: usize, input: &[u8], step: usize) -> (Vec<u8>, Vec<String>) {
        let mut s = Strip::new(metaint);
        let (mut audio, mut titles) = (Vec::new(), Vec::new());
        for part in input.chunks(step) {
            titles.extend(s.feed(part, &mut audio));
        }
        (audio, titles)
    }

    fn block(text: &[u8]) -> Vec<u8> {
        let mut b = vec![text.len().div_ceil(16) as u8];
        b.extend_from_slice(text);
        b.resize(1 + text.len().div_ceil(16) * 16, 0);
        b
    }

    #[test]
    fn radio_strip_takes_titles_out() {
        let mut input = vec![1u8; 16];
        input.extend(block(b"StreamTitle='A - B';"));
        input.extend([2u8; 16]);
        let mut want = vec![1u8; 16];
        want.extend([2u8; 16]);
        for step in [input.len(), 1, 7] {
            assert_eq!(strip(16, &input, step), (want.clone(), vec!["A - B".to_string()]), "step {step}");
        }
        // A zero length byte is no title.
        let mut none = vec![1u8; 16];
        none.push(0);
        none.extend([2u8; 16]);
        assert_eq!(strip(16, &none, 5), (want.clone(), vec![]));
    }

    #[test]
    fn radio_strip_reads_titles() {
        let titles = |text: &[u8]| {
            let mut input = vec![0u8; 4];
            input.extend(block(text));
            strip(4, &input, 64).1
        };
        assert_eq!(
            titles(b"StreamTitle='Guns N' Roses - Don't Cry; Live';StreamUrl='';"),
            ["Guns N' Roses - Don't Cry; Live"]
        );
        assert_eq!(titles(b"StreamTitle='Caf\xe9';"), ["Café"]);
        assert_eq!(titles("StreamTitle='Café ☕';".as_bytes()), ["Café ☕"]);
        assert_eq!(titles(b"StreamTitle='';"), [""]);
        // The same title again is not reported again.
        let mut input = Vec::new();
        for _ in 0..2 {
            input.extend([0u8; 4]);
            input.extend(block(b"StreamTitle='X';"));
        }
        assert_eq!(strip(4, &input, 64).1, ["X"]);
    }

    #[test]
    fn radio_format_of() {
        assert_eq!(format_of(Some("audio/mpeg"), b""), Some("mp3"));
        assert_eq!(format_of(Some("audio/aacp; charset=x"), b""), Some("aac"));
        assert_eq!(format_of(Some("application/ogg"), b""), Some("ogg"));
        assert_eq!(format_of(None, b"ID3\x04"), Some("mp3"));
        assert_eq!(format_of(None, &[0xFF, 0xFB]), Some("mp3"));
        assert_eq!(format_of(None, &[0xFF, 0xF1]), Some("aac"));
        assert_eq!(format_of(None, b"OggS"), Some("ogg"));
        assert_eq!(format_of(Some("text/html"), b"<html>"), None);
    }

    #[test]
    fn radio_playlist() {
        assert_eq!(parse_playlist("[playlist]\nNumberOfEntries=1\nFile1=http://a/b\nTitle1=x\n").as_deref(), Some("http://a/b"));
        assert_eq!(parse_playlist("#EXTM3U\n#EXTINF:-1,x\nhttp://a/b\n").as_deref(), Some("http://a/b"));
        assert_eq!(parse_playlist("<html>nothing</html>"), None);
        // A key whose fourth byte ends inside a character.
        assert_eq!(parse_playlist("Café=x\nFile1=http://a/b\n").as_deref(), Some("http://a/b"));
    }

    fn item(uuid: &str, codec: &str, hls: u8, url: &str, clicks: i64) -> String {
        format!(
            r#"{{"stationuuid":"{uuid}","name":"n{uuid}","url_resolved":"{url}","codec":"{codec}","bitrate":128,"hls":{hls},"country":"NL","favicon":"","clickcount":{clicks}}}"#
        )
    }

    #[test]
    fn radio_stations_merge_and_filter() {
        let a = format!(
            "[{},{},{},{},{}]",
            item("a", "MP3", 0, "http://a", 5),
            item("b", "AAC+", 0, "http://b", 9),
            item("c", "MP3", 1, "http://c", 99),
            item("d", "FLAC", 0, "http://d", 99),
            item("e", "OGG", 0, "", 99)
        );
        let b = format!("[{},{},{}]", item("a", "MP3", 0, "http://a", 5), item("f", "OPUS", 0, "http://f", 7), item("g", "AAC", 0, "http://g", 1));
        let found = stations(&[a.as_bytes(), b.as_bytes()]).unwrap();
        assert_eq!(found.iter().map(|s| s.uuid.as_str()).collect::<Vec<_>>(), ["b", "f", "a", "g"]);
        assert_eq!(
            serde_json::to_string(&Found { station: &found[0] }).unwrap(),
            r#"{"station":{"uuid":"b","name":"nb","url":"http://b","codec":"AAC+","bitrate":128,"country":"NL","favicon":"","homepage":""}}"#
        );
        let h = br#"[{"stationuuid":"h","url_resolved":"http://h","codec":"MP3","homepage":"https://h.example/live"}]"#;
        assert_eq!(stations(&[h]).unwrap()[0].homepage, "https://h.example/live");
        let many = format!("[{}]", (0..80).map(|i| item(&format!("s{i}"), "MP3", 0, "http://x", i)).collect::<Vec<_>>().join(","));
        let found = stations(&[many.as_bytes()]).unwrap();
        assert_eq!((found.len(), found[0].uuid.as_str()), (50, "s79"));
        assert!(matches!(stations(&[b"<html>"]), Err(Error::BadFeed(_))));
    }

    #[tokio::test]
    async fn radio_search_asks_both_searches() {
        let base = serve(|r| {
            let q = r.uri().to_string();
            async move {
                assert!(q.starts_with("/json/stations/search?"), "{q}");
                let body = if q.contains("name=jazz") { item("a", "MP3", 0, "http://a", 1) } else { item("b", "MP3", 0, "http://b", 2) };
                hyper::Response::new(full(format!("[{body}]")))
            }
        })
        .await;
        let mut out = Vec::new();
        let done = search(&Net::new(), &base, "jazz", &mut out).await.unwrap();
        assert_eq!(done, Done::Count(2));
        let text = String::from_utf8(out).unwrap();
        assert!(text.starts_with("{\"station\":{\"uuid\":\"b\""), "{text}");
        assert_eq!(address(BASE, "tag", "a b").unwrap(), "https://all.api.radio-browser.info/json/stations/search?tag=a+b&hidebroken=true&order=clickcount&reverse=true&limit=50");
    }

    /// A TCP server: `f` makes the bytes to answer a request (its text given) and whether to then hold the
    /// connection open.
    async fn raw<F>(f: F) -> String
    where
        F: Fn(&str) -> (Vec<u8>, bool) + Send + Sync + 'static,
    {
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let base = format!("http://{}", l.local_addr().unwrap());
        let f = Arc::new(f);
        tokio::spawn(async move {
            while let Ok((mut s, _)) = l.accept().await {
                let f = f.clone();
                tokio::spawn(async move {
                    let mut req = Vec::new();
                    let mut b = [0u8; 1024];
                    while !req.windows(4).any(|w| w == b"\r\n\r\n") {
                        match s.read(&mut b).await {
                            Ok(0) | Err(_) => return,
                            Ok(n) => req.extend_from_slice(&b[..n]),
                        }
                    }
                    let (answer, hold) = f(&String::from_utf8_lossy(&req));
                    let _ = s.write_all(&answer).await;
                    if hold {
                        std::future::pending::<()>().await;
                    }
                });
            }
        });
        base
    }

    fn pipe() -> (File, RawFd) {
        let mut fds = [0; 2];
        assert_eq!(unsafe { libc::pipe(fds.as_mut_ptr()) }, 0);
        (unsafe { File::from_raw_fd(fds[0]) }, fds[1])
    }

    fn stream_bytes(status: &str) -> Vec<u8> {
        let mut a = format!("{status}\r\ncontent-type: audio/mpeg\r\nicy-metaint: 16\r\nicy-br: 128\r\n\r\n").into_bytes();
        a.extend([1u8; 16]);
        a.extend(block(b"StreamTitle='A - B';"));
        a.extend([2u8; 16]);
        a
    }

    async fn play_to_pipe(base: &str, path: &str, uuid: Option<&str>, stall: Duration) -> (Result<Done, Error>, String, Vec<u8>) {
        let (mut rd, wr) = pipe();
        let mut out = Vec::new();
        let r = play(&Net::new(), base, &format!("{base}{path}"), uuid, wr, stall, &mut out).await;
        unsafe { libc::close(wr) };
        let mut audio = Vec::new();
        rd.read_to_end(&mut audio).unwrap();
        (r, String::from_utf8(out).unwrap(), audio)
    }

    #[tokio::test]
    async fn radio_play_streams_http_and_icy() {
        for status in ["HTTP/1.0 200 OK", "ICY 200 OK"] {
            let base = raw(move |req| {
                assert!(req.starts_with("GET /live HTTP/1.0\r\n"), "{req}");
                assert!(req.to_ascii_lowercase().contains("icy-metadata: 1\r\n"), "{req}");
                (stream_bytes(status), false)
            })
            .await;
            let (r, out, audio) = play_to_pipe(&base, "/live", None, Duration::from_secs(5)).await;
            // The server closing the stream is the end of the job: an error, for the app to reconnect.
            assert!(matches!(r, Err(Error::Network(_))), "{status}: {r:?}");
            assert_eq!(out, "{\"format\":\"mp3\",\"bitrate\":128}\n{\"title\":\"A - B\"}\n", "{status}");
            let mut want = vec![1u8; 16];
            want.extend([2u8; 16]);
            assert_eq!(audio, want, "{status}");
        }
    }

    #[tokio::test]
    async fn radio_play_follows_redirect_playlist_and_refuses() {
        let base = raw(|req| {
            let path = req.split_whitespace().nth(1).unwrap().to_string();
            let host = req.lines().find_map(|l| l.strip_prefix("Host: ")).unwrap();
            match path.as_str() {
                "/old" => (b"HTTP/1.0 302 Found\r\nLocation: /live\r\n\r\n".to_vec(), false),
                "/live" => (stream_bytes("HTTP/1.0 200 OK"), false),
                "/list.pls" => (format!("HTTP/1.0 200 OK\r\ncontent-type: audio/x-scpls\r\n\r\n[playlist]\nFile1=http://{host}/live\n").into_bytes(), false),
                "/loop.pls" => (format!("HTTP/1.0 200 OK\r\ncontent-type: audio/x-scpls\r\n\r\n[playlist]\nFile1=http://{host}/list2.pls\n").into_bytes(), false),
                "/list2.pls" => (format!("HTTP/1.0 200 OK\r\n\r\n[playlist]\nFile1=http://{host}/live\n").into_bytes(), false),
                "/html" => (b"HTTP/1.0 200 OK\r\ncontent-type: text/html\r\n\r\n<html>no</html>".to_vec(), false),
                _ => (b"HTTP/1.0 404 Not Found\r\n\r\n".to_vec(), false),
            }
        })
        .await;
        let t = Duration::from_secs(5);
        for path in ["/old", "/list.pls"] {
            let (r, out, _) = play_to_pipe(&base, path, None, t).await;
            assert!(matches!(r, Err(Error::Network(_))), "{path}: {r:?}");
            assert!(out.starts_with("{\"format\":\"mp3\""), "{path}: {out}");
        }
        // The /loop.pls answer is a playlist of a playlist: the second one is not followed.
        let (r, out, audio) = play_to_pipe(&base, "/loop.pls", None, t).await;
        assert!(matches!(r, Err(Error::Format(_))), "{r:?}");
        assert!(out.is_empty() && audio.is_empty());
        let (r, _, _) = play_to_pipe(&base, "/html", None, t).await;
        assert_eq!(r.unwrap_err().code(), "format");
        let (r, out, _) = play_to_pipe(&base, "/missing", None, t).await;
        assert_eq!(r, Err(Error::Http(404)));
        assert!(out.is_empty());
        let (r, _, _) = play_to_pipe("ftp://x", "", None, t).await;
        assert_eq!(r.unwrap_err().code(), "scheme");
    }

    #[tokio::test]
    async fn radio_play_stalls() {
        // Headers and no bytes at all, then headers and some bytes and then none.
        let mut some = stream_bytes("HTTP/1.0 200 OK");
        let base = raw(|_| (b"HTTP/1.0 200 OK\r\ncontent-type: audio/mpeg\r\n\r\n".to_vec(), true)).await;
        let (r, out, _) = play_to_pipe(&base, "/", None, Duration::from_millis(200)).await;
        assert_eq!(r, Err(Error::Stalled));
        assert!(out.is_empty());
        some.truncate(some.len() - 5);
        let base = raw(move |_| (some.clone(), true)).await;
        let (r, out, audio) = play_to_pipe(&base, "/", None, Duration::from_millis(200)).await;
        assert_eq!(r, Err(Error::Stalled));
        assert!(out.starts_with("{\"format\""), "{out}");
        assert_eq!(audio.len(), 27);
    }

    #[tokio::test]
    async fn radio_play_counts_the_click_and_ignores_its_failure() {
        let asked = Arc::new(AtomicBool::new(false));
        let seen = asked.clone();
        let dir = serve(move |r| {
            let seen = seen.clone();
            async move {
                assert_eq!(r.uri().path(), "/json/url/abc");
                seen.store(true, Ordering::SeqCst);
                let mut resp = hyper::Response::new(full("gone"));
                *resp.status_mut() = hyper::StatusCode::NOT_FOUND;
                resp
            }
        })
        .await;
        let station = raw(|_| (stream_bytes("HTTP/1.0 200 OK"), false)).await;
        let (mut rd, wr) = pipe();
        let mut out = Vec::new();
        let r = play(&Net::new(), &dir, &station, Some("abc"), wr, Duration::from_secs(5), &mut out).await;
        unsafe { libc::close(wr) };
        assert!(asked.load(Ordering::SeqCst));
        assert!(matches!(r, Err(Error::Network(_))));
        let mut audio = Vec::new();
        rd.read_to_end(&mut audio).unwrap();
        assert_eq!(audio.len(), 32);
    }

    #[tokio::test]
    async fn radio_play_connects_while_the_click_is_asked() {
        let dir = serve(|_| async {
            tokio::time::sleep(Duration::from_millis(1500)).await;
            hyper::Response::new(full("{}"))
        })
        .await;
        let t0 = std::time::Instant::now();
        let asked = Arc::new(std::sync::Mutex::new(None));
        let at = asked.clone();
        let station = raw(move |_| {
            at.lock().unwrap().get_or_insert(t0.elapsed());
            (stream_bytes("HTTP/1.0 200 OK"), false)
        })
        .await;
        let (rd, wr) = pipe();
        let mut out = Vec::new();
        let r = play(&Net::new(), &dir, &station, Some("abc"), wr, Duration::from_secs(5), &mut out).await;
        unsafe { libc::close(wr) };
        drop(rd);
        assert!(matches!(r, Err(Error::Network(_))), "{r:?}");
        let connected = asked.lock().unwrap().expect("the station was never asked");
        assert!(connected < Duration::from_millis(1000), "connected after {connected:?}: the click came first");
    }

    #[tokio::test]
    async fn radio_play_ends_quietly_when_the_pipe_closes() {
        let base = raw(|_| (stream_bytes("HTTP/1.0 200 OK"), true)).await;
        let (rd, wr) = pipe();
        drop(rd);
        let mut out = Vec::new();
        let r = play(&Net::new(), &base, &format!("{base}/"), None, wr, Duration::from_secs(5), &mut out).await;
        unsafe { libc::close(wr) };
        assert_eq!(r, Ok(Done::Quiet));
        let mut last = Vec::new();
        crate::net::out::last(&mut last, &r).unwrap();
        assert!(last.is_empty());
    }

    /// A station on HTTPS whose certificate is not valid yet at this device's time: radio-play's own TLS fails as the
    /// clock's (the app waits for the clock), one in its dates connects.
    #[tokio::test]
    async fn radio_play_certificate_dates_are_the_clock() {
        let net = crate::net::testing::net_trusting_ca();
        let base = crate::net::testing::serve_tls("future.pem").await;
        let r = open(&net, &Url::parse(&format!("{base}/live")).unwrap(), Duration::from_secs(5)).await;
        assert!(matches!(&r, Err(Error::Clock(d)) if d.starts_with("127.0.0.1: ")), "{:?}", r.err());
        let base = crate::net::testing::serve_tls("ok.pem").await;
        let r = open(&net, &Url::parse(&format!("{base}/live")).unwrap(), Duration::from_secs(5)).await;
        assert!(matches!(&r, Ok(reply) if reply.status == 200), "{:?}", r.err());
    }
}
