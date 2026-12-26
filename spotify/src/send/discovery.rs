//! Announcements to 224.0.0.167:<port> and to the interface's broadcast address (some APs drop 224.0.0.x between
//! Wi-Fi clients, but deliver a broadcast). We announce in a short burst at start, every ANNOUNCE_PERIOD after
//! that, and again when we hear a peer (the LocalSend app answers any multicast it hears with an HTTP POST /register to the sender, so the phone
//! registers with us over plain HTTP). We never reply over HTTPS and never send announce:false.
use std::{
    collections::HashMap,
    net::{Ipv4Addr, SocketAddrV4},
    sync::Arc,
    time::{Duration, Instant},
};

use serde::{Deserialize, Serialize};
use tokio::{net::UdpSocket, time::sleep_until};

use crate::send::{dto::Info, session::Ctx};

const GROUP: Ipv4Addr = Ipv4Addr::new(224, 0, 0, 167);
/// Announce burst offsets after start.
const BURST_MS: [u64; 3] = [100, 500, 2000];
/// At most one re-announce per fingerprint in this time.
const REANNOUNCE_GAP: Duration = Duration::from_secs(10);
/// The most peers remembered (by anyone on the LAN, at line rate): the one heard longest ago makes room.
pub const PEER_CAP: usize = 64;
/// The longest fingerprint or alias remembered: PEER_CAP of a register body's 1 MB would be all the R1's memory.
const PEER_TEXT_MAX: usize = 1024;
/// At most one re-announce in this time whoever is heard: a flood of new fingerprints is not answered in kind.
const REANNOUNCE_ANY_GAP: Duration = Duration::from_secs(1);
/// The app hears of a new peer (or a new alias) at most this many at once, then one every EVENT_EVERY: it logs them.
const EVENT_BURST: u32 = 8;
const EVENT_EVERY: Duration = Duration::from_secs(5);
/// Announce this often after the burst: the AP drops multicast, and the apps never answer unless they hear us.
const ANNOUNCE_PERIOD: Duration = Duration::from_secs(5);

/// The discovery's settings.
pub struct Cfg {
    pub ip: Ipv4Addr,
    pub port: u16,
    pub info: Info,
    /// Told of each peer heard (`Ctx::peer`).
    pub ctx: Arc<Ctx>,
}

/// What a received multicast message means.
#[derive(Debug, PartialEq, Eq)]
pub enum Heard {
    Ignore,
    Peer { fingerprint: String, alias: String, reannounce: bool },
}

/// A budget of events: `burst` at once, then one more every `every`.
pub struct Budget {
    burst: u32,
    every: Duration,
    spent: u32,
    at: Option<Instant>,
}

impl Budget {
    pub const fn new(burst: u32, every: Duration) -> Budget {
        Budget { burst, every, spent: 0, at: None }
    }

    /// Whether one may happen at `now` (spent then).
    pub fn take(&mut self, now: Instant) -> bool {
        let at = *self.at.get_or_insert(now);
        let back = (now.saturating_duration_since(at).as_millis() / self.every.as_millis().max(1)) as u32;
        if back >= self.spent {
            (self.spent, self.at) = (0, Some(now));
        } else {
            self.spent -= back;
            self.at = Some(at + self.every * back);
        }
        if self.spent >= self.burst {
            return false;
        }
        self.spent += 1;
        true
    }
}

/// A map of at most PEER_CAP peers by fingerprint: a new one beyond it replaces the one heard longest ago.
fn remember<V>(map: &mut HashMap<String, (Instant, V)>, now: Instant, fp: &str, v: V) {
    if !map.contains_key(fp) && map.len() >= PEER_CAP {
        if let Some(old) = map.iter().min_by_key(|(_, (t, _))| *t).map(|(k, _)| k.clone()) {
            map.remove(&old);
        }
    }
    map.insert(fp.to_string(), (now, v));
}

/// Which peers the app has been told of: an event only for a new peer or a changed alias, within EVENT_BURST and
/// EVENT_EVERY.
pub struct PeerLog {
    told: HashMap<String, (Instant, String)>,
    budget: Budget,
}

impl Default for PeerLog {
    fn default() -> PeerLog {
        PeerLog { told: HashMap::new(), budget: Budget::new(EVENT_BURST, EVENT_EVERY) }
    }
}

impl PeerLog {
    /// Whether the app hears of `alias` (fingerprint `fp`) now.
    pub fn tell(&mut self, now: Instant, fp: &str, alias: &str) -> bool {
        if fp.len() > PEER_TEXT_MAX || alias.len() > PEER_TEXT_MAX {
            return false;
        }
        if let Some((t, a)) = self.told.get_mut(fp) {
            if a == alias {
                *t = now;
                return false;
            }
        }
        if !self.budget.take(now) {
            return false; // not remembered: told when the budget allows
        }
        remember(&mut self.told, now, fp, alias.to_string());
        true
    }

    #[cfg(test)]
    pub fn len(&self) -> usize {
        self.told.len()
    }
}

/// The peers heard so far (when each was last re-announced to), for the re-announce rate limit.
pub struct Peers {
    last: HashMap<String, (Instant, ())>,
    any: Option<Instant>,
}

impl Default for Peers {
    fn default() -> Peers {
        Peers { last: HashMap::new(), any: None }
    }
}

/// The parts of a peer's message that matter; everything else may be missing or null.
#[derive(Deserialize)]
struct Msg {
    fingerprint: Option<String>,
    alias: Option<String>,
}

impl Peers {
    pub fn heard(&mut self, now: Instant, msg: &[u8], own_fp: &str) -> Heard {
        let Ok(m) = serde_json::from_slice::<Msg>(msg) else { return Heard::Ignore };
        let (Some(fp), Some(alias)) = (m.fingerprint, m.alias) else { return Heard::Ignore };
        if fp.is_empty() || fp == own_fp {
            return Heard::Ignore;
        }
        let due = self.last.get(&fp).map_or(true, |(t, _)| now.saturating_duration_since(*t) >= REANNOUNCE_GAP)
            && self.any.is_none_or(|t| now.saturating_duration_since(t) >= REANNOUNCE_ANY_GAP);
        if due {
            remember(&mut self.last, now, &fp, ());
            self.any = Some(now);
        }
        Heard::Peer { fingerprint: fp, alias, reannounce: due }
    }

    #[cfg(test)]
    fn len(&self) -> usize {
        self.last.len()
    }
}

#[derive(Serialize)]
struct Announce<'a> {
    #[serde(flatten)]
    info: &'a Info,
    announce: bool,
}

/// The multicast message: our info plus `announce: true`.
pub fn announce_json(info: &Info) -> Vec<u8> {
    serde_json::to_vec(&Announce { info, announce: true }).unwrap_or_default()
}

/// When the n-th scheduled announce is due, from the start: the burst, then one every ANNOUNCE_PERIOD.
fn announce_offset(n: usize) -> Duration {
    match BURST_MS.get(n) {
        Some(ms) => Duration::from_millis(*ms),
        None => Duration::from_millis(BURST_MS[BURST_MS.len() - 1]) + ANNOUNCE_PERIOD * (n - BURST_MS.len() + 1) as u32,
    }
}

/// The broadcast address for `ip` out of the interfaces (address, netmask, broadcast address); 255.255.255.255 when
/// `ip` is not among them.
fn pick_broadcast(ip: Ipv4Addr, ifaces: &[(Ipv4Addr, Ipv4Addr, Option<Ipv4Addr>)]) -> Ipv4Addr {
    match ifaces.iter().find(|i| i.0 == ip) {
        Some((_, _, Some(b))) => *b,
        Some((_, mask, None)) => Ipv4Addr::from(u32::from(ip) | !u32::from(*mask)),
        None => Ipv4Addr::BROADCAST,
    }
}

/// The IPv4 interfaces as (address, netmask, broadcast address).
fn interfaces() -> Vec<(Ipv4Addr, Ipv4Addr, Option<Ipv4Addr>)> {
    let mut out = Vec::new();
    let mut head: *mut libc::ifaddrs = std::ptr::null_mut();
    // SAFETY: getifaddrs fills a list that freeifaddrs releases; the entries are only read while it lives.
    unsafe {
        if libc::getifaddrs(&mut head) != 0 {
            return out;
        }
        let v4 = |sa: *const libc::sockaddr| {
            if sa.is_null() || (*sa).sa_family as i32 != libc::AF_INET {
                return None;
            }
            Some(Ipv4Addr::from(u32::from_be((*(sa as *const libc::sockaddr_in)).sin_addr.s_addr)))
        };
        let mut p = head;
        while !p.is_null() {
            let a = &*p;
            if let (Some(addr), Some(mask)) = (v4(a.ifa_addr), v4(a.ifa_netmask)) {
                let b = if a.ifa_flags & libc::IFF_BROADCAST as u32 != 0 { v4(a.ifa_ifu) } else { None };
                out.push((addr, mask, b));
            }
            p = a.ifa_next;
        }
        libc::freeifaddrs(head);
    }
    out
}

fn socket(cfg: &Cfg) -> std::io::Result<UdpSocket> {
    use socket2::{Domain, Protocol, Socket, Type};
    let s = Socket::new(Domain::IPV4, Type::DGRAM, Some(Protocol::UDP))?;
    s.set_reuse_address(true)?;
    s.set_broadcast(true)?;
    s.set_nonblocking(true)?;
    s.bind(&SocketAddrV4::new(Ipv4Addr::UNSPECIFIED, cfg.port).into())?;
    s.join_multicast_v4(&GROUP, &cfg.ip)?;
    s.set_multicast_if_v4(&cfg.ip)?;
    s.set_multicast_loop_v4(true)?;
    UdpSocket::from_std(s.into())
}

/// Runs the discovery. A socket that cannot be made ends it (logged; the server keeps running); a failed send or
/// receive (ENOBUFS during a large transfer, say) is logged and it goes on.
pub async fn run(cfg: Cfg) {
    let sock = match socket(&cfg) {
        Ok(s) => s,
        Err(e) => return eprintln!("r1send: multicast: {e}"),
    };
    let bcast = pick_broadcast(cfg.ip, &interfaces());
    let dests = [SocketAddrV4::new(GROUP, cfg.port), SocketAddrV4::new(bcast, cfg.port)];
    let msg = announce_json(&cfg.info);
    let start = tokio::time::Instant::now();
    let mut sent = 0;
    let mut peers = Peers::default();
    let mut buf = [0u8; 2048];
    loop {
        let mut announce = false;
        tokio::select! {
            _ = sleep_until(start + announce_offset(sent)) => {
                sent += 1;
                announce = true;
            }
            r = sock.recv_from(&mut buf) => match r {
                Ok((n, _)) => {
                    if let Heard::Peer { fingerprint, alias, reannounce } =
                        peers.heard(Instant::now(), &buf[..n], &cfg.info.fingerprint)
                    {
                        cfg.ctx.peer(&fingerprint, &alias);
                        announce = reannounce;
                    }
                }
                Err(e) => {
                    eprintln!("r1send: multicast receive: {e}");
                    tokio::time::sleep(Duration::from_secs(1)).await; // not a busy loop on an error that stays
                }
            }
        }
        if announce {
            for dest in dests {
                if let Err(e) = sock.send_to(&msg, dest).await {
                    eprintln!("r1send: announce to {dest}: {e}");
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn m(fp: &str) -> Vec<u8> {
        format!(r#"{{"alias":"Pixel","fingerprint":"{fp}","announce":true}}"#).into_bytes()
    }

    #[test]
    fn oversized_peers_are_not_remembered() {
        let (mut log, now) = (PeerLog::default(), Instant::now());
        let big = "x".repeat(PEER_TEXT_MAX + 1);
        assert!(!log.tell(now, "f", &big) && !log.tell(now, &big, "Phone"));
        assert_eq!(log.len(), 0);
        assert!(log.tell(now, "f", "Phone"));
    }

    #[test]
    fn heard_own_ignored() {
        assert_eq!(Peers::default().heard(Instant::now(), &m("me"), "me"), Heard::Ignore);
    }

    #[test]
    fn heard_bad_json_ignored() {
        let mut p = Peers::default();
        let t = Instant::now();
        assert_eq!(p.heard(t, b"nope", "me"), Heard::Ignore);
        assert_eq!(p.heard(t, br#"{"alias":"x"}"#, "me"), Heard::Ignore);
        assert_eq!(p.heard(t, br#"{"fingerprint":null,"alias":"x"}"#, "me"), Heard::Ignore);
    }

    #[test]
    fn heard_peer_reannounces() {
        let r = Peers::default().heard(Instant::now(), &m("A"), "me");
        assert_eq!(r, Heard::Peer { fingerprint: "A".into(), alias: "Pixel".into(), reannounce: true });
    }

    #[test]
    fn heard_rate_limited() {
        let mut p = Peers::default();
        let t = Instant::now();
        p.heard(t, &m("A"), "me");
        let re = |h| matches!(h, Heard::Peer { reannounce: true, .. });
        assert!(!re(p.heard(t + Duration::from_secs(5), &m("A"), "me")));
        assert!(re(p.heard(t + Duration::from_secs(10), &m("A"), "me")));
    }

    #[test]
    fn heard_two_peers_independent() {
        let mut p = Peers::default();
        let t = Instant::now();
        p.heard(t, &m("A"), "me");
        let r = p.heard(t + Duration::from_secs(1), &m("B"), "me");
        assert_eq!(r, Heard::Peer { fingerprint: "B".into(), alias: "Pixel".into(), reannounce: true });
        // Within a second of any re-announce, a new peer waits for the next scheduled one.
        let r = p.heard(t + Duration::from_millis(1500), &m("C"), "me");
        assert!(matches!(r, Heard::Peer { reannounce: false, .. }), "{r:?}");
    }

    #[test]
    fn peers_capped_oldest_out() {
        // A flood of new fingerprints at line rate: the table stays at the cap.
        let mut p = Peers::default();
        let t = Instant::now();
        for i in 0..10_000u64 {
            p.heard(t + Duration::from_secs(i), &m(&format!("fp{i}")), "me");
        }
        assert_eq!(p.len(), PEER_CAP);
        // The newest are kept, the oldest went: a peer heard recently is still rate-limited.
        let last = t + Duration::from_secs(9_999);
        assert!(matches!(p.heard(last + Duration::from_secs(1), &m("fp9999"), "me"), Heard::Peer { reannounce: false, .. }));
        assert!(matches!(p.heard(last + Duration::from_secs(2), &m("fp0"), "me"), Heard::Peer { reannounce: true, .. }));
    }

    #[test]
    fn peer_log_new_or_changed_only() {
        let mut l = PeerLog::default();
        let t = Instant::now();
        assert!(l.tell(t, "A", "Pixel"));
        for i in 1..100 {
            assert!(!l.tell(t + Duration::from_millis(i), "A", "Pixel")); // the same announce, again and again
        }
        assert!(l.tell(t + Duration::from_secs(1), "A", "Pixel 7")); // renamed
        assert!(l.tell(t + Duration::from_secs(1), "B", "iPhone"));
    }

    #[test]
    fn peer_log_flood_bounded() {
        // Distinct fingerprints every millisecond for 100 s: the burst, then one every EVENT_EVERY; the map capped.
        let mut l = PeerLog::default();
        let t = Instant::now();
        let told = (0..100_000u64).filter(|i| l.tell(t + Duration::from_millis(*i), &format!("fp{i}"), "x")).count();
        assert!(told as u32 <= EVENT_BURST + 20 + 1, "{told}");
        assert!(told as u32 >= EVENT_BURST + 19, "{told}");
        assert!(l.len() <= PEER_CAP);
    }

    #[test]
    fn budget_refills() {
        let mut b = Budget::new(2, Duration::from_secs(10));
        let t = Instant::now();
        assert!(b.take(t) && b.take(t) && !b.take(t));
        assert!(!b.take(t + Duration::from_secs(9)));
        assert!(b.take(t + Duration::from_secs(10)) && !b.take(t + Duration::from_secs(10)));
        assert!(b.take(t + Duration::from_secs(100)) && b.take(t + Duration::from_secs(100)));
        assert!(!b.take(t + Duration::from_secs(100)));
    }

    fn ip(a: u8, b: u8, c: u8, d: u8) -> Ipv4Addr {
        Ipv4Addr::new(a, b, c, d)
    }

    #[test]
    fn broadcast_from_netmask() {
        let l = [(ip(10, 0, 0, 2), ip(255, 0, 0, 0), None), (ip(192, 168, 0, 5), ip(255, 255, 255, 0), None)];
        assert_eq!(pick_broadcast(ip(192, 168, 0, 5), &l), ip(192, 168, 0, 255));
    }

    #[test]
    fn broadcast_prefers_ifa_broadaddr() {
        let l = [(ip(192, 168, 0, 5), ip(255, 255, 255, 0), Some(ip(192, 168, 0, 254)))];
        assert_eq!(pick_broadcast(ip(192, 168, 0, 5), &l), ip(192, 168, 0, 254));
    }

    #[test]
    fn broadcast_fallback_when_ip_not_found() {
        let l = [(ip(192, 168, 0, 5), ip(255, 255, 255, 0), None)];
        assert_eq!(pick_broadcast(ip(10, 1, 1, 1), &l), Ipv4Addr::BROADCAST);
    }

    #[test]
    fn announce_schedule_burst_then_periodic() {
        let ms: Vec<u128> = (0..6).map(|n| announce_offset(n).as_millis()).collect();
        assert_eq!(ms, [100, 500, 2000, 7000, 12000, 17000]);
    }

    #[test]
    fn announce_json() {
        let v: serde_json::Value = serde_json::from_slice(&super::announce_json(&Info::r1("HiBy R1", "ab12", 53317))).unwrap();
        assert_eq!(v["announce"], true);
        assert_eq!(v["protocol"], "http");
        assert_eq!(v["port"], 53317);
        assert_eq!(v["fingerprint"], "ab12");
        assert_eq!(v["alias"], "HiBy R1");
        assert_eq!(v["deviceType"], "headless");
    }
}
