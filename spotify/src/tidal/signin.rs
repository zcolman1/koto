//! ADVERTISE for TIDAL: the OAuth device flow. While the sign-in card shows, a code is asked for and sent in an
//! ACCOUNT event (signed_out, "", the code, the address to enter it at), and the token endpoint is asked, at the
//! interval it gave, whether the person has confirmed it. A code that runs out is replaced, up to CODES in a row;
//! then an ACCOUNT event with an empty code says that the card waits for nothing more.
use std::{
    sync::{Arc, Mutex},
    time::{Duration, Instant},
};

use serde_json::Value;
use tokio::task::AbortHandle;

use super::{form, net_code, Tidal, TokenError};
use crate::{
    proto::{self, ErrCode, Frame, Type},
    spot::Ctx,
};

/// The right to read the account (its lists); nothing is written to it. By this name: TIDAL's own READ_USR_DATA is
/// taken too, but gives a token without any.
pub const SCOPE: &str = "r_usr w_usr";
const GRANT: &str = "urn:ietf:params:oauth:grant-type:device_code";
/// The codes shown one after another before the card gives up (5 min each): a page left open is not asked for all day.
const CODES: usize = 3;

#[derive(Default)]
pub struct State(Mutex<Option<AbortHandle>>);

impl State {
    pub fn stop(&self) {
        if let Some(t) = self.0.lock().unwrap().take() {
            t.abort();
        }
    }
}

/// A device code and what the person needs to confirm it.
#[derive(Debug, PartialEq)]
pub struct Code {
    device: String,
    pub user: String,
    pub url: String,
    lasts: Duration,
    every: Duration,
}

fn code_of(v: &Value) -> Option<Code> {
    let text = |k: &str| v[k].as_str().filter(|s| !s.is_empty()).map(str::to_string);
    let url = text("verificationUri")?;
    Some(Code {
        device: text("deviceCode")?,
        user: text("userCode")?,
        url: url.trim_start_matches("https://").trim_end_matches('/').to_string(),
        lasts: Duration::from_secs(v["expiresIn"].as_u64().unwrap_or(300)),
        every: Duration::from_secs(v["interval"].as_u64().unwrap_or(2).clamp(1, 60)),
    })
}

/// How a code ended.
enum End {
    SignedIn(Value),
    Expired,
    Refused,
}

pub fn advertise(ctx: &Arc<Ctx>, t: &Arc<Tidal>, f: Frame) {
    match proto::fields(&f.payload).as_slice() {
        ["1"] => {
            let (c, tidal) = (ctx.clone(), t.clone());
            t.signin.stop();
            let task = tokio::spawn(async move {
                if let Err(code) = show_codes(&c, &tidal, f.id).await {
                    log::warn!("sign-in: {}", code.as_str());
                    let _ = c.app_out.send(event("", ""));
                }
            });
            *t.signin.0.lock().unwrap() = Some(task.abort_handle());
        }
        ["0"] => {
            t.signin.stop();
            let _ = ctx.app_out.send(proto::ok(f.id, Vec::new()));
        }
        _ => crate::spot::app::bad_request(ctx, f.id),
    }
}

fn event(code: &str, url: &str) -> Frame {
    Frame { ty: Type::Account as u8, id: 0, payload: proto::join_fields(&["signed_out", "", code, url]) }
}

/// Shows codes until one is confirmed (the account is then signed in). `id`: ADVERTISE's, answered at once.
async fn show_codes(ctx: &Ctx, t: &Tidal, id: u32) -> Result<(), ErrCode> {
    let _ = ctx.app_out.send(proto::ok(id, Vec::new()));
    for _ in 0..CODES {
        let code = t.device_code().await?;
        let _ = ctx.app_out.send(event(&code.user, &code.url));
        match t.confirmed(&code).await? {
            End::SignedIn(v) => return t.signed_in(&ctx.sessions, &v).await,
            End::Expired => {}
            End::Refused => return Err(ErrCode::Refused),
        }
    }
    Err(ErrCode::Offline)
}

impl Tidal {
    async fn device_code(&self) -> Result<Code, ErrCode> {
        if self.servers.id.is_empty() {
            log::warn!("no TIDAL client in this build (tidal.key)");
            return Err(ErrCode::Server);
        }
        let body = form([("client_id", self.servers.id.as_str()), ("scope", SCOPE)].iter());
        let r = self.net.post(&format!("{}/device_authorization", self.servers.auth), body).await;
        let (status, body) = r.map_err(|e| net_code(&e))?;
        if !status.is_success() {
            log::warn!("device_authorization: {}", status.as_u16());
            return Err(ErrCode::Server);
        }
        serde_json::from_slice(&body).ok().as_ref().and_then(code_of).ok_or(ErrCode::Server)
    }

    /// Asks until the code is confirmed, refused or over. A try that got no answer is followed by the next.
    async fn confirmed(&self, code: &Code) -> Result<End, ErrCode> {
        let end = Instant::now() + code.lasts;
        let mut every = code.every;
        while Instant::now() < end {
            tokio::time::sleep(every).await;
            let fields = [("device_code", code.device.as_str()), ("grant_type", GRANT), ("scope", SCOPE)];
            match self.token_request(&fields).await {
                Ok(v) => return Ok(End::SignedIn(v)),
                Err(TokenError::Failed(_)) => {}
                Err(TokenError::Said(why)) => match why.as_str() {
                    "authorization_pending" => {}
                    "slow_down" => every += Duration::from_secs(5),
                    "expired_token" => return Ok(End::Expired),
                    "access_denied" => return Ok(End::Refused),
                    _ => {
                        log::warn!("sign-in refused: {why}");
                        return Err(ErrCode::Server);
                    }
                },
            }
        }
        Ok(End::Expired)
    }
}
