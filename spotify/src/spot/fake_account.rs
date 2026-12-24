//! `--fake` account: the script lines for the account side (signed-out, phone-signin, reject, reject-free, list-fail, list-ok,
//! offline, online, not-premium, premium). `list-fail like` makes LIKE fail too, `list-fail edit` PL_EDIT and PL_CREATE. The liked
//! songs start as fake::LIKED and follow the LIKEs; a playlist's songs start as fake.rs's and follow the PL_EDITs. `script` is called by app.rs for a FAKE frame; the canned data itself is in fake.rs and
//! library.rs. `check` is the fake's `Sessions::session()`: what a LIST, COVER or OPEN finds the account in.
use std::{
    collections::{HashMap, HashSet},
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc, Mutex,
    },
    time::Duration,
};

use crate::spot::{fake, proto::ErrCode, session::Account, Ctx};

#[derive(Default)]
pub struct State {
    /// LIST keys that answer ERR server until `list-ok`.
    fail: Mutex<HashSet<String>>,
    /// `offline` until `online`: Spotify cannot be reached, so a request finds the account Offline.
    net_down: AtomicBool,
    /// `not-premium` until `premium`: the account, and any the "phone" signs in, has no Premium.
    free: AtomicBool,
    /// The liked songs' ids, newest first, once a LIKE has changed them (None: fake::LIKED).
    liked: Mutex<Option<Vec<String>>>,
    /// Followed artists, newest first (None: The Signals).
    followed: Mutex<Option<Vec<String>>>,
    /// Saved albums, newest first (None: all the canned albums).
    albums: Mutex<Option<Vec<&'static fake::Album>>>,
    /// The songs of the playlists a PL_EDIT has changed or a PL_CREATE made, by playlist id.
    playlists: Mutex<HashMap<String, Vec<String>>>,
    /// The playlists PL_CREATE made (id, name), oldest first.
    created: Mutex<Vec<(String, String)>>,
}

/// The account as a request finds it, like `Sessions::session()`: an Offline account is reconnected first (signed in
/// again once `online` has been given; still Offline before), and one without Premium is looked up again.
pub fn check(ctx: &Ctx) -> Result<(), ErrCode> {
    if ctx.sessions.account() == Account::Offline && !ctx.fake_account.net_down.load(Ordering::Relaxed) {
        ctx.sessions.force(signed_in(ctx));
    }
    if matches!(ctx.sessions.account(), Account::NotPremium(_)) {
        ctx.sessions.force(signed_in(ctx));
    }
    match ctx.sessions.account() {
        Account::SignedOut => Err(ErrCode::SignedOut),
        Account::Rejected => Err(ErrCode::Rejected),
        Account::NotPremium(_) | Account::NeedsPremium => Err(ErrCode::NotPremium),
        Account::Offline => Err(ErrCode::Offline),
        Account::Connecting | Account::SignedIn(_) => Ok(()),
    }
}

/// What a login gives.
fn signed_in(ctx: &Ctx) -> Account {
    let user = fake::USER.to_string();
    if ctx.fake_account.free.load(Ordering::Relaxed) { Account::NotPremium(user) } else { Account::SignedIn(user) }
}

impl State {
    pub fn failing(&self, key: &str) -> bool {
        self.fail.lock().unwrap().contains(key)
    }

    pub fn followed(&self) -> Vec<String> {
        self.followed.lock().unwrap().clone().unwrap_or_else(|| vec![fake::ARTISTS[1].0.into()])
    }

    pub fn follow(&self, id: &str, on: bool) {
        let mut saved = self.followed.lock().unwrap();
        let ids = saved.get_or_insert_with(|| vec![fake::ARTISTS[1].0.into()]);
        ids.retain(|a| a != id);
        if on {
            ids.insert(0, id.into());
        }
    }

    pub fn liked(&self) -> Vec<String> {
        let l = self.liked.lock().unwrap();
        l.clone().unwrap_or_else(|| fake::LIKED.iter().map(|s| s.to_string()).collect())
    }

    /// A song liked goes first (newest), as a real account's; one unliked leaves.
    pub fn set_liked(&self, id: &str, on: bool) {
        let mut l = self.liked();
        l.retain(|x| x != id);
        if on {
            l.insert(0, id.to_string());
        }
        *self.liked.lock().unwrap() = Some(l);
    }

    pub fn albums(&self) -> Vec<&'static fake::Album> {
        self.albums.lock().unwrap().clone().unwrap_or_else(|| fake::ALBUMS.iter().collect())
    }

    pub fn save_album(&self, album: &'static fake::Album, on: bool) {
        let mut saved = self.albums.lock().unwrap();
        let albums = saved.get_or_insert_with(|| fake::ALBUMS.iter().collect());
        albums.retain(|a| a.id != album.id);
        if on {
            albums.insert(0, album);
        }
    }

    /// A playlist's songs now; None for no such playlist.
    pub fn playlist(&self, id: &str) -> Option<Vec<String>> {
        if let Some(t) = self.playlists.lock().unwrap().get(id) {
            return Some(t.clone());
        }
        fake::PLAYLISTS.iter().find(|p| p.id == id).map(|p| p.tracks.iter().map(|s| s.to_string()).collect())
    }

    /// The playlists PL_CREATE made, newest first (as they go first in the account's list): id, name.
    pub fn created(&self) -> Vec<(String, String)> {
        self.created.lock().unwrap().iter().rev().cloned().collect()
    }

    /// A new playlist of the account's, named `name`, holding the song; its id.
    pub fn create_playlist(&self, name: &str, track: &str) -> String {
        let mut c = self.created.lock().unwrap();
        let id = format!("{:0>22}", format!("n{:02}", c.len() + 1));
        c.push((id.clone(), name.to_string()));
        self.playlists.lock().unwrap().insert(id.clone(), vec![track.to_string()]);
        id
    }

    /// Whether the account can change the playlist: its own, from fake.rs or made by PL_CREATE.
    pub fn owns(&self, id: &str) -> bool {
        fake::PLAYLISTS.iter().any(|p| p.id == id && p.owner == fake::USER) || self.created.lock().unwrap().iter().any(|(c, _)| c == id)
    }

    /// A song added goes last, as Spotify adds; one removed leaves every place it had. False for no such playlist.
    pub fn edit_playlist(&self, id: &str, track: &str, add: bool) -> bool {
        let Some(mut t) = self.playlist(id) else { return false };
        if add {
            t.push(track.to_string());
        } else {
            t.retain(|x| x != track);
        }
        self.playlists.lock().unwrap().insert(id.to_string(), t);
        true
    }
}

/// True when `line` is one of this module's script lines (and was applied).
pub fn script(ctx: &Arc<Ctx>, line: &str) -> bool {
    let mut words = line.split_whitespace();
    match (words.next(), words.next()) {
        (Some("signed-out"), None) => {
            let _ = std::fs::remove_file(ctx.data.join("credentials.json"));
            ctx.sessions.force(Account::SignedOut);
        }
        (Some("reject"), None) => ctx.sessions.force(Account::Rejected),
        (Some("reject-free"), None) => ctx.sessions.force(Account::NeedsPremium),
        (Some("phone-signin"), None) => {
            // Only while advertising: the "phone" signs in 200 ms later and advertising stops.
            if ctx.signin.advertising() {
                let c = ctx.clone();
                tokio::spawn(async move {
                    tokio::time::sleep(Duration::from_millis(200)).await;
                    if c.signin.advertising() {
                        c.signin.stop();
                        c.sessions.force(signed_in(&c));
                    }
                });
            }
        }
        // Every canned song is liked: five that play, then one that does not.
        (Some("like-all"), None) => {
            *ctx.fake_account.liked.lock().unwrap() = Some(fake::TRACKS.iter().map(|t| t.id.to_string()).collect());
        }
        (Some("list-fail"), Some(key)) => {
            ctx.fake_account.fail.lock().unwrap().insert(key.to_string());
        }
        (Some("list-ok"), None) => ctx.fake_account.fail.lock().unwrap().clear(),
        (Some("offline"), None) => {
            ctx.fake_account.net_down.store(true, Ordering::Relaxed);
            ctx.sessions.force(Account::Offline);
        }
        // Reachable again; the account stays Offline until the next request (as a real dropped session).
        (Some("online"), None) => ctx.fake_account.net_down.store(false, Ordering::Relaxed),
        (Some("not-premium"), None) => {
            ctx.fake_account.free.store(true, Ordering::Relaxed);
            ctx.sessions.force(signed_in(ctx));
        }
        // Premium again; the account is looked up at the next request.
        (Some("premium"), None) => ctx.fake_account.free.store(false, Ordering::Relaxed),
        _ => return false,
    }
    true
}
