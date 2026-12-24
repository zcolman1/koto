//! The librespot session: device id, saved credentials, connect, sign-in/out, reconnects. Used by every handler that needs Spotify.
//! A dropped session is noticed by the next `session()` call (no timer polls for it).
//! One connect runs at a time (`op`); a newer request (sign-in, sign-out, a reconnect) bumps `gen`, which cancels the one in flight.
use std::{
    fs,
    os::unix::fs::PermissionsExt,
    path::{Path, PathBuf},
    sync::{Arc, Mutex},
    time::Duration,
};

use librespot_core::{
    authentication::Credentials, cache::Cache, config::SessionConfig, error::ErrorKind, session::Session, Error,
};
use tokio::sync::watch;

use crate::spot::proto::{self, ErrCode, Frame};

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Account {
    SignedOut,
    Connecting,
    SignedIn(String),
    /// Signed in (as that name), but without Premium: nothing can be played. The login is kept.
    NotPremium(String),
    Rejected,
    /// The login itself was refused for want of Premium: nothing is saved.
    NeedsPremium,
    Offline,
}

struct Inner {
    data: PathBuf,
    device_id: String,
    session: Mutex<Option<Session>>,
    state: watch::Sender<Account>,
    /// Bumped by every sign-in, sign-out and reconnect; a connect that is no longer the latest gives up.
    gen: watch::Sender<u64>,
    /// Held for the whole of a connect, so two never overlap.
    op: tokio::sync::Mutex<()>,
    /// The account's display name, once fetched: (username, name). Kept across reconnects, so a dropped session
    /// coming back does not show the bare username for a moment.
    name: Mutex<Option<(String, String)>>,
}

#[derive(Clone)]
pub struct Sessions(Arc<Inner>);

/// Waits between tries of a reconnect after a dropped session, and of the one at start-up.
const RECONNECT_DELAYS: [u64; 3] = [2, 5, 10];
const START_DELAYS: [u64; 3] = [0, 2, 5];
const ONE_TRY: [u64; 1] = [0];
/// How long a login waits to be told the account's type (it comes right after the login). Without it the account is
/// taken for Premium, until told otherwise.
const TYPE_LIMIT: Duration = Duration::from_secs(3);
/// How long the display name may take.
const NAME_LIMIT: Duration = Duration::from_secs(10);

/// The display name in a user-profile-view reply (JSON with a "name"); None if it has none.
fn profile_name(body: &[u8]) -> Option<String> {
    let v: serde_json::Value = serde_json::from_slice(body).ok()?;
    let n = v.get("name")?.as_str()?.trim();
    (!n.is_empty()).then(|| n.to_string())
}

#[derive(Debug, PartialEq, Eq)]
enum Failure {
    /// The account's credentials are refused.
    Rejected,
    /// The login is refused because the account has no Premium.
    NeedsPremium,
    /// Anything else: no network, no access point.
    Network,
}

/// A refused login (bad credentials and the like) against a network failure. "Try another access point" is the latter.
fn classify(e: &Error) -> Failure {
    let msg = e.to_string();
    if e.kind == ErrorKind::PermissionDenied && msg.contains("Login failed") && !msg.contains("Try another access point") {
        if msg.contains("Premium account required") {
            Failure::NeedsPremium
        } else {
            Failure::Rejected
        }
    } else {
        Failure::Network
    }
}

/// The device id: read from `<data>/device_id`, or 30 random hex digits written once.
fn device_id(data: &Path) -> String {
    let path = data.join("device_id");
    if let Ok(s) = fs::read_to_string(&path) {
        let s = s.trim();
        if !s.is_empty() {
            return s.to_string();
        }
    }
    let mut b = [0u8; 15];
    if let Err(e) = fs::File::open("/dev/urandom").and_then(|mut f| std::io::Read::read_exact(&mut f, &mut b)) {
        log::error!("cannot read /dev/urandom for the device id: {e}");
        std::process::exit(1);
    }
    let id: String = b.iter().map(|x| format!("{x:02x}")).collect();
    let _ = fs::create_dir_all(data);
    let _ = fs::write(&path, &id);
    id
}

impl Sessions {
    pub fn new(data: &Path) -> Sessions {
        let (state, _) = watch::channel(Account::SignedOut);
        let (gen, _) = watch::channel(0);
        Sessions(Arc::new(Inner {
            data: data.to_path_buf(),
            device_id: device_id(data),
            session: Mutex::new(None),
            state,
            gen,
            op: tokio::sync::Mutex::new(()),
            name: Mutex::new(None),
        }))
    }

    pub fn device_id(&self) -> &str {
        &self.0.device_id
    }

    fn cache(&self) -> Option<Cache> {
        Cache::new(Some(&self.0.data), None, None, None).ok()
    }

    fn saved(&self) -> Option<Credentials> {
        self.cache().and_then(|c| c.credentials())
    }

    fn creds_path(&self) -> PathBuf {
        self.0.data.join("credentials.json")
    }

    /// Moves to `a`, notifying only on a real change.
    fn set(&self, a: Account) {
        self.0.state.send_if_modified(|cur| {
            if *cur == a {
                false
            } else {
                *cur = a;
                true
            }
        });
    }

    /// Moves `from` to Connecting; false when the state is something else (someone else is handling it).
    fn claim(&self, from: impl Fn(&Account) -> bool) -> bool {
        self.0.state.send_if_modified(|cur| {
            if from(cur) {
                *cur = Account::Connecting;
                true
            } else {
                false
            }
        })
    }

    fn bump(&self) -> u64 {
        self.0.gen.send_modify(|g| *g += 1);
        *self.0.gen.borrow()
    }

    fn gen(&self) -> u64 {
        *self.0.gen.borrow()
    }

    /// Resolves once a newer connect, sign-in or sign-out has superseded `my`.
    async fn superseded(&self, my: u64) {
        let mut rx = self.0.gen.subscribe();
        while *rx.borrow_and_update() == my {
            if rx.changed().await.is_err() {
                return;
            }
        }
    }

    fn take_session(&self) -> Option<Session> {
        self.0.session.lock().unwrap().take()
    }

    /// Saved credentials: connect; none: SignedOut.
    pub async fn start(&self) {
        self.connect_task(None, &START_DELAYS).await;
    }

    /// From the phone: connect and store the credentials.
    pub async fn sign_in(&self, creds: Credentials) {
        self.connect_task(Some(creds), &ONE_TRY).await;
    }

    /// The connect procedure. `creds` None: the saved ones, read once we hold the lock.
    /// `delays`: seconds to wait before each try; Offline when all fail, Rejected at the first refusal.
    async fn connect_task(&self, creds: Option<Credentials>, delays: &[u64]) {
        let my = self.bump();
        let _op = self.0.op.lock().await;
        if self.gen() != my {
            return; // superseded while waiting for the lock
        }
        if let Some(old) = self.take_session() {
            old.shutdown();
        }
        let (creds, store) = match creds {
            Some(c) => (c, true),
            None => match self.saved() {
                Some(c) => (c, false),
                None => {
                    self.set(Account::SignedOut);
                    return;
                }
            },
        };
        self.set(Account::Connecting);
        for (i, d) in delays.iter().enumerate() {
            if *d > 0 {
                tokio::select! {
                    _ = tokio::time::sleep(Duration::from_secs(*d)) => {}
                    _ = self.superseded(my) => return,
                }
            }
            let cfg = SessionConfig { device_id: self.0.device_id.clone(), ..SessionConfig::default() };
            let s = Session::new(cfg, self.cache());
            let r = tokio::select! {
                r = s.connect(creds.clone(), store) => r,
                _ = self.superseded(my) => {
                    s.shutdown();
                    return;
                }
            };
            match r {
                Ok(()) => {
                    // librespot creates credentials.json 0600; make sure of it.
                    let _ = fs::set_permissions(self.creds_path(), fs::Permissions::from_mode(0o600));
                    let user = s.username();
                    let known = self.0.name.lock().unwrap().clone().filter(|(u, _)| *u == user).map(|(_, n)| n);
                    if !self.adopt(&s, known.clone().unwrap_or_else(|| user.clone()), my).await {
                        return;
                    }
                    if known.is_none() {
                        // The username is often an opaque id: the profile's display name follows when it comes.
                        let this = self.clone();
                        tokio::spawn(async move { this.fetch_name(s, user, my).await });
                    }
                    return;
                }
                Err(e) => match classify(&e) {
                    why @ (Failure::Rejected | Failure::NeedsPremium) => {
                        log::warn!("login refused: {e}");
                        let _ = fs::remove_file(self.creds_path());
                        self.set(if why == Failure::NeedsPremium { Account::NeedsPremium } else { Account::Rejected });
                        return;
                    }
                    Failure::Network => log::warn!("connect try {} failed: {e}", i + 1),
                },
            }
        }
        self.set(Account::Offline);
    }

    /// A session that has logged in becomes the account's: SignedIn, or NotPremium once its type says so (now, or
    /// later on). False when superseded meanwhile.
    async fn adopt(&self, s: &Session, name: String, my: u64) -> bool {
        let is_premium = |t: &Option<String>| t.as_deref().is_none_or(|t| t == "premium");
        let mut kind = s.account_type();
        tokio::select! {
            _ = tokio::time::timeout(TYPE_LIMIT, kind.wait_for(Option::is_some)) => {}
            _ = self.superseded(my) => {
                s.shutdown();
                return false;
            }
        }
        let premium = is_premium(&kind.borrow_and_update());
        *self.0.session.lock().unwrap() = Some(s.clone());
        // In every log (the filter passes warnings only): what a plan that signs in but cannot play, as a free trial, calls
        // itself is not documented.
        log::warn!(
            "account type {:?}, catalogue {:?}",
            kind.borrow().as_deref().unwrap_or("not told"),
            s.get_user_attribute("catalogue").as_deref().unwrap_or("not told")
        );
        self.set(if premium { Account::SignedIn(name) } else { Account::NotPremium(name) });
        let this = self.clone();
        tokio::spawn(async move {
            // Ends with the session, which holds the sender.
            while kind.changed().await.is_ok() && this.gen() == my {
                let premium = is_premium(&kind.borrow_and_update());
                this.0.state.send_if_modified(|cur| {
                    *cur = match cur {
                        Account::SignedIn(n) if !premium => Account::NotPremium(std::mem::take(n)),
                        Account::NotPremium(n) if premium => Account::SignedIn(std::mem::take(n)),
                        _ => return false,
                    };
                    true
                });
            }
        });
        true
    }

    /// The profile's display name in place of the username, unless the account changed meanwhile.
    async fn fetch_name(&self, s: Session, user: String, my: u64) {
        let got = tokio::time::timeout(NAME_LIMIT, s.spclient().get_user_profile(&user, Some(0), Some(0))).await;
        let name = match got {
            Ok(Ok(body)) => profile_name(&body),
            Ok(Err(e)) => {
                log::warn!("no display name: {:?}", e.kind); // the kind only: the text could carry a URL
                None
            }
            Err(_) => None,
        };
        let Some(name) = name else { return };
        *self.0.name.lock().unwrap() = Some((user.clone(), name.clone()));
        if self.gen() == my {
            self.0.state.send_if_modified(|cur| match cur {
                Account::SignedIn(n) | Account::NotPremium(n) if *n == user && name != user => {
                    *n = name;
                    true
                }
                _ => false,
            });
        }
    }

    /// The person asks for something (a list, a song): an account without Premium is looked up again, as it may have it
    /// by now. One login a request; what is asked for by itself (covers, the next song) does not come here.
    pub fn recheck(&self) {
        if self.claim(|a| matches!(a, Account::NotPremium(_))) {
            let this = self.clone();
            tokio::spawn(async move { this.connect_task(None, &ONE_TRY).await });
        }
    }

    /// The live session; waits while Connecting. A dropped session or an Offline account is reconnected first (one try);
    /// an account without Premium is not (`recheck`).
    pub async fn session(&self) -> Result<Session, ErrCode> {
        let mut rx = self.0.state.subscribe();
        let mut retried = false;
        loop {
            let state = rx.borrow_and_update().clone();
            match state {
                Account::Connecting => {
                    if rx.changed().await.is_err() {
                        return Err(ErrCode::Server);
                    }
                }
                Account::SignedIn(_) => {
                    let s = self.0.session.lock().unwrap().clone().ok_or(ErrCode::Server)?;
                    if !s.is_invalid() {
                        return Ok(s);
                    }
                    retried = true; // the reconnect below is this request's one try
                    if self.claim(|a| matches!(a, Account::SignedIn(_))) {
                        let this = self.clone();
                        tokio::spawn(async move { this.connect_task(None, &RECONNECT_DELAYS).await });
                    }
                    if rx.changed().await.is_err() {
                        return Err(ErrCode::Server);
                    }
                }
                Account::SignedOut => return Err(ErrCode::SignedOut),
                Account::Rejected => return Err(ErrCode::Rejected),
                Account::NotPremium(_) | Account::NeedsPremium => return Err(ErrCode::NotPremium),
                Account::Offline => {
                    if retried {
                        return Err(ErrCode::Offline);
                    }
                    retried = true;
                    if self.claim(|a| *a == Account::Offline) {
                        let this = self.clone();
                        tokio::spawn(async move { this.connect_task(None, &ONE_TRY).await });
                    }
                }
            }
        }
    }

    pub fn account(&self) -> Account {
        self.0.state.borrow().clone()
    }

    /// Close the session and delete credentials.json. Cancels a connect in progress.
    pub async fn sign_out(&self) {
        self.bump();
        let _op = self.0.op.lock().await;
        if let Some(s) = self.take_session() {
            s.shutdown();
        }
        let _ = fs::remove_file(self.creds_path());
        self.set(Account::SignedOut);
    }

    pub fn on_change(&self) -> watch::Receiver<Account> {
        self.0.state.subscribe()
    }

    /// For `--fake`: put the account in a state without any session.
    pub fn force(&self, a: Account) {
        self.bump();
        self.set(a);
    }
}

/// The ACCOUNT event frame for a state.
pub fn account_frame(a: &Account) -> Frame {
    let (state, user) = match a {
        Account::SignedOut => ("signed_out", ""),
        Account::Connecting => ("connecting", ""),
        Account::SignedIn(u) => ("signed_in", u.as_str()),
        Account::NotPremium(u) => ("not_premium", u.as_str()),
        Account::Rejected => ("rejected", ""),
        Account::NeedsPremium => ("needs_premium", ""),
        Account::Offline => ("offline", ""),
    };
    Frame { ty: proto::Type::Account as u8, id: 0, payload: proto::join_fields(&[state, user]) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::PermissionsExt;

    fn tmp(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("r1spot-test-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn device_id_kept() {
        let d = tmp("device");
        let a = Sessions::new(&d);
        let b = Sessions::new(&d);
        assert_eq!(a.device_id(), b.device_id());
        assert_eq!(a.device_id().len(), 30);
        assert!(a.device_id().bytes().all(|c| c.is_ascii_hexdigit()));
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn credentials_file_is_0600() {
        let d = tmp("mode");
        let cache = Cache::new(Some(&d), None, None, None).unwrap();
        cache.save_credentials(&Credentials::with_password("u", "p"));
        let mode = fs::metadata(d.join("credentials.json")).unwrap().permissions().mode();
        assert_eq!(mode & 0o777, 0o600);
        let _ = fs::remove_dir_all(&d);
    }

    #[tokio::test]
    async fn sign_out_deletes_credentials() {
        let d = tmp("signout");
        let s = Sessions::new(&d);
        Cache::new(Some(&d), None, None, None).unwrap().save_credentials(&Credentials::with_password("u", "p"));
        s.sign_out().await;
        assert!(!d.join("credentials.json").exists());
        assert_eq!(s.account(), Account::SignedOut);
        assert_eq!(s.session().await.err(), Some(ErrCode::SignedOut));
        let _ = fs::remove_dir_all(&d);
    }

    #[tokio::test]
    async fn sign_out_during_connect_leaves_nothing() {
        let d = tmp("race");
        let s = Sessions::new(&d);
        Cache::new(Some(&d), None, None, None).unwrap().save_credentials(&Credentials::with_password("u", "p"));
        let c = s.clone();
        let started = tokio::spawn(async move { c.start().await });
        for _ in 0..5 {
            tokio::task::yield_now().await;
        }
        s.sign_out().await;
        tokio::time::timeout(Duration::from_secs(5), started).await.expect("connect gave up").unwrap();
        assert_eq!(s.account(), Account::SignedOut);
        assert!(s.0.session.lock().unwrap().is_none());
        assert!(!d.join("credentials.json").exists());
        let _ = fs::remove_dir_all(&d);
    }

    /// A login whose type is told: the state, what a request gets, and what stays after it.
    #[tokio::test]
    async fn account_without_premium() {
        let d = tmp("free");
        let s = Sessions::new(&d);
        Cache::new(Some(&d), None, None, None).unwrap().save_credentials(&Credentials::with_password("u", "p"));
        let login = Session::new(SessionConfig::default(), None);
        login.set_user_attribute("type", "free"); // as ProductInfo does
        assert!(s.adopt(&login, "Ada".into(), s.gen()).await);
        assert_eq!(s.account(), Account::NotPremium("Ada".into()));
        assert_eq!(proto::fields(&account_frame(&s.account()).payload), ["not_premium", "Ada"]);
        // A request answers at once and starts no connect; the login is kept for a retry.
        let before = s.gen();
        assert_eq!(s.session().await.err(), Some(ErrCode::NotPremium));
        assert_eq!((s.gen(), s.account()), (before, Account::NotPremium("Ada".into())));
        assert!(d.join("credentials.json").exists());
        // Asked again by the person: looked up anew.
        s.recheck();
        assert_eq!(s.account(), Account::Connecting);
        s.sign_out().await;
        assert_eq!(s.account(), Account::SignedOut);
        assert!(!d.join("credentials.json").exists());
        let _ = fs::remove_dir_all(&d);
    }

    /// Premium that ends (or comes) while signed in is told by the same session.
    #[tokio::test]
    async fn premium_ends_while_signed_in() {
        let d = tmp("lapse");
        let s = Sessions::new(&d);
        let login = Session::new(SessionConfig::default(), None);
        login.set_user_attribute("type", "premium");
        assert!(s.adopt(&login, "Ada".into(), s.gen()).await);
        assert_eq!(s.account(), Account::SignedIn("Ada".into()));
        let mut rx = s.on_change();
        for (kind, then) in [("free", Account::NotPremium("Ada".into())), ("premium", Account::SignedIn("Ada".into()))] {
            login.set_user_attribute("type", kind);
            let seen = tokio::time::timeout(Duration::from_secs(5), rx.wait_for(|a| *a == then)).await;
            assert!(seen.is_ok(), "{kind}");
        }
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn display_name_from_profile() {
        assert_eq!(profile_name(br#"{"uri":"spotify:user:31l5x","name":"Ada L","followers_count":3}"#).as_deref(), Some("Ada L"));
        assert_eq!(profile_name(br#"{"uri":"spotify:user:31l5x","name":"  "}"#), None);
        assert_eq!(profile_name(br#"{"uri":"spotify:user:31l5x"}"#), None);
        assert_eq!(profile_name(b"not json"), None);
    }

    #[test]
    fn login_errors_map() {
        use librespot_core::Error;
        assert_eq!(classify(&Error::permission_denied("Login failed with reason: Bad credentials")), Failure::Rejected);
        assert_eq!(
            classify(&Error::permission_denied("Login failed with reason: Premium account required")),
            Failure::NeedsPremium
        );
        assert_eq!(classify(&Error::permission_denied("Login failed with reason: Try another access point")), Failure::Network);
        assert_eq!(classify(&Error::unavailable("connection refused")), Failure::Network);
    }
}
