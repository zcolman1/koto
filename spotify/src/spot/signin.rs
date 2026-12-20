//! ADVERTISE (phone sign-in through discovery) and the ACCOUNT events.
//! `advertise(ctx, f)` is called by app.rs on the main thread; `events(ctx)` is spawned by main.
use std::sync::{
    atomic::{AtomicU32, Ordering},
    Arc, Mutex,
};

use futures_util::StreamExt;
use librespot_core::{config::DeviceType, SessionConfig};
use librespot_discovery::Discovery;
use tokio::sync::oneshot;

use crate::spot::{
    proto::{self, ErrCode, Frame},
    session::account_frame,
    Ctx,
};

/// The name the phone shows in its device list.
const NAME: &str = "HiBy R1";

#[derive(Default)]
pub struct State {
    /// The running advertisement: its number and the sender that stops it.
    on: Mutex<Option<(u32, oneshot::Sender<()>)>>,
    /// Advertisement counter; u32 (no 64-bit atomics on 32-bit MIPS) cannot overflow in a helper's lifetime.
    count: AtomicU32,
    /// Held by an advertisement until its discovery is shut down, so the next one starts after it.
    running: Arc<tokio::sync::Mutex<()>>,
}

impl State {
    pub fn advertising(&self) -> bool {
        self.on.lock().unwrap().is_some()
    }

    /// Stops advertising (a no-op when not).
    pub fn stop(&self) {
        if let Some((_, tx)) = self.on.lock().unwrap().take() {
            let _ = tx.send(());
        }
    }

    /// Records `n` as ended, unless a newer advertisement has replaced it.
    fn ended(&self, n: u32) {
        let mut on = self.on.lock().unwrap();
        if on.as_ref().is_some_and(|(m, _)| *m == n) {
            *on = None;
        }
    }
}

pub fn advertise(ctx: &Arc<Ctx>, f: Frame) {
    if let Some(t) = &ctx.tidal {
        return crate::tidal::signin::advertise(ctx, t, f);
    }
    match proto::fields(&f.payload).as_slice() {
        ["1"] => start(ctx, f.id),
        ["0"] => {
            ctx.signin.stop();
            let _ = ctx.app_out.send(proto::ok(f.id, Vec::new()));
        }
        _ => crate::spot::app::bad_request(ctx, f.id),
    }
}

fn start(ctx: &Arc<Ctx>, id: u32) {
    if ctx.signin.advertising() {
        let _ = ctx.app_out.send(proto::ok(id, Vec::new()));
        return;
    }
    let n = ctx.signin.count.fetch_add(1, Ordering::Relaxed) + 1;
    let (tx, rx) = oneshot::channel();
    *ctx.signin.on.lock().unwrap() = Some((n, tx));
    let c = ctx.clone();
    let running = ctx.signin.running.clone();
    tokio::spawn(async move {
        let _running = running.lock_owned().await;
        if c.fake.is_some() {
            let _ = c.app_out.send(proto::ok(id, Vec::new()));
            let _ = rx.await; // the "phone" is a script line
            return;
        }
        let client_id = SessionConfig::default().client_id;
        let launched = Discovery::builder(c.sessions.device_id().to_string(), client_id)
            .name(NAME)
            .device_type(DeviceType::Speaker)
            .launch();
        let mut disc = match launched {
            Ok(d) => d,
            Err(e) => {
                log::warn!("discovery: {e}");
                c.signin.ended(n);
                let _ = c.app_out.send(proto::err(id, ErrCode::Server.as_str(), &e.to_string()));
                return;
            }
        };
        let _ = c.app_out.send(proto::ok(id, Vec::new()));
        // The first credentials from a phone, then stop advertising.
        let creds = tokio::select! {
            cr = disc.next() => cr,
            _ = rx => None,
        };
        disc.shutdown().await;
        c.signin.ended(n);
        if let Some(cr) = creds {
            c.sessions.sign_in(cr).await;
        }
    });
}

/// Spawned by main: sends an ACCOUNT frame on `ctx.app_out` whenever `ctx.sessions.on_change()` changes.
pub async fn events(ctx: Arc<Ctx>) {
    let mut rx = ctx.sessions.on_change();
    while rx.changed().await.is_ok() {
        let a = rx.borrow_and_update().clone();
        if ctx.app_out.send(account_frame(&a)).is_err() {
            return;
        }
    }
}
