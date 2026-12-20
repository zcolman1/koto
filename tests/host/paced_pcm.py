"""The paced PCM of the host checks: a FIFO that the app's ALSA file PCM writes to (R1_PCM=file:'<fifo>',raw),
read here at a track's rate, so playback takes real time (the null PCM plays a file out in a moment).

The FIFO is opened once, read-write, before the app starts, and held until close(): open() does not wait for
a writer, the pipe size is set while the pipe is still empty (F_SETPIPE_SZ fails with EBUSY once it holds more
than the new size), and the app's closes and reopens of its PCM never leave the pipe without a reader (a write
then fails with EPIPE, a later open for writing waits for ever) or give the reader an end of file.
"""
import fcntl
import os
from pathlib import Path
import select
import threading
import time

PIPE_BYTES = 4096  # a small pipe: the engine's writes block soon, so a pause is heard soon


class PacedFifo:
    """A FIFO at `path` (made afresh), read at `rate` bytes a second until close(). pcm: the R1_PCM value; got: the
    bytes read so far."""

    def __init__(self, path, rate):
        self.path = Path(path)
        self.path.unlink(missing_ok=True)
        os.mkfifo(self.path)
        self.pcm = f"file:'{self.path}',raw"
        self.rate = rate
        self.got = 0
        self.fd = os.open(self.path, os.O_RDWR | os.O_NONBLOCK)
        try:
            fcntl.fcntl(self.fd, fcntl.F_SETPIPE_SZ, PIPE_BYTES)
        except OSError:
            pass  # the default pipe size: paced more loosely, still paced
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self):
        due = time.monotonic()
        while not self.stop.is_set():
            try:
                ready, _, _ = select.select([self.fd], [], [], 0.1)
                if not ready:
                    continue
                chunk = os.read(self.fd, 4096)
                self.got += len(chunk)
            except BlockingIOError:
                continue
            except OSError:
                time.sleep(0.01)  # never end the reader: the app would block on a full pipe
                continue
            # The chunk plays from `due` (or now, after a gap); the next read waits until it has played.
            now = time.monotonic()
            due = max(due, now) + len(chunk) / self.rate
            if due > now:
                time.sleep(due - now)

    def close(self):
        self.stop.set()
        self.thread.join(timeout=2)
        os.close(self.fd)
