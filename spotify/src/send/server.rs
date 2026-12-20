//! The hyper routes under /api/localsend/v2 (and v1/info): info, register, prepare-upload, upload, cancel.
use std::collections::HashMap;
use std::convert::Infallible;
use std::net::IpAddr;
use std::sync::Arc;
use std::time::Duration;

use bytes::Bytes;
use http::{header, HeaderMap, Method, Request, Response, StatusCode};
use http_body_util::{BodyExt, Full, Limited};
use hyper::body::{Body, Incoming};
use hyper::server::conn::http1;
use hyper::service::service_fn;
use hyper_util::rt::{TokioIo, TokioTimer};
use serde::de::DeserializeOwned;
use serde::Serialize;

use crate::send::dto::{PrepareUpload, Sender};
use crate::send::session::Ctx;

/// The largest JSON body.
const JSON_MAX: usize = 1 << 20;
/// The time a JSON body has to arrive whole (408 after it).
const JSON_TIME: Duration = Duration::from_secs(10);
/// JSON bodies read at once (each up to JSON_MAX in memory); others wait their turn, within JSON_TIME.
const JSON_AT_ONCE: usize = 2;
/// Connections served at once: more wait in the listen queue. A phone uses a few (an upload each, in parallel).
pub const CONNECTIONS_MAX: usize = 16;
/// The time a connection has for its request's head, from its opening or from its last answer (hyper's header read
/// timeout, which so also closes a kept-alive connection left idle): no peer holds one of the slots for longer.
const HEAD_TIME: Duration = Duration::from_secs(30);

type Resp = Response<Full<Bytes>>;

/// Serves the routes on the listener, one hyper HTTP/1 connection per task, at most CONNECTIONS_MAX at once; never
/// returns.
pub async fn serve(listener: tokio::net::TcpListener, ctx: Arc<Ctx>) {
    serve_with(listener, ctx, HEAD_TIME).await
}

/// The same, with `head` for HEAD_TIME.
async fn serve_with(listener: tokio::net::TcpListener, ctx: Arc<Ctx>, head: Duration) {
    let slots = Arc::new(tokio::sync::Semaphore::new(CONNECTIONS_MAX));
    let turns = Arc::new(tokio::sync::Semaphore::new(JSON_AT_ONCE));
    loop {
        let Ok(slot) = slots.clone().acquire_owned().await else { return };
        let (stream, addr) = match listener.accept().await {
            Ok(x) => x,
            Err(e) => {
                eprintln!("r1send: accept: {e}");
                tokio::time::sleep(Duration::from_millis(100)).await;
                continue;
            }
        };
        let (ctx, turns) = (ctx.clone(), turns.clone());
        let peer = addr.ip().to_canonical();
        tokio::spawn(async move {
            let svc = service_fn(move |req| {
                let (ctx, turns) = (ctx.clone(), turns.clone());
                async move { Ok::<_, Infallible>(route(&ctx, &turns, peer, req).await) }
            });
            let _ = http1::Builder::new()
                .timer(TokioTimer::new())
                .header_read_timeout(head)
                .serve_connection(TokioIo::new(stream), svc)
                .await;
            drop(slot);
        });
    }
}

fn status(code: StatusCode) -> Resp {
    let mut r = Response::new(Full::new(Bytes::new()));
    *r.status_mut() = code;
    r
}

fn json<T: Serialize>(v: &T) -> Resp {
    match serde_json::to_vec(v) {
        Ok(b) => {
            let mut r = Response::new(Full::new(Bytes::from(b)));
            r.headers_mut().insert(header::CONTENT_TYPE, header::HeaderValue::from_static("application/json"));
            r
        }
        Err(_) => status(StatusCode::INTERNAL_SERVER_ERROR),
    }
}

/// A JSON body of at most 1 MB, read whole within JSON_TIME (one of JSON_AT_ONCE turns): 413 over it, 408 late, 400
/// when it does not parse.
async fn read_json<T, B>(
    turns: &tokio::sync::Semaphore,
    time: Duration,
    headers: &HeaderMap,
    body: B,
) -> Result<T, StatusCode>
where
    T: DeserializeOwned,
    B: Body<Data = Bytes>,
    B::Error: Into<Box<dyn std::error::Error + Send + Sync>>,
{
    let declared = headers.get(header::CONTENT_LENGTH).and_then(|v| v.to_str().ok()?.parse::<u64>().ok());
    if declared.is_some_and(|n| n > JSON_MAX as u64) {
        return Err(StatusCode::PAYLOAD_TOO_LARGE);
    }
    let read = async {
        let _turn = turns.acquire().await;
        Limited::new(body, JSON_MAX).collect().await
    };
    let bytes = match tokio::time::timeout(time, read).await {
        Err(_) => return Err(StatusCode::REQUEST_TIMEOUT),
        Ok(Ok(c)) => c.to_bytes(),
        Ok(Err(e)) if e.is::<http_body_util::LengthLimitError>() => return Err(StatusCode::PAYLOAD_TOO_LARGE),
        Ok(Err(_)) => return Err(StatusCode::BAD_REQUEST),
    };
    serde_json::from_slice(&bytes).map_err(|_| StatusCode::BAD_REQUEST)
}

fn unhex(c: u8) -> Option<u8> {
    (c as char).to_digit(16).map(|d| d as u8)
}

fn percent_decode(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        match b[i] {
            b'%' if i + 2 < b.len() => match (unhex(b[i + 1]), unhex(b[i + 2])) {
                (Some(h), Some(l)) => {
                    out.push(h << 4 | l);
                    i += 3;
                    continue;
                }
                _ => out.push(b'%'),
            },
            b'+' => out.push(b' '),
            c => out.push(c),
        }
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

fn query(q: Option<&str>) -> HashMap<String, String> {
    q.unwrap_or("")
        .split('&')
        .filter(|kv| !kv.is_empty())
        .map(|kv| {
            let (k, v) = kv.split_once('=').unwrap_or((kv, ""));
            (percent_decode(k), percent_decode(v))
        })
        .collect()
}

async fn route(ctx: &Ctx, turns: &tokio::sync::Semaphore, peer: IpAddr, req: Request<Incoming>) -> Resp {
    let path = req.uri().path().to_string();
    let q = query(req.uri().query());
    let api = path.strip_prefix("/api/localsend/v2/");
    match (req.method(), api) {
        (&Method::GET, Some("info")) => json(&ctx.info),
        (&Method::GET, None) if path == "/api/localsend/v1/info" => json(&ctx.info),
        (&Method::POST, Some("register")) => {
            let (parts, body) = req.into_parts();
            match read_json::<Sender, _>(turns, JSON_TIME, &parts.headers, body).await {
                Ok(s) => {
                    let fp = s.fingerprint.as_deref().filter(|f| !f.is_empty()).unwrap_or(&s.alias);
                    ctx.peer(fp, &s.alias);
                    json(&ctx.info)
                }
                Err(c) => status(c),
            }
        }
        (&Method::POST, Some("prepare-upload")) => {
            let (parts, body) = req.into_parts();
            match read_json::<PrepareUpload, _>(turns, JSON_TIME, &parts.headers, body).await {
                Ok(p) => match ctx.prepare(peer, p).await {
                    Ok(Some(r)) => json(&r),
                    Ok(None) => status(StatusCode::NO_CONTENT), // every file exists and is skipped
                    Err(c) => status(c),
                },
                Err(c) => status(c),
            }
        }
        (&Method::POST, Some("upload")) => status(ctx.upload(peer, &q, req.into_body()).await),
        (&Method::POST, Some("cancel")) => status(ctx.sender_cancel(peer, q.get("sessionId").map(String::as_str))),
        _ => status(StatusCode::NOT_FOUND),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::send::dto::Info;
    use crate::send::proto::{fields, records, Frame};
    use crate::send::wire::*;
    use sha2::Digest;
    use std::net::{Ipv4Addr, SocketAddr};
    use std::path::{Path, PathBuf};
    use std::time::Duration;
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    use tokio::net::{TcpListener, TcpSocket, TcpStream};
    use tokio::sync::mpsc::Receiver;

    const V2: &str = "/api/localsend/v2";
    const WAIT: Duration = Duration::from_secs(5);

    struct H {
        addr: SocketAddr,
        ctx: Arc<Ctx>,
        rx: Receiver<Frame>,
        dir: PathBuf,
        seen: Vec<Frame>,
    }

    impl Drop for H {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.dir);
        }
    }

    fn tmpdir() -> PathBuf {
        static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let d = std::env::temp_dir().join(format!("r1send-srv-{}-{n}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    async fn start_idle(idle: Duration) -> H {
        let (tx, rx) = Out::new(OUT_CAP);
        let ctx = Arc::new(Ctx::new(Info::r1("HiBy R1", &"0".repeat(32), 53317), tx, idle));
        let l = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = l.local_addr().unwrap();
        tokio::spawn(serve(l, ctx.clone()));
        H { addr, ctx, rx, dir: tmpdir(), seen: Vec::new() }
    }

    async fn start() -> H {
        start_idle(Duration::from_secs(60)).await
    }

    impl H {
        /// The next frame of type `ty` (others are kept in `seen`).
        async fn next(&mut self, ty: u8) -> Frame {
            let deadline = tokio::time::Instant::now() + WAIT;
            loop {
                let f = tokio::time::timeout_at(deadline, self.rx.recv())
                    .await
                    .unwrap_or_else(|_| panic!("no frame {ty:#x}; seen {:?}", self.seen))
                    .expect("channel closed");
                if f.ty == ty {
                    return f;
                }
                self.seen.push(f);
            }
        }

        fn dir_s(&self) -> String {
            self.dir.to_str().unwrap().to_string()
        }

        fn reply_ok(&self, id: u32) {
            self.ctx.frame(Frame { ty: LS_OK, id, payload: self.dir_s().into_bytes() });
        }

        /// OK with the folder and a mode ("keep", "replace", "skip").
        fn reply_mode(&self, id: u32, mode: &str) {
            self.ctx.frame(Frame { ty: LS_OK, id, payload: fields_of(&[&self.dir_s(), mode]) });
        }

        /// Posts prepare-upload and accepts the OFFER with a mode: the status and the reply's tokens (Null for none).
        async fn accept_mode(&mut self, body: String, mode: &str) -> (u16, String, serde_json::Value) {
            let addr = self.addr;
            let t = tokio::spawn(async move {
                request(addr, None, "POST", &format!("{V2}/prepare-upload"), B::Fixed(body.into_bytes())).await
            });
            let offer = self.next(LS_OFFER).await;
            self.reply_mode(offer.id, mode);
            let (code, body) = t.await.unwrap();
            let v: serde_json::Value = serde_json::from_str(&body).unwrap_or_default();
            (code, v["sessionId"].as_str().unwrap_or("").to_string(), v["files"].clone())
        }

        /// Posts prepare-upload, accepts the OFFER, returns the session id and the tokens.
        async fn accept(&mut self, body: String) -> (String, serde_json::Value) {
            let addr = self.addr;
            let t = tokio::spawn(async move {
                request(addr, None, "POST", &format!("{V2}/prepare-upload"), B::Fixed(body.into_bytes())).await
            });
            let offer = self.next(LS_OFFER).await;
            self.reply_ok(offer.id);
            let (code, body) = t.await.unwrap();
            assert_eq!(code, 200, "{body}");
            let v: serde_json::Value = serde_json::from_str(&body).unwrap();
            (v["sessionId"].as_str().unwrap().to_string(), v["files"].clone())
        }

        async fn upload(&self, from: Option<Ipv4Addr>, sid: &str, fid: &str, tok: &str, body: B) -> u16 {
            let path = format!("{V2}/upload?sessionId={sid}&fileId={fid}&token={tok}");
            request(self.addr, from, "POST", &path, body).await.0
        }
    }

    enum B {
        None,
        Fixed(Vec<u8>),
        Chunked(Vec<Vec<u8>>),
    }

    async fn connect(addr: SocketAddr, from: Option<Ipv4Addr>) -> TcpStream {
        let s = TcpSocket::new_v4().unwrap();
        if let Some(ip) = from {
            s.bind(SocketAddr::new(ip.into(), 0)).unwrap();
        }
        s.connect(addr).await.unwrap()
    }

    fn head(method: &str, path: &str, extra: &str) -> Vec<u8> {
        format!("{method} {path} HTTP/1.1\r\nHost: r1\r\nConnection: close\r\n{extra}\r\n").into_bytes()
    }

    /// Sends one request on its own connection; the status and the body.
    async fn request(addr: SocketAddr, from: Option<Ipv4Addr>, method: &str, path: &str, body: B) -> (u16, String) {
        let mut s = connect(addr, from).await;
        let mut out = match &body {
            B::None => head(method, path, "Content-Length: 0\r\n"),
            B::Fixed(b) => head(method, path, &format!("Content-Length: {}\r\n", b.len())),
            B::Chunked(_) => head(method, path, "Transfer-Encoding: chunked\r\n"),
        };
        match body {
            B::None => {}
            B::Fixed(b) => out.extend(b),
            B::Chunked(chunks) => {
                for c in chunks {
                    out.extend(format!("{:x}\r\n", c.len()).into_bytes());
                    out.extend(c);
                    out.extend(b"\r\n");
                }
                out.extend(b"0\r\n\r\n");
            }
        }
        let _ = s.write_all(&out).await;
        read_response(&mut s).await
    }

    async fn read_response(s: &mut TcpStream) -> (u16, String) {
        let mut buf = Vec::new();
        let _ = tokio::time::timeout(WAIT, s.read_to_end(&mut buf)).await;
        let text = String::from_utf8_lossy(&buf).to_string();
        let code = text.split(' ').nth(1).and_then(|c| c.parse().ok()).unwrap_or(0);
        let body = text.split_once("\r\n\r\n").map(|(_, b)| b.to_string()).unwrap_or_default();
        (code, body)
    }

    fn fields_of(f: &[&str]) -> Vec<u8> {
        crate::send::proto::join_fields(f)
    }

    fn sha(b: &[u8]) -> String {
        sha2::Sha256::digest(b).iter().map(|x| format!("{x:02x}")).collect()
    }

    /// A prepare-upload body; files are (id, name, size, extra JSON fields).
    fn prepare(files: &[(&str, &str, usize, serde_json::Value)]) -> String {
        let mut map = serde_json::Map::new();
        for (id, name, size, extra) in files {
            let mut f = serde_json::json!({"id": id, "fileName": name, "size": size, "fileType": "audio/flac", "preview": null});
            if let serde_json::Value::Object(e) = extra {
                for (k, v) in e {
                    f[k] = v.clone();
                }
            }
            map.insert(id.to_string(), f);
        }
        serde_json::json!({
            "info": {"alias": "Phone", "version": "2.1", "deviceModel": "Pixel 7", "deviceType": "mobile",
                     "fingerprint": "f00d", "port": 53317, "protocol": "https", "download": false},
            "files": map,
        })
        .to_string()
    }

    fn tok<'a>(t: &'a serde_json::Value, id: &str) -> &'a str {
        t[id].as_str().unwrap()
    }

    /// Every file under `dir` (relative paths).
    fn tree(dir: &Path) -> Vec<String> {
        let mut out = Vec::new();
        let mut stack = vec![dir.to_path_buf()];
        while let Some(d) = stack.pop() {
            for e in std::fs::read_dir(&d).unwrap() {
                let p = e.unwrap().path();
                if p.is_dir() {
                    stack.push(p);
                } else {
                    out.push(p.strip_prefix(dir).unwrap().to_str().unwrap().to_string());
                }
            }
        }
        out.sort();
        out
    }

    async fn wait_for(p: &Path) {
        let deadline = tokio::time::Instant::now() + WAIT;
        while !p.exists() {
            assert!(tokio::time::Instant::now() < deadline, "{p:?} never appeared");
            tokio::time::sleep(Duration::from_millis(10)).await;
        }
    }

    /// Starts an upload of `len` bytes, sends `sent` of them and keeps the connection open.
    async fn partial(h: &H, sid: &str, fid: &str, tok: &str, len: usize, sent: usize) -> TcpStream {
        let mut s = connect(h.addr, None).await;
        let path = format!("{V2}/upload?sessionId={sid}&fileId={fid}&token={tok}");
        s.write_all(&head("POST", &path, &format!("Content-Length: {len}\r\n"))).await.unwrap();
        s.write_all(&vec![b'z'; sent]).await.unwrap();
        s
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn info_and_register() {
        let mut h = start().await;
        for path in [format!("{V2}/info"), "/api/localsend/v1/info".to_string()] {
            let (code, body) = request(h.addr, None, "GET", &path, B::None).await;
            assert_eq!(code, 200, "{path}");
            let v: serde_json::Value = serde_json::from_str(&body).unwrap();
            assert_eq!(v["alias"], "HiBy R1");
            assert_eq!(v["deviceType"], "headless");
            assert_eq!(v["protocol"], "http");
            assert_eq!(v["download"], false);
        }
        let reg = r#"{"alias":"Phone","version":"2.1","deviceModel":null,"deviceType":"mobile","fingerprint":"f","port":53317,"protocol":"https","download":false}"#;
        let (code, body) = request(h.addr, None, "POST", &format!("{V2}/register"), B::Fixed(reg.into())).await;
        assert_eq!(code, 200);
        let v: serde_json::Value = serde_json::from_str(&body).unwrap();
        assert_eq!(v["alias"], "HiBy R1");
        assert_eq!(h.next(LS_PEER).await.payload, b"Phone");
        let (code, _) = request(h.addr, None, "POST", &format!("{V2}/register"), B::Fixed(b"{".to_vec())).await;
        assert_eq!(code, 400);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn prepare_accept_upload() {
        let mut h = start().await;
        let big: Vec<u8> = (0..300_000u32).map(|i| (i % 251) as u8).collect();
        let body = prepare(&[
            ("f1", "x.txt", 5, serde_json::json!({"sha256": sha(b"hello")})),
            ("f2", "Album/01.flac", big.len(), serde_json::json!({})),
        ]);
        let addr = h.addr;
        let t = tokio::spawn(async move {
            request(addr, None, "POST", &format!("{V2}/prepare-upload"), B::Fixed(body.into_bytes())).await
        });
        let offer = h.next(LS_OFFER).await;
        assert_ne!(offer.id, 0);
        let r = records(&offer.payload);
        assert_eq!(r[0], vec!["Phone", "Pixel 7", "2", &(5 + big.len()).to_string()]);
        assert_eq!(r[1], vec!["x.txt", "5"]);
        assert_eq!(r[2], vec!["Album/01.flac", "300000"]);
        h.reply_ok(offer.id);
        let (code, body) = t.await.unwrap();
        assert_eq!(code, 200, "{body}");
        let v: serde_json::Value = serde_json::from_str(&body).unwrap();
        let sid = v["sessionId"].as_str().unwrap().to_string();
        assert_eq!(sid.len(), 32);
        assert!(sid.chars().all(|c| c.is_ascii_hexdigit()));
        let toks = v["files"].clone();
        assert_eq!(tok(&toks, "f1").len(), 32);
        assert_ne!(tok(&toks, "f1"), tok(&toks, "f2"));

        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 200);
        let chunks = vec![big[..1000].to_vec(), big[1000..200_000].to_vec(), big[200_000..].to_vec()];
        assert_eq!(h.upload(None, &sid, "f2", tok(&toks, "f2"), B::Chunked(chunks)).await, 200);

        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["2", "0", "", &h.dir_s(), "0"]);
        assert!(h.seen.iter().any(|f| f.ty == LS_PROGRESS), "no PROGRESS");
        assert_eq!(std::fs::read(h.dir.join("x.txt")).unwrap(), b"hello");
        assert_eq!(std::fs::read(h.dir.join("Album/01.flac")).unwrap(), big);
        assert_eq!(tree(&h.dir), vec!["Album/01.flac", "x.txt"]);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn prepare_declined() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 5, serde_json::json!({}))]);
        let addr = h.addr;
        let t = tokio::spawn(async move {
            request(addr, None, "POST", &format!("{V2}/prepare-upload"), B::Fixed(body.into_bytes())).await
        });
        let offer = h.next(LS_OFFER).await;
        h.ctx.frame(Frame { ty: LS_ERR, id: offer.id, payload: b"declined".to_vec() });
        assert_eq!(t.await.unwrap().0, 403);
        // Free again.
        let body = prepare(&[("f1", "x.txt", 5, serde_json::json!({}))]);
        let (_sid, _) = h.accept(body).await;
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn prepare_busy() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 5, serde_json::json!({}))]);
        let (addr, b2) = (h.addr, body.clone());
        let t = tokio::spawn(async move {
            request(addr, None, "POST", &format!("{V2}/prepare-upload"), B::Fixed(b2.into_bytes())).await
        });
        let offer = h.next(LS_OFFER).await;
        let (code, _) =
            request(h.addr, None, "POST", &format!("{V2}/prepare-upload"), B::Fixed(body.clone().into_bytes())).await;
        assert_eq!(code, 409);
        h.reply_ok(offer.id);
        assert_eq!(t.await.unwrap().0, 200);
        // A session runs: still busy.
        let (code, _) =
            request(h.addr, None, "POST", &format!("{V2}/prepare-upload"), B::Fixed(body.into_bytes())).await;
        assert_eq!(code, 409);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn upload_bad_token() {
        let mut h = start().await;
        let (sid, toks) = h.accept(prepare(&[("f1", "x.txt", 5, serde_json::json!({}))])).await;
        assert_eq!(h.upload(None, &sid, "f1", "0123", B::Fixed(b"hello".to_vec())).await, 403);
        assert_eq!(h.upload(None, "nope", "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 403);
        assert_eq!(h.upload(None, &sid, "f9", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 403);
        let (code, _) = request(h.addr, None, "POST", &format!("{V2}/upload?sessionId={sid}"), B::None).await;
        assert_eq!(code, 400);
        assert!(!h.dir.join("x.txt").exists());
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn upload_wrong_ip() {
        let mut h = start().await;
        let (sid, toks) = h.accept(prepare(&[("f1", "x.txt", 5, serde_json::json!({}))])).await;
        let from = Some(Ipv4Addr::new(127, 0, 0, 2));
        assert_eq!(h.upload(from, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 403);
        assert!(!h.dir.join("x.txt").exists());
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn upload_twice() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 5, serde_json::json!({})), ("f2", "y.txt", 5, serde_json::json!({}))]);
        let (sid, toks) = h.accept(body).await;
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 200);
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 409);
        assert_eq!(tree(&h.dir), vec!["x.txt"]);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn upload_sha_mismatch() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 5, serde_json::json!({"sha256": sha(b"other")}))]);
        let (sid, toks) = h.accept(body).await;
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 422);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["0", "1", "", &h.dir_s(), "0"]);
        assert!(tree(&h.dir).is_empty(), "{:?}", tree(&h.dir));
    }

    // Also the OK without a mode (as r1player sent it before the mode): Keep both.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn upload_merges_existing_folder() {
        let mut h = start().await;
        std::fs::create_dir_all(h.dir.join("Album")).unwrap();
        std::fs::write(h.dir.join("Album/01.flac"), b"old").unwrap();
        let (sid, toks) = h.accept(prepare(&[("f1", "Album/01.flac", 3, serde_json::json!({}))])).await;
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"new".to_vec())).await, 200);
        h.next(LS_DONE).await;
        assert_eq!(tree(&h.dir), vec!["Album/01 (1).flac", "Album/01.flac"]);
        assert_eq!(std::fs::read(h.dir.join("Album/01.flac")).unwrap(), b"old");
        assert_eq!(std::fs::read(h.dir.join("Album/01 (1).flac")).unwrap(), b"new");
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn existing_keep_numbers() {
        let mut h = start().await;
        std::fs::write(h.dir.join("a.txt"), b"old").unwrap();
        let (code, sid, toks) = h.accept_mode(prepare(&[("f1", "a.txt", 3, serde_json::json!({}))]), "keep").await;
        assert_eq!(code, 200);
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"new".to_vec())).await, 200);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["1", "0", "", &h.dir_s(), "0"]);
        assert_eq!(tree(&h.dir), vec!["a (1).txt", "a.txt"]);
        assert_eq!(std::fs::read(h.dir.join("a.txt")).unwrap(), b"old");
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn existing_skip_omits_tokens() {
        let mut h = start().await;
        std::fs::create_dir_all(h.dir.join("Album")).unwrap();
        std::fs::write(h.dir.join("Album/01.flac"), b"old").unwrap();
        let none = serde_json::json!({});
        let body = prepare(&[("f1", "Album/01.flac", 3, none.clone()), ("f2", "Album/02.flac", 3, none)]);
        let (code, sid, toks) = h.accept_mode(body, "skip").await;
        assert_eq!(code, 200);
        assert_eq!(toks.as_object().unwrap().keys().collect::<Vec<_>>(), vec!["f2"]);
        assert_eq!(h.upload(None, &sid, "f1", "x", B::Fixed(b"new".to_vec())).await, 403);
        assert_eq!(h.upload(None, &sid, "f2", tok(&toks, "f2"), B::Fixed(b"two".to_vec())).await, 200);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["1", "0", "", &h.dir_s(), "1"]);
        // PROGRESS counts only the file accepted.
        let p = h.seen.iter().rev().find(|f| f.ty == LS_PROGRESS).expect("no PROGRESS");
        assert_eq!(fields(&p.payload)[..4], ["1", "1", "3", "3"]);
        assert_eq!(tree(&h.dir), vec!["Album/01.flac", "Album/02.flac"]);
        assert_eq!(std::fs::read(h.dir.join("Album/01.flac")).unwrap(), b"old");
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn existing_skip_all_204() {
        let mut h = start().await;
        std::fs::write(h.dir.join("a.txt"), b"old").unwrap();
        std::fs::create_dir(h.dir.join("b.txt")).unwrap(); // a folder of that name counts too
        let body = prepare(&[("f1", "a.txt", 3, serde_json::json!({})), ("f2", "b.txt", 3, serde_json::json!({}))]);
        let (code, _, _) = h.accept_mode(body, "skip").await;
        assert_eq!(code, 204);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["0", "0", "", &h.dir_s(), "2"]);
        assert_eq!(std::fs::read(h.dir.join("a.txt")).unwrap(), b"old");
        // Free again at once.
        let (code, _, _) = h.accept_mode(prepare(&[("f1", "c.txt", 3, serde_json::json!({}))]), "skip").await;
        assert_eq!(code, 200);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn existing_replace_overwrites() {
        let mut h = start().await;
        std::fs::write(h.dir.join("a.txt"), b"old, longer").unwrap();
        let (code, sid, toks) = h.accept_mode(prepare(&[("f1", "a.txt", 3, serde_json::json!({}))]), "replace").await;
        assert_eq!(code, 200);
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"new".to_vec())).await, 200);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["1", "0", "", &h.dir_s(), "0"]);
        assert_eq!(tree(&h.dir), vec!["a.txt"]);
        assert_eq!(std::fs::read(h.dir.join("a.txt")).unwrap(), b"new");
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn existing_replace_cancel_keeps_old() {
        let mut h = start().await;
        std::fs::write(h.dir.join("a.txt"), b"old").unwrap();
        let (_, sid, toks) =
            h.accept_mode(prepare(&[("f1", "a.txt", 1000, serde_json::json!({}))]), "replace").await;
        let _s = partial(&h, &sid, "f1", tok(&toks, "f1"), 1000, 100).await;
        wait_for(&h.dir.join(".a.txt.part")).await;
        h.ctx.frame(Frame { ty: LS_CANCEL, id: 0, payload: Vec::new() });
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["0", "1", "cancelled", &h.dir_s(), "0"]);
        assert_eq!(tree(&h.dir), vec!["a.txt"]);
        assert_eq!(std::fs::read(h.dir.join("a.txt")).unwrap(), b"old");
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn existing_replace_folder_keeps_both() {
        let mut h = start().await;
        std::fs::create_dir(h.dir.join("a.txt")).unwrap();
        let (_, sid, toks) = h.accept_mode(prepare(&[("f1", "a.txt", 3, serde_json::json!({}))]), "replace").await;
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"new".to_vec())).await, 200);
        h.next(LS_DONE).await;
        assert!(h.dir.join("a.txt").is_dir());
        assert_eq!(std::fs::read(h.dir.join("a (1).txt")).unwrap(), b"new");
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn upload_body_error_deletes_part() {
        let mut h = start().await;
        let (sid, toks) = h.accept(prepare(&[("f1", "x.txt", 1000, serde_json::json!({}))])).await;
        let s = partial(&h, &sid, "f1", tok(&toks, "f1"), 1000, 100).await;
        wait_for(&h.dir.join(".x.txt.part")).await;
        drop(s);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["0", "1", "", &h.dir_s(), "0"]);
        assert!(tree(&h.dir).is_empty(), "{:?}", tree(&h.dir));
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn sender_cancel() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 1000, serde_json::json!({})), ("f2", "y.txt", 5, serde_json::json!({}))]);
        let (sid, toks) = h.accept(body).await;
        let mut s = partial(&h, &sid, "f1", tok(&toks, "f1"), 1000, 100).await;
        wait_for(&h.dir.join(".x.txt.part")).await;
        let (code, _) = request(h.addr, None, "POST", &format!("{V2}/cancel?sessionId={sid}"), B::None).await;
        assert_eq!(code, 200);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["0", "2", "sender_cancelled", &h.dir_s(), "0"]);
        assert!(tree(&h.dir).is_empty(), "{:?}", tree(&h.dir));
        let _ = read_response(&mut s).await;
        // The session is over: its tokens no longer work.
        assert_eq!(h.upload(None, &sid, "f2", tok(&toks, "f2"), B::Fixed(b"hello".to_vec())).await, 403);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn user_cancel() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 1000, serde_json::json!({})), ("f2", "y.txt", 5, serde_json::json!({}))]);
        let (sid, toks) = h.accept(body).await;
        assert_eq!(h.upload(None, &sid, "f2", tok(&toks, "f2"), B::Fixed(b"hello".to_vec())).await, 200);
        let _s = partial(&h, &sid, "f1", tok(&toks, "f1"), 1000, 100).await;
        wait_for(&h.dir.join(".x.txt.part")).await;
        h.ctx.frame(Frame { ty: LS_CANCEL, id: 0, payload: Vec::new() });
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["1", "1", "cancelled", &h.dir_s(), "0"]);
        assert_eq!(tree(&h.dir), vec!["y.txt"]);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn channel_closed_deletes_parts() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 1000, serde_json::json!({})), ("f2", "y.txt", 5, serde_json::json!({}))]);
        let (sid, toks) = h.accept(body).await;
        let _s = partial(&h, &sid, "f1", tok(&toks, "f1"), 1000, 100).await;
        wait_for(&h.dir.join(".x.txt.part")).await;
        let ctx = h.ctx.clone();
        assert!(tokio::task::spawn_blocking(move || ctx.close(Duration::from_millis(1500))).await.unwrap());
        assert_eq!(tree(&h.dir), Vec::<String>::new());
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["0", "2", "cancelled", &h.dir_s(), "0"]);
        // Nothing running: at once.
        let ctx = h.ctx.clone();
        assert!(tokio::task::spawn_blocking(move || ctx.close(Duration::ZERO)).await.unwrap());
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn idle_timeout_ends_session() {
        let mut h = start_idle(Duration::from_millis(200)).await;
        let body = prepare(&[("f1", "x.txt", 5, serde_json::json!({})), ("f2", "y.txt", 5, serde_json::json!({}))]);
        let (sid, toks) = h.accept(body).await;
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["0", "2", "timeout", &h.dir_s(), "0"]);
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 403);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn offer_gone_on_disconnect() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 5, serde_json::json!({}))]);
        let mut s = connect(h.addr, None).await;
        let mut req = head("POST", &format!("{V2}/prepare-upload"), &format!("Content-Length: {}\r\n", body.len()));
        req.extend(body.as_bytes());
        s.write_all(&req).await.unwrap();
        let offer = h.next(LS_OFFER).await;
        drop(s);
        let gone = h.next(LS_GONE).await;
        assert_eq!(gone.payload, offer.id.to_string().into_bytes());
        // A late Accept for it is ignored; the next offer goes through.
        h.reply_ok(offer.id);
        let (sid, _) = h.accept(body).await;
        assert_eq!(sid.len(), 32);
        assert!(!h.seen.iter().any(|f| f.ty == LS_DONE), "{:?}", h.seen);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn json_too_large() {
        let h = start().await;
        let mut s = connect(h.addr, None).await;
        let extra = "Content-Type: application/json\r\nContent-Length: 1100000\r\n";
        s.write_all(&head("POST", &format!("{V2}/prepare-upload"), extra)).await.unwrap();
        assert_eq!(read_response(&mut s).await.0, 413);
        // A body without a length (chunked) over the cap too. (Not over a socket: the server answers before the
        // rest arrives and the close resets the connection under the client.)
        let turns = tokio::sync::Semaphore::new(JSON_AT_ONCE);
        let big = http_body_util::Full::new(Bytes::from(vec![b' '; JSON_MAX + 1]));
        let r = read_json::<serde_json::Value, _>(&turns, JSON_TIME, &HeaderMap::new(), big).await;
        assert_eq!(r.unwrap_err(), StatusCode::PAYLOAD_TOO_LARGE);
        let ok = http_body_util::Full::new(Bytes::from_static(b" {} "));
        assert!(read_json::<serde_json::Value, _>(&turns, JSON_TIME, &HeaderMap::new(), ok).await.is_ok());
    }

    #[tokio::test]
    async fn json_slow_body_times_out() {
        // A body that never ends: 408 at the limit, its turn given back.
        let turns = tokio::sync::Semaphore::new(1);
        let never = http_body_util::StreamBody::new(futures_util::stream::pending::<
            Result<hyper::body::Frame<Bytes>, std::convert::Infallible>,
        >());
        let t = std::time::Instant::now();
        let r = read_json::<serde_json::Value, _>(&turns, Duration::from_millis(200), &HeaderMap::new(), never).await;
        assert_eq!(r.unwrap_err(), StatusCode::REQUEST_TIMEOUT);
        assert!(t.elapsed() < Duration::from_secs(2));
        assert_eq!(turns.available_permits(), 1);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn connections_capped() {
        let h = start().await;
        // CONNECTIONS_MAX connections that send nothing hold every slot: the next waits in the listen queue.
        let mut idle = Vec::new();
        for _ in 0..CONNECTIONS_MAX {
            idle.push(connect(h.addr, None).await);
        }
        tokio::time::sleep(Duration::from_millis(100)).await;
        let addr = h.addr;
        let t = tokio::spawn(async move { request(addr, None, "GET", &format!("{V2}/info"), B::None).await });
        tokio::time::sleep(Duration::from_millis(300)).await;
        assert!(!t.is_finished(), "served past the cap");
        drop(idle.pop()); // one goes: the waiting one is served
        let (code, _) = tokio::time::timeout(WAIT, t).await.expect("never served").unwrap();
        assert_eq!(code, 200);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn idle_keep_alive_closed() {
        // A kept-alive connection left idle after its answer gives its slot back at the head time.
        let (tx, _rx) = Out::new(OUT_CAP);
        let ctx = Arc::new(Ctx::new(Info::r1("HiBy R1", &"0".repeat(32), 53317), tx, Duration::from_secs(60)));
        let l = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = l.local_addr().unwrap();
        tokio::spawn(serve_with(l, ctx, Duration::from_millis(300)));
        let mut s = connect(addr, None).await;
        s.write_all(format!("GET {V2}/info HTTP/1.1\r\nHost: r1\r\n\r\n").as_bytes()).await.unwrap();
        let mut got = Vec::new();
        let t = std::time::Instant::now();
        tokio::time::timeout(WAIT, s.read_to_end(&mut got)).await.expect("kept open").unwrap();
        assert!(got.starts_with(b"HTTP/1.1 200"), "{}", String::from_utf8_lossy(&got));
        assert!(t.elapsed() < Duration::from_secs(3), "{:?}", t.elapsed());
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn upload_over_declared_size_fails() {
        let mut h = start().await;
        let body = prepare(&[("f1", "x.txt", 5, serde_json::json!({})), ("f2", "y.txt", 3, serde_json::json!({}))]);
        let (sid, toks) = h.accept(body).await;
        // Declared 5 bytes, sent 6 (a length given) and many more (chunked, no length): the file fails, no part stays.
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello!".to_vec())).await, 413);
        let chunks = (0..64).map(|_| vec![b'z'; 1024]).collect();
        assert_eq!(h.upload(None, &sid, "f2", tok(&toks, "f2"), B::Chunked(chunks)).await, 413);
        let d = h.next(LS_DONE).await;
        assert_eq!(fields(&d.payload)[..2], ["0", "2"]);
        assert_eq!(tree(&h.dir), Vec::<String>::new());
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn names_never_hidden() {
        // The app's state folder at the card's root (the LocalSend folder may be the root): never written into.
        let mut h = start().await;
        std::fs::create_dir_all(h.dir.join(".r1player")).unwrap();
        std::fs::write(h.dir.join(".r1player/user.db"), b"mine").unwrap();
        let body = prepare(&[("f1", ".r1player/user.db", 5, serde_json::json!({}))]);
        let (code, sid, toks) = h.accept_mode(body, "replace").await;
        assert_eq!(code, 200);
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 200);
        assert_eq!(std::fs::read(h.dir.join(".r1player/user.db")).unwrap(), b"mine");
        assert_eq!(tree(&h.dir), vec![".r1player/user.db", "_r1player/user.db"]);
    }

    #[test]
    fn query_decodes() {
        let q = query(Some("sessionId=ab&fileId=a%2Fb+c&token=&x"));
        assert_eq!(q["sessionId"], "ab");
        assert_eq!(q["fileId"], "a/b c");
        assert_eq!(q["token"], "");
        assert_eq!(q["x"], "");
        assert_eq!(percent_decode("100%"), "100%");
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn unknown_route() {
        let h = start().await;
        for (m, p) in [
            ("GET", "/"),
            ("GET", "/api/localsend/v2/nope"),
            ("POST", "/api/localsend/v2/info"),
            ("GET", "/api/localsend/v2/upload"),
        ] {
            assert_eq!(request(h.addr, None, m, p, B::None).await.0, 404, "{m} {p}");
        }
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn leftover_parts_only_where_written() {
        let mut h = start().await;
        for d in ["Album", "Other"] {
            std::fs::create_dir_all(h.dir.join(d)).unwrap();
            std::fs::write(h.dir.join(d).join(".old.flac.part"), b"x").unwrap();
        }
        std::fs::write(h.dir.join(".top.part"), b"x").unwrap();
        let (_sid, _) = h.accept(prepare(&[("f1", "Album/01.flac", 3, serde_json::json!({}))])).await;
        assert_eq!(tree(&h.dir), vec!["Other/.old.flac.part"]);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn parallel_same_name() {
        let mut h = start().await;
        let body = prepare(&[("f1", "a.flac", 10, serde_json::json!({})), ("f2", "a.flac", 5, serde_json::json!({}))]);
        let (sid, toks) = h.accept(body).await;
        let mut s = partial(&h, &sid, "f1", tok(&toks, "f1"), 10, 5).await;
        wait_for(&h.dir.join(".a.flac.part")).await;
        assert_eq!(h.upload(None, &sid, "f2", tok(&toks, "f2"), B::Fixed(b"bbbbb".to_vec())).await, 200);
        s.write_all(b"zzzzz").await.unwrap();
        assert_eq!(read_response(&mut s).await.0, 200);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["2", "0", "", &h.dir_s(), "0"]);
        assert_eq!(tree(&h.dir), vec!["a (1).flac", "a.flac"]);
        assert_eq!(std::fs::read(h.dir.join("a.flac")).unwrap(), b"zzzzzzzzzz");
        assert_eq!(std::fs::read(h.dir.join("a (1).flac")).unwrap(), b"bbbbb");
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn slow_sender_not_timed_out() {
        // Small frames, slower than the idle limit in total but never idle that long.
        let mut h = start_idle(Duration::from_millis(300)).await;
        let (sid, toks) = h.accept(prepare(&[("f1", "x.txt", 10, serde_json::json!({}))])).await;
        let mut s = partial(&h, &sid, "f1", tok(&toks, "f1"), 10, 1).await;
        for _ in 0..9 {
            tokio::time::sleep(Duration::from_millis(100)).await;
            s.write_all(b"z").await.unwrap();
        }
        assert_eq!(read_response(&mut s).await.0, 200);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["1", "0", "", &h.dir_s(), "0"]);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn progress_counts_failed_files() {
        let mut h = start().await;
        let body = prepare(&[
            ("f1", "x.txt", 5, serde_json::json!({"sha256": sha(b"other")})),
            ("f2", "y.txt", 5, serde_json::json!({})),
        ]);
        let (sid, toks) = h.accept(body).await;
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 422);
        let p = loop {
            let p = h.next(LS_PROGRESS).await;
            if fields(&p.payload)[0] != "0" {
                break p;
            }
        };
        assert_eq!(fields(&p.payload)[..2], ["1", "2"]);
        assert_eq!(fields(&p.payload)[5], "0"); // settled, not received
        assert_eq!(h.upload(None, &sid, "f2", tok(&toks, "f2"), B::Fixed(b"hello".to_vec())).await, 200);
        let done = h.next(LS_DONE).await;
        assert_eq!(fields(&done.payload), vec!["1", "1", "", &h.dir_s(), "0"]);
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn mtime_set() {
        let mut h = start().await;
        let meta = serde_json::json!({"metadata": {"modified": "2024-05-01T10:00:00Z", "accessed": null}});
        let (sid, toks) = h.accept(prepare(&[("f1", "x.txt", 5, meta)])).await;
        assert_eq!(h.upload(None, &sid, "f1", tok(&toks, "f1"), B::Fixed(b"hello".to_vec())).await, 200);
        h.next(LS_DONE).await;
        let m = std::fs::metadata(h.dir.join("x.txt")).unwrap().modified().unwrap();
        assert_eq!(m.duration_since(std::time::UNIX_EPOCH).unwrap().as_secs(), 1714557600);
    }
}
