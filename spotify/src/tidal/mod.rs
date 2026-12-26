//! r1tidal: the TIDAL helper. It speaks r1spot's protocol on fds 3 and 4 and runs its loop (spot::serve); this
//! module is the service behind it: the account and its tokens here and in signin.rs, the lists and covers in
//! library.rs, a track's file in stream.rs.
//!   r1tidal [--data <dir>] [--quality 1411|320|96]
//! --quality is the first OPEN's (1411: lossless), as r1spot's.
//!
//! `<data>/credentials.json` (0600) holds the refresh token and the account's id, country and name; access tokens
//! are kept in memory only. No token, code or signed URL is ever logged.
//!
//! The OAuth client's id and secret are built in from tidal.key (build.rs). Host builds also take them, and the
//! servers' addresses, from the environment (the host checks' server): R1TIDAL_ID, R1TIDAL_SECRET, R1TIDAL_API,
//! R1TIDAL_AUTH, R1TIDAL_IMAGES.
pub mod library;
pub mod signin;
pub mod stream;

use std::{
    collections::HashMap,
    fs,
    io::Write,
    os::unix::fs::OpenOptionsExt,
    path::{Path, PathBuf},
    sync::Mutex,
    time::{Duration, Instant},
};

use hyper::StatusCode;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use url::form_urlencoded;

use crate::{
    net::{Error, Net},
    proto::ErrCode,
    spot::{self, library::Failure, session::Account, session::Sessions},
};

/// How long a request waits for data before it fails: the app's own READ limit is 10 s.
const STALL: Duration = Duration::from_secs(10);
/// An access token is replaced this long before it ends.
const EARLY: Duration = Duration::from_secs(60);
/// Waits before each try at start-up, in seconds.
const START_DELAYS: [u64; 3] = [0, 2, 5];

pub fn main() {
    let mut data = PathBuf::from("/data/koto/tidal");
    let mut kbps = 1411;
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match (a.as_str(), args.next().as_deref()) {
            ("--data", Some(d)) => data = PathBuf::from(d),
            ("--quality", Some("1411")) => kbps = 1411,
            ("--quality", Some("320")) => kbps = 320,
            ("--quality", Some("96")) => kbps = 96,
            _ => {
                eprintln!("usage: r1tidal [--data <dir>] [--quality 1411|320|96]");
                std::process::exit(2);
            }
        }
    }
    let tidal = Tidal::new(&data, Servers::configured());
    spot::serve("r1tidal", None, Some(tidal), data, kbps);
}

/// The OAuth client and the servers' addresses.
pub struct Servers {
    pub id: String,
    pub secret: String,
    pub api: String,
    pub auth: String,
    pub images: String,
}

impl Servers {
    fn configured() -> Servers {
        let client = crate::credentials::tidal();
        let (id, secret) = client.split_once('\n').unwrap_or_default();
        Servers {
            id: setting("R1TIDAL_ID", id),
            secret: setting("R1TIDAL_SECRET", secret),
            api: setting("R1TIDAL_API", "https://api.tidal.com/v1"),
            auth: setting("R1TIDAL_AUTH", "https://auth.tidal.com/v1/oauth2"),
            images: setting("R1TIDAL_IMAGES", "https://resources.tidal.com/images"),
        }
    }
}

/// `built_in`, or the environment's `name` in host builds.
#[cfg(not(target_arch = "mips"))]
fn setting(name: &str, built_in: &str) -> String {
    std::env::var(name).unwrap_or_else(|_| built_in.to_string())
}

#[cfg(target_arch = "mips")]
fn setting(_: &str, built_in: &str) -> String {
    built_in.to_string()
}

/// What is kept of the account.
#[derive(Clone, Serialize, Deserialize)]
struct Creds {
    refresh_token: String,
    user_id: u64,
    country: String,
    name: String,
}

struct Token {
    access: String,
    read_only: bool,
    until: Instant,
}

/// A request's right to the account: its access token, the user and the country every call names.
#[derive(Clone)]
pub struct Grant {
    access: String,
    read_only: bool,
    pub user_id: u64,
    pub country: String,
    pub name: String,
}

pub struct Tidal {
    pub net: Net,
    servers: Servers,
    creds_path: PathBuf,
    creds: Mutex<Option<Creds>>,
    /// Held while a token is fetched, so that requests together fetch one.
    token: tokio::sync::Mutex<Option<Token>>,
    signin: signin::State,
    /// The mixes' pictures by cover id (library::mix); held while the list is fetched for one.
    mix_covers: tokio::sync::Mutex<HashMap<String, String>>,
}

/// A token request's failure: the server's answer, or no answer.
#[derive(Debug, PartialEq)]
enum TokenError {
    /// OAuth's `error` ("authorization_pending", "invalid_grant" ...; "" when it gave none).
    Said(String),
    Failed(ErrCode),
}

/// A failure without an answer, as the protocol's code.
pub fn net_code(e: &Error) -> ErrCode {
    match e {
        Error::Clock(_) => ErrCode::Clock,
        Error::Network(_) | Error::Stalled | Error::Deadline(_) => ErrCode::Offline,
        _ => ErrCode::Server,
    }
}

/// A track's id: digits.
pub fn valid_id(id: &str) -> bool {
    !id.is_empty() && id.len() <= 20 && id.bytes().all(|c| c.is_ascii_digit())
}

/// A mix's id: 30 hex digits so far.
pub fn valid_mix(id: &str) -> bool {
    !id.is_empty() && id.len() < 40 && id.bytes().all(|c| c.is_ascii_alphanumeric())
}

/// A playlist's or an image's id: a UUID.
pub fn valid_uuid(id: &str) -> bool {
    id.len() == 36 && id.bytes().enumerate().all(|(i, c)| if matches!(i, 8 | 13 | 18 | 23) { c == b'-' } else { c.is_ascii_hexdigit() })
}

impl Tidal {
    pub fn new(data: &Path, servers: Servers) -> Tidal {
        let mut net = Net::new();
        net.stall = STALL;
        net.agent = "music-player/1.0";
        let creds_path = data.join("credentials.json");
        let creds = fs::read(&creds_path).ok().and_then(|b| serde_json::from_slice(&b).ok());
        Tidal { net, servers, creds_path, creds: Mutex::new(creds), token: Default::default(), signin: Default::default(), mix_covers: Default::default() }
    }

    fn saved(&self) -> Option<Creds> {
        self.creds.lock().unwrap().clone()
    }

    /// Keeps `c`, written through a file renamed into place, for its owner alone.
    fn keep(&self, c: Creds) {
        let tmp = self.creds_path.with_extension("tmp");
        let write = || -> std::io::Result<()> {
            let _ = fs::remove_file(&tmp);
            let mut f = fs::OpenOptions::new().write(true).create_new(true).mode(0o600).open(&tmp)?;
            f.write_all(&serde_json::to_vec(&c)?)?;
            f.sync_all()?;
            fs::rename(&tmp, &self.creds_path)
        };
        if let Err(e) = write() {
            log::warn!("cannot save the sign-in: {e}");
        }
        *self.creds.lock().unwrap() = Some(c);
    }

    fn forget(&self) {
        *self.creds.lock().unwrap() = None;
        let _ = fs::remove_file(&self.creds_path);
    }

    /// The saved account, checked with a token; none: signed out.
    pub async fn start(&self, sessions: &Sessions) {
        if self.saved().is_none() {
            return; // (SignedOut is where it starts)
        }
        sessions.force(Account::Connecting);
        for d in START_DELAYS {
            tokio::time::sleep(Duration::from_secs(d)).await;
            match self.grant(sessions).await {
                // Offline: tried again. Connecting meanwhile, not a failure yet.
                Err(ErrCode::Offline) if d != START_DELAYS[2] => sessions.force(Account::Connecting),
                _ => return,
            }
        }
    }

    pub async fn sign_out(&self, sessions: &Sessions) {
        self.signin.stop();
        let mut token = self.token.lock().await; // (a refresh under way ends first: it would save the account again)
        *token = None;
        self.forget();
        sessions.force(Account::SignedOut);
    }

    /// A token request: the form's fields, the client's id and secret added.
    async fn token_request(&self, fields: &[(&str, &str)]) -> Result<Value, TokenError> {
        let client = [("client_id", self.servers.id.as_str()), ("client_secret", self.servers.secret.as_str())];
        let body = form(client.iter().chain(fields));
        let r = self.net.post(&format!("{}/token", self.servers.auth), body).await;
        let (status, body) = r.map_err(|e| TokenError::Failed(net_code(&e)))?;
        let v: Value = serde_json::from_slice(&body).unwrap_or_default();
        if status.is_success() {
            Ok(v)
        } else if status.is_client_error() && status != StatusCode::TOO_MANY_REQUESTS {
            Err(TokenError::Said(v["error"].as_str().unwrap_or("").to_string()))
        } else {
            Err(TokenError::Failed(ErrCode::Server))
        }
    }

    /// The account's grant, its token fetched when there is none that lasts. The account's state follows: signed in,
    /// offline, or rejected (the saved sign-in no longer works, and goes).
    pub async fn grant(&self, sessions: &Sessions) -> Result<Grant, ErrCode> {
        let mut token = self.token.lock().await;
        let Some(c) = self.saved() else {
            return Err(if sessions.account() == Account::Rejected { ErrCode::Rejected } else { ErrCode::SignedOut });
        };
        let grant = |t: &Token| Grant { access: t.access.clone(), read_only: t.read_only, user_id: c.user_id, country: c.country.clone(), name: c.name.clone() };
        if let Some(t) = token.as_ref().filter(|t| Instant::now() < t.until) {
            return Ok(grant(t));
        }
        match self.token_request(&[("grant_type", "refresh_token"), ("refresh_token", &c.refresh_token)]).await {
            Ok(v) => {
                if !may_read(&v) {
                    log::warn!("the saved sign-in has no right to the account's lists: signed out");
                    self.forget();
                    set(sessions, Account::Rejected);
                    return Err(ErrCode::Rejected);
                }
                let t = token_of(&v).ok_or(ErrCode::Server)?;
                let g = grant(&t);
                *token = Some(t);
                if let Some(r) = v["refresh_token"].as_str().filter(|r| *r != c.refresh_token) {
                    self.keep(Creds { refresh_token: r.to_string(), ..c.clone() });
                }
                set(sessions, Account::SignedIn(c.name.clone()));
                Ok(g)
            }
            Err(TokenError::Said(why)) if matches!(why.as_str(), "invalid_grant" | "expired_token" | "access_denied") => {
                log::warn!("the saved sign-in was refused: {why}");
                self.forget();
                set(sessions, Account::Rejected);
                Err(ErrCode::Rejected)
            }
            Err(TokenError::Said(why)) => {
                log::warn!("no token: {why}");
                set(sessions, Account::Offline);
                Err(ErrCode::Server)
            }
            Err(TokenError::Failed(code)) => {
                set(sessions, Account::Offline);
                Err(code)
            }
        }
    }

    /// `path` of the API (v1, or a whole `/v2/...`) as JSON, with `query` and the account's country. A token the server no longer takes is
    /// fetched again once.
    pub async fn get(&self, sessions: &Sessions, path: &str, query: &[(&str, &str)]) -> Result<Value, Failure> {
        self.api(sessions, path, query, hyper::Method::GET, "", None).await.map(|(v, _)| v)
    }

    async fn api(&self, sessions: &Sessions, path: &str, query: &[(&str, &str)], method: hyper::Method, form: &str, tag: Option<&str>) -> Result<(Value, Option<String>), Failure> {
        let api = if path.starts_with("/v2/") { self.servers.api.trim_end_matches("/v1") } else { &self.servers.api };
        for again in [false, true] {
            let g = self.grant(sessions).await.map_err(|c| (c, String::new()))?;
            if method != hyper::Method::GET && g.read_only {
                return Err((ErrCode::Refused, "write_scope".into()));
            }
            let mut url = url::Url::parse(&format!("{api}{path}")).map_err(|e| (ErrCode::Server, e.to_string()))?;
            url.query_pairs_mut().extend_pairs(query).append_pair("countryCode", &g.country);
            let r = self.net.authenticated(method.clone(), url.as_str(), &format!("Bearer {}", g.access), form, tag).await;
            let (status, body, etag) = r.map_err(|e| (net_code(&e), e.detail()))?;
            if status.is_success() {
                if method != hyper::Method::GET {
                    // A write's answer: often nothing (204); a playlist made is its JSON.
                    return Ok((serde_json::from_slice(&body).unwrap_or(Value::Null), etag));
                }
                return serde_json::from_slice(&body).map(|v| (v, etag)).map_err(|e| (ErrCode::Server, e.to_string()));
            }
            let v: Value = serde_json::from_slice(&body).unwrap_or_default();
            let sub = v["subStatus"].as_u64().unwrap_or(0);
            if status == StatusCode::UNAUTHORIZED && !about_asset(sub) && !again {
                // Unless another request refused with it has replaced it already.
                let mut token = self.token.lock().await;
                if token.as_ref().is_some_and(|t| t.access == g.access) {
                    *token = None;
                }
                continue;
            }
            if method != hyper::Method::GET && (sub == 11004 || v["error"] == "insufficient_scope") {
                return Err((ErrCode::Refused, "write_scope".into()));
            }
            let code = status_code(status, sub);
            log::warn!("{}: {} {sub} {}", path_kind(path), status.as_u16(), v["userMessage"].as_str().unwrap_or(""));
            // (a rate limit's message is the seconds to wait)
            return Err((code, if code == ErrCode::RateLimited { "30".into() } else { format!("{} {sub}", status.as_u16()) }));
        }
        Err((ErrCode::Server, String::new()))
    }

    /// The account from a finished sign-in's token answer.
    async fn signed_in(&self, sessions: &Sessions, v: &Value) -> Result<(), ErrCode> {
        if !may_read(v) {
            log::warn!("signed in without the right to the account's lists");
            return Err(ErrCode::Refused);
        }
        let t = token_of(v).ok_or(ErrCode::Server)?;
        let refresh_token = v["refresh_token"].as_str().ok_or(ErrCode::Server)?.to_string();
        let mut user = v["user"].clone();
        if user["userId"].as_u64().is_none() {
            let url = format!("{}/sessions", self.servers.api);
            let (status, body) = self.net.get_auth(&url, &format!("Bearer {}", t.access)).await.map_err(|e| net_code(&e))?;
            if !status.is_success() {
                log::warn!("sessions: {}", status.as_u16());
                return Err(ErrCode::Server);
            }
            user = serde_json::from_slice(&body).map_err(|_| ErrCode::Server)?;
        }
        let user_id = user["userId"].as_u64().ok_or(ErrCode::Server)?;
        let country = user["countryCode"].as_str().unwrap_or("US").to_string();
        let name = user_name(&user);
        let mut token = self.token.lock().await;
        self.keep(Creds { refresh_token, user_id, country, name: name.clone() });
        *token = Some(t);
        sessions.force(Account::SignedIn(name));
        Ok(())
    }
}

/// A form's body.
fn form<'a>(fields: impl Iterator<Item = &'a (&'a str, &'a str)>) -> String {
    form_urlencoded::Serializer::new(String::new()).extend_pairs(fields).finish()
}

/// Moves the account to `a` if it is not there.
fn set(sessions: &Sessions, a: Account) {
    if sessions.account() != a {
        sessions.force(a);
    }
}

/// A token answer gives the right asked for (signin::SCOPE). The server takes any scope's name, and for one it doesn't
/// know signs in with no rights at all.
fn may_read(v: &Value) -> bool {
    v["scope"].as_str().is_none_or(|s| s.split_whitespace().any(|x| x == "r_usr"))
}

/// A token answer's access token and its end.
fn token_of(v: &Value) -> Option<Token> {
    let access = v["access_token"].as_str()?.to_string();
    let lasts = Duration::from_secs(v["expires_in"].as_u64().unwrap_or(3600));
    let read_only = v["scope"].as_str().is_some_and(|s| !s.split_whitespace().any(|x| x == "w_usr"));
    Some(Token { access, read_only, until: Instant::now() + lasts.saturating_sub(EARLY) })
}

/// The name the pages show: the person's, else the account's.
fn user_name(user: &Value) -> String {
    ["fullName", "firstName", "nickname", "username"]
        .iter()
        .filter_map(|k| user[*k].as_str())
        .map(str::trim)
        .find(|s| !s.is_empty())
        .unwrap_or("TIDAL")
        .to_string()
}

/// TIDAL's subStatus 4xxx: the track asked for cannot be played by this account, whatever the token.
fn about_asset(sub: u64) -> bool {
    (4000..5000).contains(&sub)
}

fn status_code(status: StatusCode, sub: u64) -> ErrCode {
    match status.as_u16() {
        _ if about_asset(sub) => ErrCode::Refused,
        401 | 403 => ErrCode::Refused,
        400 | 404 => ErrCode::BadRequest,
        429 => ErrCode::RateLimited,
        _ => ErrCode::Server,
    }
}

/// A path's first part, for the log (the rest has the account's id).
fn path_kind(path: &str) -> &str {
    path.trim_start_matches('/').split('/').next().unwrap_or("")
}

#[cfg(test)]
pub mod tests;
