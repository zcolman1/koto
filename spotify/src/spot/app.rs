//! App-channel (fd 3) dispatch. Called by main.rs for every frame but HELLO.
//!
//! Handler signatures (each answers on `ctx.app_out` / `ctx.stream_out`, may spawn tasks, replies in any order):
//!   stream::handle(ctx: &Arc<Ctx>, f: Frame)        OPEN/READ/CLOSE from the stream channel and PREPARE/QUALITY here
//!   stream::prepare(ctx, f), stream::quality(ctx, f)   (app channel; reply on ctx.app_out)
//!   library::list(ctx, f), library::cover(ctx, f)   LIST and COVER
//!   library::like(ctx, f), library::pl_edit(ctx, f) LIKE, SAVE_ALBUM and PL_EDIT
//!   library::pl_create(ctx, f)                      PL_CREATE
//!   signin::advertise(ctx, f)                       ADVERTISE
//!   signin::events(ctx: Arc<Ctx>) -> impl Future    spawned by main; forwards account changes as ACCOUNT frames
//!   SIGN_OUT is done in app.rs itself via ctx.sessions.sign_out().await
//!   fake_stream::script(ctx, line: &str) -> bool    a FAKE line; true if it was one of its lines
//!   fake_account::script(ctx, line: &str) -> bool   likewise
//! A stub replies ERR bad_request; state each module needs lives in its `State` (a field of Ctx).
use std::sync::Arc;

use crate::spot::{
    fake_account, fake_stream, library,
    proto::{self, ErrCode, Frame, Type},
    signin, stream, Ctx,
};

pub fn bad_request(ctx: &Ctx, id: u32) {
    let _ = ctx.app_out.send(proto::err(id, ErrCode::BadRequest.as_str(), "bad request"));
}

pub fn handle(ctx: &Arc<Ctx>, f: Frame) {
    let ty = f.ty;
    if ty == Type::List as u8 {
        library::list(ctx, f)
    } else if ty == Type::Cover as u8 {
        library::cover(ctx, f)
    } else if ty == Type::Like as u8 || ty == Type::SaveAlbum as u8 || ty == Type::Follow as u8 {
        library::like(ctx, f)
    } else if ty == Type::PlEdit as u8 {
        library::pl_edit(ctx, f)
    } else if ty == Type::PlCreate as u8 {
        library::pl_create(ctx, f)
    } else if ty == Type::Advertise as u8 {
        signin::advertise(ctx, f)
    } else if ty == Type::SignOut as u8 {
        let c = ctx.clone();
        tokio::spawn(async move {
            match &c.tidal {
                Some(t) => t.sign_out(&c.sessions).await,
                None => c.sessions.sign_out().await,
            }
            let _ = c.app_out.send(proto::ok(f.id, Vec::new()));
        });
    } else if ty == Type::Prepare as u8 {
        stream::prepare(ctx, f)
    } else if ty == Type::Quality as u8 {
        stream::quality(ctx, f)
    } else if ty == Type::Fake as u8 {
        fake(ctx, f)
    } else {
        bad_request(ctx, f.id)
    }
}

/// A FAKE line goes to the stream script handler, then the account one; only with --fake.
fn fake(ctx: &Arc<Ctx>, f: Frame) {
    let line = String::from_utf8_lossy(&f.payload).into_owned();
    if ctx.fake.is_some() && (fake_stream::script(ctx, &line) || fake_account::script(ctx, &line)) {
        let _ = ctx.app_out.send(proto::ok(f.id, Vec::new()));
    } else {
        bad_request(ctx, f.id)
    }
}
