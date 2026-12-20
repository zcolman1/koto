use ring::aead::{Aad, LessSafeKey, Nonce, UnboundKey, CHACHA20_POLY1305};
use ring::rand::{SecureRandom, SystemRandom};
use std::{env, fs, io, path::PathBuf};

fn main() -> io::Result<()> {
    seal("tidal", b"R1TIDAL-v1:")?;
    seal("lastfm", b"R1LASTFM-v1:")
}

fn seal(service: &str, marker: &[u8]) -> io::Result<()> {
    println!("cargo:rerun-if-changed=../{service}.key");
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap()).join(format!("{service}.bin"));
    let input = match fs::read_to_string(format!("../{service}.key")) {
        Ok(s) => s.replace([' ', '\r'], ""),
        Err(e) if e.kind() == io::ErrorKind::NotFound => return fs::write(out, []),
        Err(e) => return Err(e),
    };
    let mut lines = input.lines();
    let id = lines.next().unwrap_or_default();
    let secret = lines.next().unwrap_or_default();
    assert!(
        !id.is_empty() && !secret.is_empty(),
        "expected two lines in {service}.key"
    );
    let mut data = format!("{id}\n{secret}").into_bytes();
    let mut material = [0u8; 44];
    SystemRandom::new().fill(&mut material).unwrap();
    let (key, nonce) = material.split_at(32);
    let key = LessSafeKey::new(UnboundKey::new(&CHACHA20_POLY1305, key).unwrap());
    key.seal_in_place_append_tag(
        Nonce::try_assume_unique_for_key(nonce).unwrap(),
        Aad::empty(),
        &mut data,
    )
    .unwrap();
    fs::write(out, [marker, &material, &data].concat())
}
