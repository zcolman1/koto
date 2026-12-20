//! A stream's block cache and read-ahead plan, and the file choice and header parsing (pure, no I/O).
//! Used by stream.rs (the fetcher task and READ, under the stream's lock) and fetch.rs.
use std::collections::{HashMap, HashSet, VecDeque};

use librespot_core::FileId;
use librespot_metadata::audio::AudioFileFormat;

pub const BLOCK: usize = 32 * 1024;
/// The LRU of recently read blocks.
pub const BLOCKS: usize = 16;
/// Spotify's header before the Ogg stream; READ offsets start after it.
pub const HEADER_END: u64 = 0xa7;

/// The most read ahead: lossless audio's 25 s would be 4.4 MB of the R1's 64 MB.
const AHEAD_MAX: usize = 2 << 20;

/// 25 s of the bitrate, at most AHEAD_MAX.
pub fn readahead_bytes(kbps: u32) -> usize {
    (kbps as usize * 1000 / 8 * 25).min(AHEAD_MAX)
}

/// One stream's blocks. Block `b` holds the decrypted bytes `[b * BLOCK, (b + 1) * BLOCK)` after the header.
/// Blocks read are kept in an LRU of `BLOCKS`; blocks fetched but not read yet (the read-ahead, and
/// PREPARE's blocks) are kept apart, at most one read-ahead's worth plus PREPARE's three, the ones
/// furthest from the read place dropped first.
pub struct Cache {
    size: u64,
    ahead: u64,
    blocks: HashMap<u64, Vec<u8>>,
    /// Blocks read, least recently read first.
    read: VecDeque<u64>,
    /// Blocks fetched and not read yet.
    unread: HashSet<u64>,
    in_flight: HashSet<u64>,
    /// The block of the latest `get`: the read place.
    at: u64,
}

const PREPARED: usize = 3;

impl Cache {
    /// `size`: the bytes after the header; `kbps`: the file's bitrate, for the read-ahead.
    pub fn new(size: u64, kbps: u32) -> Cache {
        Cache {
            size,
            ahead: readahead_bytes(kbps) as u64,
            blocks: HashMap::new(),
            read: VecDeque::new(),
            unread: HashSet::new(),
            in_flight: HashSet::new(),
            at: 0,
        }
    }

    fn ahead_blocks(&self) -> u64 {
        self.ahead.div_ceil(BLOCK as u64)
    }

    /// The bytes from `offset` to the end of its block (at most `len`); empty at or past the end.
    /// Moves the read place to `offset` (hit or miss) and the block to the front of the LRU.
    pub fn get(&mut self, offset: u64, len: usize) -> Option<&[u8]> {
        if offset >= self.size {
            return Some(&[]);
        }
        let b = offset / BLOCK as u64;
        self.at = b;
        if !self.blocks.contains_key(&b) {
            return None;
        }
        if self.unread.remove(&b) {
            self.read.push_back(b);
            if self.read.len() > BLOCKS {
                if let Some(old) = self.read.pop_front() {
                    self.blocks.remove(&old);
                }
            }
        } else if let Some(i) = self.read.iter().position(|&x| x == b) {
            self.read.remove(i);
            self.read.push_back(b);
        }
        let data = &self.blocks[&b];
        let start = (offset - b * BLOCK as u64) as usize;
        let end = data.len().min(start.saturating_add(len));
        Some(data.get(start..end).unwrap_or(&[]))
    }

    pub fn insert(&mut self, block: u64, data: Vec<u8>) {
        if block * BLOCK as u64 >= self.size {
            return;
        }
        if self.blocks.insert(block, data).is_none() {
            self.unread.insert(block);
        }
        let cap = self.ahead_blocks() as usize + PREPARED;
        if self.unread.len() <= cap {
            return;
        }
        // Too many unread: drop those outside the read-ahead window, furthest from the read place first.
        let (lo, hi) = (self.at, self.at + self.ahead_blocks());
        let mut out: Vec<u64> = self.unread.iter().copied().filter(|&b| b < lo || b > hi).collect();
        out.sort_by_key(|&b| std::cmp::Reverse(b.abs_diff(self.at)));
        for b in out.into_iter().take(self.unread.len() - cap) {
            self.unread.remove(&b);
            self.blocks.remove(&b);
        }
    }

    /// The read-ahead window from `read_at`: its first and last block (None at or past the end).
    fn window(&self, read_at: u64) -> Option<(u64, u64)> {
        if read_at >= self.size {
            return None;
        }
        let last = ((read_at + self.ahead - 1) / BLOCK as u64).min((self.size - 1) / BLOCK as u64);
        Some((read_at / BLOCK as u64, last))
    }

    /// Blocks to fetch next, nearest first: `read_at`'s block, then on to `read_at` + the read-ahead;
    /// never past the end, never ones held or in flight.
    pub fn wanted(&self, read_at: u64) -> Vec<u64> {
        let Some((first, last)) = self.window(read_at) else { return Vec::new() };
        (first..=last).filter(|b| !self.blocks.contains_key(b) && !self.in_flight.contains(b)).collect()
    }

    /// Time to fetch: `read_at`'s block is missing, or the window from it is under half held.
    pub fn low(&self, read_at: u64) -> bool {
        let Some((first, last)) = self.window(read_at) else { return false };
        let held = (first..=last).filter(|b| self.blocks.contains_key(b)).count() as u64;
        !self.blocks.contains_key(&first) || held * 2 < last - first + 1
    }

    pub fn holds(&self, block: u64) -> bool {
        self.blocks.contains_key(&block)
    }

    /// The last block's index.
    pub fn last_block(&self) -> u64 {
        self.size.saturating_sub(1) / BLOCK as u64
    }

    pub fn mark_in_flight(&mut self, block: u64) {
        self.in_flight.insert(block);
    }

    pub fn clear_in_flight(&mut self, block: u64) {
        self.in_flight.remove(&block);
    }
}

/// The bitrate of an Ogg Vorbis format.
pub fn ogg_kbps(f: AudioFileFormat) -> Option<u32> {
    match f {
        AudioFileFormat::OGG_VORBIS_320 => Some(320),
        AudioFileFormat::OGG_VORBIS_160 => Some(160),
        AudioFileFormat::OGG_VORBIS_96 => Some(96),
        _ => None,
    }
}

/// The Ogg Vorbis file to play: the bitrate asked, else the next lower, else the next higher.
pub fn pick_format(files: &[(AudioFileFormat, FileId)], kbps: u32) -> Option<(AudioFileFormat, FileId)> {
    let ogg = files.iter().filter_map(|&(f, id)| ogg_kbps(f).map(|k| (k, f, id)));
    let lower = ogg.clone().filter(|&(k, ..)| k <= kbps).max_by_key(|&(k, ..)| k);
    let higher = ogg.filter(|&(k, ..)| k > kbps).min_by_key(|&(k, ..)| k);
    lower.or(higher).map(|(_, f, id)| (f, id))
}

/// The header's normalisation at offset 144: track gain (dB), track peak, album gain, album peak.
pub fn gain(header: &[u8]) -> Option<[f32; 4]> {
    let g = header.get(144..160)?;
    let f = |i: usize| f32::from_le_bytes([g[i], g[i + 1], g[i + 2], g[i + 3]]);
    Some([f(0), f(4), f(8), f(12)])
}

#[cfg(test)]
mod tests {
    use super::*;

    const MB: u64 = 1_000_000;

    /// Fetch everything `wanted(at)` names, as the fetcher would.
    fn fill(c: &mut Cache, at: u64) -> Vec<u64> {
        let w = c.wanted(at);
        for &b in &w {
            let n = (c.size - b * BLOCK as u64).min(BLOCK as u64) as usize;
            c.insert(b, vec![b as u8; n]);
        }
        w
    }

    /// A READ at `at`: the place moves there, then the read-ahead around it is filled.
    fn read(c: &mut Cache, at: u64) -> Vec<u64> {
        let _ = c.get(at, 1);
        let w = fill(c, at);
        assert!(c.get(at, 1).is_some(), "read at {at} served");
        w
    }

    fn held(c: &Cache, b: u64) -> bool {
        c.blocks.contains_key(&b)
    }

    #[test]
    fn wanted_from_start() {
        let c = Cache::new(10 * MB, 320);
        let w = c.wanted(0);
        assert_eq!(&w[..3], &[0, 1, 2]);
        assert_eq!(w, (0..31).collect::<Vec<u64>>());
        assert!(w.len() as u64 * BLOCK as u64 >= readahead_bytes(320) as u64);
        assert!((w.len() as u64 - 1) * (BLOCK as u64) < readahead_bytes(320) as u64);
    }

    #[test]
    fn wanted_skips_held_and_in_flight() {
        let mut c = Cache::new(10 * MB, 320);
        c.insert(1, vec![0; BLOCK]);
        c.mark_in_flight(2);
        let w = c.wanted(0);
        assert_eq!(&w[..3], &[0, 3, 4]);
        c.clear_in_flight(2);
        assert_eq!(&c.wanted(0)[..3], &[0, 2, 3]);
    }

    #[test]
    fn get_within_block_only() {
        let mut c = Cache::new(10 * MB, 320);
        c.insert(0, (0..BLOCK).map(|i| i as u8).collect());
        let b = c.get(BLOCK as u64 - 10, 100).expect("held");
        assert_eq!(b.len(), 10);
        assert_eq!(b[0], (BLOCK - 10) as u8);
        assert_eq!(c.get(5, 3), Some(&[5u8, 6, 7][..]));
        assert_eq!(c.get(BLOCK as u64, 1), None);
    }

    #[test]
    fn lru_evicts_oldest_read() {
        let mut c = Cache::new(10 * MB, 320);
        for i in 0..17u64 {
            read(&mut c, i * BLOCK as u64);
        }
        assert!(!held(&c, 0), "the first read block is gone");
        for b in 1..17 {
            assert!(held(&c, b), "read block {b} kept");
        }
        // The read-ahead past block 16: 16..=46, all kept.
        for b in 17..=46 {
            assert!(held(&c, b), "read-ahead block {b} kept");
        }
        assert!(c.wanted(16 * BLOCK as u64).is_empty());
    }

    #[test]
    fn cache_far_seek_and_back() {
        let mut c = Cache::new(10 * MB, 320);
        // The decoder's open: block 0, then 1.
        read(&mut c, 0);
        read(&mut c, BLOCK as u64);
        // A seek to 9 MB asks only for the blocks from there.
        let far = 9 * MB;
        let fb = far / BLOCK as u64;
        let w = read(&mut c, far);
        assert_eq!(w.first(), Some(&fb));
        assert!(w.iter().all(|&b| b >= fb && b <= fb + 31), "{w:?}");
        // Blocks 0 and 1 stay in the LRU: reading them again is a hit.
        let _ = c.get(64 * 1024, 1);
        assert!(held(&c, 0) && held(&c, 1));
        // The seek back to 64 KiB: only blocks from 2 on, around the new place.
        let w = c.wanted(64 * 1024);
        assert_eq!(w.first(), Some(&2));
        assert!(w.iter().all(|&b| (2..=32).contains(&b)), "{w:?}");
        fill(&mut c, 64 * 1024);
        let misses = [0u64, 1].iter().filter(|&&b| c.get(b * BLOCK as u64, 1).is_none()).count();
        assert!(misses <= 2);
        assert_eq!(misses, 0);
        // Memory stays bounded: the read LRU plus one read-ahead set and the prepared blocks.
        assert!(c.blocks.len() <= BLOCKS + 31 + 3, "{} blocks", c.blocks.len());
    }

    #[test]
    fn end_of_file() {
        let size = 10 * BLOCK as u64 + 100;
        let mut c = Cache::new(size, 320);
        let w = c.wanted(size - 50);
        assert_eq!(w, vec![10]);
        assert!(c.wanted(0).iter().all(|&b| b <= 10));
        assert!(c.wanted(size).is_empty());
        c.insert(10, vec![7; 100]);
        assert_eq!(c.get(size, 10), Some(&[][..]));
        assert_eq!(c.get(size + 5, 10), Some(&[][..]));
        assert_eq!(c.get(size - 50, 100).map(|b| b.len()), Some(50));
    }

    #[test]
    fn low_until_half_full() {
        let mut c = Cache::new(10 * MB, 320);
        assert!(c.low(0), "nothing held");
        fill(&mut c, 0);
        assert!(!c.low(0), "full");
        // 15 of the 31 blocks read past: the window from block 15 holds 16 of 31.
        assert!(!c.low(15 * BLOCK as u64));
        // From block 16 it holds 15 of 31: under half.
        assert!(c.low(16 * BLOCK as u64));
        // The read place's own block missing is always low.
        let mut c = Cache::new(10 * MB, 320);
        for b in 1..31 {
            c.insert(b, vec![0; BLOCK]);
        }
        assert!(c.low(0));
    }

    #[test]
    fn readahead_scales() {
        assert_eq!(readahead_bytes(320), 1_000_000);
        assert_eq!(readahead_bytes(160), 500_000);
        assert_eq!(readahead_bytes(96), 300_000);
    }

    #[test]
    fn pick_format_fallbacks() {
        use AudioFileFormat::*;
        let id = |n: u8| FileId([n; 20]);
        assert_eq!(pick_format(&[(OGG_VORBIS_160, id(1)), (OGG_VORBIS_96, id(2))], 320), Some((OGG_VORBIS_160, id(1))));
        assert_eq!(pick_format(&[(OGG_VORBIS_320, id(3))], 96), Some((OGG_VORBIS_320, id(3))));
        assert_eq!(pick_format(&[(OGG_VORBIS_160, id(1)), (OGG_VORBIS_320, id(3))], 160), Some((OGG_VORBIS_160, id(1))));
        assert_eq!(pick_format(&[(OGG_VORBIS_320, id(3)), (OGG_VORBIS_96, id(2))], 160), Some((OGG_VORBIS_96, id(2))));
        assert_eq!(pick_format(&[(OGG_VORBIS_320, id(3)), (OGG_VORBIS_160, id(1))], 96), Some((OGG_VORBIS_160, id(1))));
        assert_eq!(pick_format(&[(AAC_24, id(4)), (MP3_320, id(5))], 320), None);
    }

    #[test]
    fn gain_parses() {
        let mut h = vec![0u8; HEADER_END as usize];
        for (i, v) in [-1.01f32, 0.856, -1.23, 1.013].iter().enumerate() {
            h[144 + 4 * i..148 + 4 * i].copy_from_slice(&v.to_le_bytes());
        }
        assert_eq!(gain(&h), Some([-1.01, 0.856, -1.23, 1.013]));
        assert_eq!(gain(&h[..100]), None);
    }
}
