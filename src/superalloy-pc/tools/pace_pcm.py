"""Feed ALSA 512 frames at a time so Unity 5.5 can refill its mixer queue."""

import fcntl
import os
import time


BLOCK_BYTES = 512 * 2 * 2  # 48 kHz, signed 16-bit stereo
BLOCK_NS = round(512 * 1_000_000_000 / 48000)


def main():
    try:
        fcntl.fcntl(0, fcntl.F_SETPIPE_SZ, 4096)
    except OSError:
        pass
    due = time.monotonic_ns()
    block = bytearray()
    try:
        while True:
            chunk = os.read(0, BLOCK_BYTES - len(block))
            block.extend(chunk)
            if chunk and len(block) < BLOCK_BYTES:
                continue
            if block:
                pending = memoryview(block)
                while pending:
                    pending = pending[os.write(1, pending):]
                pending.release()
                block.clear()
            if not chunk:
                break
            now = time.monotonic_ns()
            due = max(due + BLOCK_NS, now + BLOCK_NS // 2)
            time.sleep((due - now) / 1_000_000_000)
    except BrokenPipeError:
        pass


if __name__ == '__main__':
    main()
