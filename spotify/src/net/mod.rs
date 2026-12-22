//! r1net's jobs and what they share: the HTTP client with its limits, the errors and the done line.
pub mod feed;
pub mod get;
pub mod job;
pub mod lastfm;
pub mod opml;
pub mod out;
pub mod radio;
pub mod search;
pub mod tlsdates;
pub mod update;

use bytes::Bytes;
use http_body_util::{BodyExt, Full};
use hyper::body::Incoming;
use hyper::{Request, Response, StatusCode};
use hyper_rustls::HttpsConnector;
use hyper_util::client::legacy::connect::HttpConnector;
use hyper_util::client::legacy::Client;
use hyper_util::rt::TokioExecutor;
use std::sync::Arc;
use std::time::Duration;
use tokio_rustls::rustls;
use url::Url;

pub use tlsdates::cert_dates;

/// The time to connect to a server.
pub const CONNECT: Duration = Duration::from_secs(15);
/// The time without data (or without an answer) after which a fetch fails.
pub const STALL: Duration = Duration::from_secs(60);
/// The longest a whole fetch or post takes, answer and body (`deadline` after it): a server trickling bytes just
/// inside the stall time would otherwise hold a feed, search or Last.fm job, and the app's queue behind it, for hours.
pub const DEADLINE: Duration = Duration::from_secs(90);
/// The redirects followed: podcast audio passes through chains of tracking redirects (8 seen on a real show:
/// podtrac, pdst.fm, vpixl, mgln.ai, pscrb.fm, arttrk, claritaspod, megaphone), so as many as a browser follows.
pub const MAX_REDIRECTS: u32 = 20;
/// The largest feed (or search answer) read.
pub const FEED_MAX: u64 = 10 << 20;
/// The largest OPML file read.
pub const OPML_MAX: u64 = 1 << 20;
/// The deepest XML nesting read (feeds and OPML): a feed is about 5 deep (rss, channel, item, media:group,
/// media:content), an OPML file a few folders more. Each open element costs memory (its name, here and in
/// quick-xml's end-name check), so a pathological file is refused rather than read.
pub const MAX_DEPTH: usize = 32;

const USER_AGENT: &str = "koto/0.9";

/// A job's failure: its line is `{"error":<code>,"detail":<text>}`.
#[derive(Debug, PartialEq)]
pub enum Error {
    Network(String),
    /// The server's certificate refused for its dates (not valid yet, or expired) at this device's time, which may be
    /// wrong: the R1's clock before ntpdate set it. The app tries again once the clock is set.
    Clock(String),
    Http(u16),
    BadFeed(String),
    /// Over the limit, in bytes.
    TooBig(u64),
    Stalled,
    /// The whole job took longer than its limit, in seconds.
    Deadline(u64),
    Scheme(String),
    /// A station's answer that is no audio the player decodes.
    Format(String),
    Io(String),
    Usage(String),
    /// Last.fm's `<error>`: its code and message.
    LastFm { code: u32, message: String },
    /// No API key and secret in this build (or the environment).
    NoKey,
    /// An update that is not signed with koto's key, or an image that is not the signed one.
    Signature(String),
}

impl Error {
    pub fn code(&self) -> String {
        match self {
            Error::Network(_) => "network".into(),
            Error::Clock(_) => "clock".into(),
            Error::Http(s) => format!("http-{s}"),
            Error::BadFeed(_) => "bad-feed".into(),
            Error::TooBig(_) => "too-big".into(),
            Error::Stalled => "stalled".into(),
            Error::Deadline(_) => "deadline".into(),
            Error::Scheme(_) => "scheme".into(),
            Error::Format(_) => "format".into(),
            Error::Io(_) => "io".into(),
            Error::Usage(_) => "usage".into(),
            Error::LastFm { .. } => "lastfm".into(),
            Error::NoKey => "no_key".into(),
            Error::Signature(_) => "signature".into(),
        }
    }

    pub fn detail(&self) -> String {
        match self {
            Error::Network(d) | Error::Clock(d) | Error::BadFeed(d) | Error::Scheme(d) | Error::Format(d) | Error::Io(d) | Error::Usage(d) | Error::Signature(d) => d.clone(),
            Error::Http(s) => {
                StatusCode::from_u16(*s).ok().and_then(|s| s.canonical_reason()).unwrap_or("").to_string()
            }
            Error::TooBig(max) if *max >= 1 << 20 => format!("over {} MB", max >> 20),
            Error::TooBig(max) => format!("over {max} bytes"),
            Error::Stalled => "no data for too long".into(),
            Error::Deadline(s) => format!("not done in {s} s"),
            Error::LastFm { code, message } => format!("{code}: {message}"),
            Error::NoKey => "no Last.fm key in this build".into(),
        }
    }
}

impl From<std::io::Error> for Error {
    fn from(e: std::io::Error) -> Error {
        Error::Io(e.to_string())
    }
}

/// A job's success: the last line, `{"done":true,...}`.
#[derive(Debug, PartialEq)]
pub enum Done {
    Count(usize),
    Size(u64),
    /// Ended without a last line (radio-play: the app closed the audio pipe).
    Quiet,
}

/// An http or https address, its fragment dropped; anything else is refused.
pub fn check_url(s: &str) -> Result<Url, Error> {
    let mut url = Url::parse(s).map_err(|e| Error::Scheme(format!("{s}: {e}")))?;
    url.set_fragment(None);
    match url.scheme() {
        "http" | "https" if url.host().is_some() => Ok(url),
        _ => Err(Error::Scheme(format!("{s}: not http or https"))),
    }
}

/// An error and the errors under it, as one line.
fn chain(e: &dyn std::error::Error) -> String {
    let mut s = e.to_string();
    let mut src = e.source();
    while let Some(e) = src {
        s += &format!(": {e}");
        src = e.source();
    }
    s
}

/// A request or a connection that failed: `clock` when a certificate's dates were refused (cert_dates), else `network`.
pub fn failed(e: &(dyn std::error::Error + 'static), what: String) -> Error {
    if cert_dates(e) {
        Error::Clock(what)
    } else {
        Error::Network(what)
    }
}

/// The TLS client settings of every job (the HTTP client's and radio-play's): ring, the built-in webpki roots, and in
/// host builds only, the test roots of the PEM file `R1NET_TEST_ROOTS` names (the host checks' HTTPS servers).
pub fn tls_config() -> rustls::ClientConfig {
    let mut roots = rustls::RootCertStore { roots: webpki_roots::TLS_SERVER_ROOTS.to_vec() };
    test_roots(&mut roots);
    config_with(roots)
}

fn config_with(roots: rustls::RootCertStore) -> rustls::ClientConfig {
    rustls::ClientConfig::builder_with_provider(Arc::new(rustls::crypto::ring::default_provider()))
        .with_safe_default_protocol_versions()
        .expect("ring supports the default protocol versions")
        .with_root_certificates(roots)
        .with_no_client_auth()
}

/// The certificates of a PEM file's text, added to `roots` (any that does not parse is left out). Host builds and tests.
#[cfg_attr(target_arch = "mips", allow(dead_code))]
pub fn add_pem(roots: &mut rustls::RootCertStore, pem: &[u8]) {
    use rustls::pki_types::{pem::PemObject, CertificateDer};
    for c in CertificateDer::pem_slice_iter(pem).flatten() {
        let _ = roots.add(c);
    }
}

#[cfg(not(target_arch = "mips"))]
fn test_roots(roots: &mut rustls::RootCertStore) {
    if let Some(pem) = std::env::var_os("R1NET_TEST_ROOTS").and_then(|p| std::fs::read(p).ok()) {
        add_pem(roots, &pem);
    }
}

/// The R1's build trusts the built-in roots only.
#[cfg(target_arch = "mips")]
fn test_roots(_: &mut rustls::RootCertStore) {}

/// The HTTP client: rustls (tls_config), the connect time, the stall time and fetch's and post's deadline.
pub struct Net {
    client: Client<HttpsConnector<HttpConnector>, Full<Bytes>>,
    /// radio-play's TLS, the same settings as the client's.
    pub tls: Arc<rustls::ClientConfig>,
    pub stall: Duration,
    pub deadline: Duration,
    /// get refuses an http address, a redirect to one included (the updates).
    pub https_only: bool,
    /// The User-Agent get and post send.
    pub agent: &'static str,
}

impl Net {
    pub fn new() -> Net {
        Net::with_tls(tls_config())
    }

    pub fn with_tls(tls: rustls::ClientConfig) -> Net {
        let mut http = HttpConnector::new();
        http.enforce_http(false);
        http.set_connect_timeout(Some(CONNECT));
        let https = hyper_rustls::HttpsConnectorBuilder::new()
            .with_tls_config(tls.clone())
            .https_or_http()
            .enable_http1()
            .wrap_connector(http);
        Net {
            client: Client::builder(TokioExecutor::new()).build(https),
            tls: Arc::new(tls),
            stall: STALL,
            deadline: DEADLINE,
            https_only: false,
            agent: USER_AGENT,
        }
    }

    /// GET `url` (from byte `from` when given), following up to MAX_REDIRECTS redirects. Answers a 2xx response;
    /// any other status is `http-<status>`.
    pub async fn get(&self, url: &str, from: Option<u64>) -> Result<Response<Incoming>, Error> {
        let mut url = check_url(url)?;
        let mut redirects = 0;
        loop {
            if self.https_only && url.scheme() != "https" {
                return Err(Error::Scheme(format!("{url}: not https")));
            }
            let mut req = Request::get(url.as_str()).header("user-agent", self.agent);
            if let Some(n) = from {
                req = req.header("range", format!("bytes={n}-"));
            }
            let req = req.body(Full::default()).map_err(|e| Error::Scheme(format!("{url}: {e}")))?;
            let resp = tokio::time::timeout(self.stall, self.client.request(req))
                .await
                .map_err(|_| Error::Stalled)?
                .map_err(|e| failed(&e, chain(&e)))?;
            let status = resp.status();
            if status.is_success() {
                return Ok(resp);
            }
            let location = resp.headers().get("location").and_then(|v| v.to_str().ok());
            match location {
                Some(to) if status.is_redirection() => {
                    if redirects == MAX_REDIRECTS {
                        return Err(Error::Network(format!("more than {MAX_REDIRECTS} redirects")));
                    }
                    redirects += 1;
                    let next = url.join(to).map_err(|e| Error::Network(format!("redirect to {to}: {e}")))?;
                    url = check_url(next.as_str())?;
                }
                _ => return Err(Error::Http(status.as_u16())),
            }
        }
    }

    /// The body's next piece of data, None at its end; `stalled` after `stall` without any.
    pub async fn data(&self, body: &mut Incoming) -> Result<Option<Bytes>, Error> {
        loop {
            match tokio::time::timeout(self.stall, body.frame()).await {
                Err(_) => return Err(Error::Stalled),
                Ok(None) => return Ok(None),
                Ok(Some(Err(e))) => return Err(Error::Network(chain(&e))),
                Ok(Some(Ok(frame))) => {
                    if let Ok(data) = frame.into_data() {
                        return Ok(Some(data));
                    }
                }
            }
        }
    }

    /// GET `url` whole, refused (`too-big`) over FEED_MAX bytes, and (`deadline`) when not done within `deadline`.
    pub async fn fetch(&self, url: &str) -> Result<Vec<u8>, Error> {
        self.within(async {
            let resp = self.get(url, None).await?;
            self.read_all(resp).await
        })
        .await
    }

    /// `job`, or `deadline` when it is not done within `self.deadline`.
    async fn within<T>(&self, job: impl std::future::Future<Output = Result<T, Error>>) -> Result<T, Error> {
        tokio::time::timeout(self.deadline, job).await.unwrap_or(Err(Error::Deadline(self.deadline.as_secs())))
    }

    /// POST `body` (a form) to `url`; answers the status and the body, whatever the status. Redirects are not
    /// followed: a 3xx is `network`. The body is refused (`too-big`) over FEED_MAX bytes; the whole post (`deadline`)
    /// after `deadline`.
    pub async fn post(&self, url: &str, body: String) -> Result<(StatusCode, Vec<u8>), Error> {
        self.within(self.post_once(url, body)).await
    }

    async fn post_once(&self, url: &str, body: String) -> Result<(StatusCode, Vec<u8>), Error> {
        let url = check_url(url)?;
        let req = Request::post(url.as_str())
            .header("user-agent", self.agent)
            .header("content-type", "application/x-www-form-urlencoded")
            .body(Full::new(Bytes::from(body)))
            .map_err(|e| Error::Scheme(format!("{url}: {e}")))?;
        self.answer(req).await
    }

    /// GET `url` with an Authorization header; answers as post does. A redirect is not followed: the token goes to
    /// the address given only.
    pub async fn get_auth(&self, url: &str, authorization: &str) -> Result<(StatusCode, Vec<u8>), Error> {
        self.authenticated(hyper::Method::GET, url, authorization, "", None).await.map(|(status, body, _)| (status, body))
    }

    async fn answer(&self, req: Request<Full<Bytes>>) -> Result<(StatusCode, Vec<u8>), Error> {
        self.answer_tagged(req).await.map(|(status, body, _)| (status, body))
    }

    pub async fn authenticated(&self, method: hyper::Method, url: &str, auth: &str, form: &str, tag: Option<&str>) -> Result<(StatusCode, Vec<u8>, Option<String>), Error> {
        let mut req = Request::builder().method(method).uri(check_url(url)?.as_str())
            .header("user-agent", self.agent).header("authorization", auth);
        if let Some(tag) = tag {
            req = req.header("if-none-match", tag);
        }
        if !form.is_empty() {
            req = req.header("content-type", "application/x-www-form-urlencoded");
        }
        let req = req.body(Full::new(Bytes::copy_from_slice(form.as_bytes()))).map_err(|_| Error::Scheme("not a request".into()))?;
        self.within(self.answer_tagged(req)).await
    }

    async fn answer_tagged(&self, req: Request<Full<Bytes>>) -> Result<(StatusCode, Vec<u8>, Option<String>), Error> {
        let resp = tokio::time::timeout(self.stall, self.client.request(req))
            .await
            .map_err(|_| Error::Stalled)?
            .map_err(|e| failed(&e, chain(&e)))?;
        let status = resp.status();
        if status.is_redirection() {
            return Err(Error::Network(format!("redirected ({status})")));
        }
        let tag = resp.headers().get("etag").and_then(|v| v.to_str().ok()).map(str::to_owned);
        Ok((status, self.read_all(resp).await?, tag))
    }

    /// The response's body whole, refused (`too-big`) over FEED_MAX bytes.
    async fn read_all(&self, mut resp: Response<Incoming>) -> Result<Vec<u8>, Error> {
        let length = content_length(&resp).unwrap_or(0);
        if length > FEED_MAX {
            return Err(Error::TooBig(FEED_MAX));
        }
        // Room for the given length at once: growing by doubling would copy, and briefly hold, up to twice the feed.
        let mut all = Vec::with_capacity(length as usize);
        while let Some(data) = self.data(resp.body_mut()).await? {
            if (all.len() + data.len()) as u64 > FEED_MAX {
                return Err(Error::TooBig(FEED_MAX));
            }
            all.extend_from_slice(&data);
        }
        Ok(all)
    }
}

/// The response's Content-Length, when it gives one.
pub fn content_length(resp: &Response<Incoming>) -> Option<u64> {
    resp.headers().get("content-length")?.to_str().ok()?.parse().ok()
}

#[cfg(test)]
pub mod testing {
    //! A local HTTP server for the jobs' tests, and an HTTPS one with the certificates of tests/net/tls (made by its
    //! make.py) under a test CA.
    use super::{rustls, Net};
    use bytes::Bytes;
    use futures_util::StreamExt;
    use http_body_util::{combinators::BoxBody, BodyExt, Full, StreamBody};
    use hyper::body::{Frame, Incoming};
    use hyper::{Request, Response};
    use std::convert::Infallible;
    use rustls::pki_types::{pem::PemObject, CertificateDer, PrivateKeyDer};
    use std::future::Future;
    use std::sync::Arc;
    use tokio::io::{AsyncReadExt, AsyncWriteExt};

    pub type Body = BoxBody<Bytes, Infallible>;

    pub fn full(b: impl Into<Bytes>) -> Body {
        Full::new(b.into()).boxed()
    }

    /// A body that sends `b` and then nothing, never ending.
    pub fn stalling(b: impl Into<Bytes>) -> Body {
        let b: Bytes = b.into();
        let first = futures_util::stream::once(async move { Ok::<_, Infallible>(Frame::data(b)) });
        BodyExt::boxed(StreamBody::new(first.chain(futures_util::stream::pending())))
    }

    const TLS: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/net/tls/");

    fn file(name: &str) -> Vec<u8> {
        std::fs::read(format!("{TLS}{name}")).unwrap()
    }

    /// A Net that trusts the test CA as well as the built-in roots.
    pub fn net_trusting_ca() -> Net {
        let mut roots = rustls::RootCertStore { roots: webpki_roots::TLS_SERVER_ROOTS.to_vec() };
        super::add_pem(&mut roots, &file("ca.pem"));
        Net::with_tls(super::config_with(roots))
    }

    /// An HTTPS server on 127.0.0.1 with the certificate `cert` (one of the test files): each connection's handshake,
    /// then "ok" to its request. Answers its base address.
    pub async fn serve_tls(cert: &str) -> String {
        let chain: Vec<CertificateDer<'static>> = CertificateDer::pem_slice_iter(&file(cert)).map(|c| c.unwrap()).collect();
        let key = PrivateKeyDer::from_pem_slice(&file("leaf.key")).unwrap();
        let config = rustls::ServerConfig::builder_with_provider(Arc::new(rustls::crypto::ring::default_provider()))
            .with_safe_default_protocol_versions()
            .unwrap()
            .with_no_client_auth()
            .with_single_cert(chain, key)
            .unwrap();
        let acceptor = tokio_rustls::TlsAcceptor::from(Arc::new(config));
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let base = format!("https://{}", l.local_addr().unwrap());
        tokio::spawn(async move {
            while let Ok((s, _)) = l.accept().await {
                let acceptor = acceptor.clone();
                tokio::spawn(async move {
                    let Ok(mut s) = acceptor.accept(s).await else { return };
                    let mut buf = vec![0u8; 4096];
                    let mut have = 0;
                    while !buf[..have].windows(4).any(|w| w == b"\r\n\r\n") {
                        match s.read(&mut buf[have..]).await {
                            Ok(0) | Err(_) => return,
                            Ok(n) => have += n,
                        }
                    }
                    let _ = s.write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok").await;
                    let _ = s.shutdown().await;
                });
            }
        });
        base
    }

    /// Serves `f` on 127.0.0.1 for the rest of the test; answers the base address (`http://127.0.0.1:<port>`).
    pub async fn serve<F, Fut>(f: F) -> String
    where
        F: Fn(Request<Incoming>) -> Fut + Send + Sync + 'static,
        Fut: Future<Output = Response<Body>> + Send + 'static,
    {
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let base = format!("http://{}", l.local_addr().unwrap());
        let f = Arc::new(f);
        tokio::spawn(async move {
            while let Ok((s, _)) = l.accept().await {
                let f = f.clone();
                tokio::spawn(async move {
                    let svc = hyper::service::service_fn(move |r| {
                        let resp = f(r);
                        async move { Ok::<_, Infallible>(resp.await) }
                    });
                    let io = hyper_util::rt::TokioIo::new(s);
                    let _ = hyper::server::conn::http1::Builder::new().serve_connection(io, svc).await;
                });
            }
        });
        base
    }
}

#[cfg(test)]
mod tests {
    //! The clock's class of failure.
    use super::testing::{net_trusting_ca, serve_tls};
    use super::*;
    use rustls::CertificateError as C;

    /// An error with `inner` as its source, as hyper's errors carry the connector's.
    #[derive(Debug)]
    struct Outer(Box<dyn std::error::Error + Send + Sync>);

    impl std::fmt::Display for Outer {
        fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
            f.write_str("client error (Connect)")
        }
    }

    impl std::error::Error for Outer {
        fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
            Some(&*self.0)
        }
    }

    fn wrapped(c: C) -> Outer {
        let io = std::io::Error::new(std::io::ErrorKind::InvalidData, rustls::Error::InvalidCertificate(c));
        Outer(Box::new(io))
    }

    #[test]
    fn net_cert_dates_found_under_an_io_error() {
        let when = rustls::pki_types::UnixTime::since_unix_epoch(Duration::from_secs(0));
        for c in [C::NotValidYet, C::Expired, C::NotValidYetContext { time: when, not_before: when },
                  C::ExpiredContext { time: when, not_after: when }] {
            let what = format!("{c:?}");
            assert!(cert_dates(&wrapped(c)), "{what}");
        }
        // Rustls's own error, not inside an io::Error, counts too.
        assert!(cert_dates(&rustls::Error::InvalidCertificate(C::NotValidYet)));
        for c in [C::UnknownIssuer, C::BadSignature, C::NotValidForName, C::Revoked] {
            let what = format!("{c:?}");
            assert!(!cert_dates(&wrapped(c)), "{what}");
        }
        assert!(!cert_dates(&std::io::Error::new(std::io::ErrorKind::ConnectionRefused, "refused")));
        assert!(!cert_dates(&Outer(Box::new(std::io::Error::other("plain")))));
        assert_eq!(failed(&wrapped(C::Expired), "x".into()), Error::Clock("x".into()));
        assert_eq!(failed(&wrapped(C::UnknownIssuer), "x".into()), Error::Network("x".into()));
        assert_eq!(Error::Clock("x".into()).code(), "clock");
    }

    #[tokio::test]
    async fn net_certificate_not_valid_yet_or_expired_is_the_clock() {
        let net = net_trusting_ca();
        for cert in ["future.pem", "expired.pem"] {
            let base = serve_tls(cert).await;
            let r = net.fetch(&format!("{base}/feed")).await;
            assert!(matches!(&r, Err(Error::Clock(d)) if d.contains("certificate")), "{cert}: {r:?}");
            let r = net.post(&format!("{base}/post"), String::new()).await;
            assert!(matches!(r, Err(Error::Clock(_))), "{cert} (post): {r:?}");
        }
        let base = serve_tls("ok.pem").await;
        assert_eq!(net.fetch(&format!("{base}/feed")).await, Ok(b"ok".to_vec()));
        // Not trusted, in its dates: a real failure. (Out of them it is the clock's all the same: webpki checks the
        // dates first. The app's one retry once the clock is set then fails for real.)
        let base = serve_tls("ok.pem").await;
        let r = Net::new().fetch(&format!("{base}/feed")).await;
        assert!(matches!(&r, Err(Error::Network(d)) if d.contains("UnknownIssuer")), "{r:?}");
    }
}
