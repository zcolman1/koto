//! Writing a big file to the card without filling the R1's memory. Its exFAT driver lets dirty pages outgrow writeback
//! until the kernel kills something (device notes, "Scaled JPEG covers"), and what was written stays in the page cache,
//! pushing out what plays. So a file's bytes are handed to the card as they come, and waited for and dropped from the
//! cache every few MB, as koto's own copies are (src/app/fileop.c).
use std::fs::File;
use std::io;
use std::os::fd::AsRawFd;

/// The bytes written between two syncs: what one file holds in dirty pages at most.
const SYNC_EVERY: u64 = 2 << 20;

/// A file being written from its end on, and how far it is on the card.
pub struct Flusher {
    /// Synced and dropped from the cache up to here.
    synced: u64,
    /// Written up to here.
    at: u64,
}

impl Flusher {
    /// For a file written from `at` on (its length when it is resumed).
    pub fn new(at: u64) -> Flusher {
        Flusher { synced: at, at }
    }

    /// `n` more bytes were written to `f` (blocking).
    pub fn wrote(&mut self, f: &File, n: usize) -> io::Result<()> {
        let from = self.at;
        self.at += n as u64;
        // The card starts on them now, so that the sync below finds little left to wait for. Only a hint.
        // SAFETY: plain system calls on an open fd (here and below).
        unsafe { libc::sync_file_range(f.as_raw_fd(), from as _, n as _, libc::SYNC_FILE_RANGE_WRITE) };
        if self.at - self.synced < SYNC_EVERY {
            return Ok(());
        }
        f.sync_data()?;
        unsafe {
            libc::posix_fadvise(
                f.as_raw_fd(),
                self.synced as _,
                (self.at - self.synced) as _,
                libc::POSIX_FADV_DONTNEED,
            )
        };
        self.synced = self.at;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    /// The bytes are whole whatever the writes' sizes, from the start or after what a part held.
    #[test]
    fn bytes_kept_across_syncs() {
        let path = std::env::temp_dir().join(format!("r1helper-card-{}", std::process::id()));
        let data: Vec<u8> = (0..5 * SYNC_EVERY / 2 + 12345).map(|i| (i * 31 >> 7) as u8).collect();
        let held = 70_001;
        std::fs::write(&path, &data[..held]).unwrap();
        let mut f = std::fs::OpenOptions::new().append(true).open(&path).unwrap();
        let mut card = Flusher::new(held as u64);
        for c in data[held..].chunks(65_537) {
            f.write_all(c).unwrap();
            card.wrote(&f, c.len()).unwrap();
            assert!(card.at - card.synced < SYNC_EVERY);
        }
        assert_eq!(card.at, data.len() as u64);
        assert!(std::fs::read(&path).unwrap() == data);
        std::fs::remove_file(&path).unwrap();
    }
}
