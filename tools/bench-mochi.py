"""Windows, unbuffered + write-through. Create a unique delete-on-close test file."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import mmap
import os
import random
import time
import uuid

parser = argparse.ArgumentParser()
parser.add_argument("drive", help="Mochi drive letter, e.g. D:")
parser.add_argument("--small-only", action="store_true")
args = parser.parse_args()
if len(args.drive) != 2 or args.drive[1] != ":" or not args.drive[0].isalpha():
    parser.error("Expected a drive letter followed by a colon")
kernel = c.WinDLL("kernel32", use_last_error=True)
kernel.CreateFileW.restype = w.HANDLE


def test(block, count, shuffle=False):
    path = os.path.join(args.drive + os.sep, "mochi-" + uuid.uuid4().hex + ".tmp")
    order = list(range(count))
    if shuffle:
        random.Random(42).shuffle(order)
    data = [os.urandom(block) for _ in order]
    with mmap.mmap(-1, block) as buf:
        address = c.c_void_p(c.addressof(c.c_char.from_buffer(buf)))
        # GENERIC_READ | GENERIC_WRITE, CREATE_NEW, WRITE_THROUGH | NO_BUFFERING
        # | DELETE_ON_CLOSE | FILE_ATTRIBUTE_NORMAL
        h = kernel.CreateFileW(path, 0xc0000000, 0, None, 1, 0xa4000080, None)
        if h == w.HANDLE(-1).value:
            raise c.WinError(c.get_last_error())
        handle = w.HANDLE(h)
        try:
            actual = w.DWORD()
            for op in (kernel.WriteFile, kernel.ReadFile):
                if op == kernel.ReadFile:
                    buf[:] = bytes(block)
                start = time.perf_counter()
                for i in order:
                    if kernel.SetFilePointer(handle, i * block, None, 0) != i * block:
                        raise c.WinError(c.get_last_error())
                    if op == kernel.WriteFile:
                        buf[:] = data[i]
                    if not op(handle, address, block, c.byref(actual), None):
                        raise c.WinError(c.get_last_error())
                    if actual.value != block:
                        raise IOError(f"{op.__name__} block {i}: {actual.value}/{block} bytes")
                    if op == kernel.ReadFile and buf[:] != data[i]:
                        bad = buf[:]
                        mismatch = next(j for j, (a, b) in enumerate(zip(bad, data[i])) if a != b)
                        raise IOError(f"Readback mismatch at block {i}, byte {mismatch}")
                if op == kernel.WriteFile and not kernel.FlushFileBuffers(handle):
                    raise c.WinError(c.get_last_error())
                elapsed = time.perf_counter() - start
                print("random" if shuffle else "seq", block, op.__name__,
                      f"{block*count/elapsed/1048576:.3f} MiB/s {count/elapsed:.1f} IOPS", flush=True)
        finally:
            kernel.CloseHandle(handle)
    if os.path.exists(path):
        raise IOError(f"Check temporary file {path}")


if not args.small_only:
    test(1048576, 16)
test(4096, 256)
test(4096, 256, True)
