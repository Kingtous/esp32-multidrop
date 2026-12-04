#!/usr/bin/env python3
"""Receive AirDrop on OWL and relay completed files to MultiDrop."""

import argparse
import base64
import hashlib
import http.client
import io
import logging
import os
from pathlib import Path
import re
import shutil
import socket
import stat
import tempfile
import threading
from urllib.parse import quote, urlencode, urlsplit
import uuid


LOG = logging.getLogger("multidrop.airdrop")
MAX_BODY = 512 * 1024 * 1024
TOKEN = re.compile(r'name=token value="([0-9a-f]+)"')


class ChunkedBody(io.RawIOBase):
    def __init__(self, stream):
        self.stream = stream
        self.remaining = 0
        self.total = 0
        self.done = False

    def readable(self):
        return True

    def readinto(self, buffer):
        if self.done or not buffer:
            return 0
        if not self.remaining:
            line = self.stream.readline(128)
            if not re.fullmatch(rb"[0-9a-fA-F]+\r\n", line):
                raise ValueError("Invalid HTTP chunk")
            self.remaining = int(line, 16)
            self.total += self.remaining
            if self.total > MAX_BODY:
                raise ValueError("AirDrop body exceeds size limit")
            if not self.remaining:
                if self.stream.read(2) != b"\r\n":
                    raise ValueError("Unsupported HTTP trailers")
                self.done = True
                return 0
        count = min(len(buffer), self.remaining)
        data = self.stream.read(count)
        if len(data) != count:
            raise ValueError("Truncated AirDrop body")
        buffer[:count] = data
        self.remaining -= count
        if not self.remaining and self.stream.read(2) != b"\r\n":
            raise ValueError("Invalid HTTP chunk ending")
        return count


def stage_files(spool, body, file_reader):
    staging = Path(tempfile.mkdtemp(prefix=".receiving-", dir=spool))
    batch = spool / ("ready-" + uuid.uuid4().hex)
    try:
        written = 0
        count = 0
        payload = staging / ".payload.cpio"
        with payload.open("xb") as output:
            shutil.copyfileobj(body, output, length=65536)
        with file_reader(str(payload)) as archive:
            for entry in archive:
                if stat.S_ISDIR(entry.mode):
                    continue
                if not stat.S_ISREG(entry.mode) or entry.linkpath:
                    raise ValueError("AirDrop payload must contain regular files")
                count += 1
                if count > 256:
                    raise ValueError("Too many AirDrop files")
                name = entry.pathname.replace("\\", "/").rsplit("/", 1)[-1]
                name = re.sub(r'[<>:"/\\|?*\x00-\x1f\x7f]', "_", name).strip(" .")
                name = name.encode("utf-8")[:180].decode("utf-8", errors="ignore") or "file"
                target = staging / f"AirDrop-{batch.name[6:18]}-{count}-{name}"
                with target.open("xb") as output:
                    for block in entry.get_blocks():
                        written += len(block)
                        if written > MAX_BODY:
                            raise ValueError("Expanded AirDrop payload exceeds size limit")
                        output.write(block)
                    output.flush()
                    os.fsync(output.fileno())
        payload.unlink()
        if not count:
            raise ValueError("AirDrop payload contained no files")
        staging.rename(batch)
        return batch
    finally:
        if staging.exists():
            shutil.rmtree(staging)


class Board:
    def __init__(self, url, code):
        self.url = urlsplit(url)
        if self.url.scheme != "http" or not self.url.hostname or self.url.path not in ("", "/"):
            raise ValueError("Use the board's HTTP origin, for example http://192.168.77.1")
        self.headers = {"Authorization": "Basic " + base64.b64encode(
            f"tk:{code}".encode()).decode()}

    def request(self, method, path, body=None, headers=None):
        connection = http.client.HTTPConnection(self.url.hostname, self.url.port, timeout=180)
        try:
            connection.request(method, path, body, self.headers | (headers or {}))
            response = connection.getresponse()
            if path.startswith("/download?") and response.status == 200:
                return response.status, hashlib.file_digest(response, "sha256").digest()
            return response.status, response.read(32768)
        finally:
            connection.close()

    def upload(self, path):
        status, page = self.request("GET", "/wifi")
        match = TOKEN.search(page.decode("utf-8", errors="replace"))
        if status != 200 or not match:
            raise RuntimeError(f"Board setup page returned HTTP {status} or no action token")
        with path.open("rb") as source:
            status, _ = self.request("POST", "/upload", source, {
                "Content-Type": "application/octet-stream",
                "Content-Length": str(path.stat().st_size),
                "X-MultiDrop-Token": match[1],
                "X-MultiDrop-Dir": "%2F",
                "X-MultiDrop-Name": quote(path.name, safe=""),
            })
        if status == 409:
            # Recover when the previous upload committed but its reply was lost.
            status, digest = self.request("GET", "/download?" + urlencode({"path": "/" + path.name}))
            with path.open("rb") as source:
                if status == 200 and digest == hashlib.file_digest(source, "sha256").digest():
                    return
            raise RuntimeError("A different file with this name is already on the board")
        if status != 201:
            raise RuntimeError(f"Board upload returned HTTP {status}")


def relay(spool, board, stop):
    while not stop.is_set():
        for batch in sorted(spool.glob("ready-*")):
            for path in sorted(batch.iterdir()):
                if stop.is_set():
                    return
                try:
                    board.upload(path)
                    path.unlink()
                    LOG.info("Saved to MultiDrop: %s", path.name)
                except (OSError, http.client.HTTPException, RuntimeError) as error:
                    LOG.warning("Keeping %s for retry: %s", path.name, error)
                    if stop.wait(5):
                        return
            if not any(batch.iterdir()):
                batch.rmdir()
        stop.wait(1)


def serve(args, spool):
    from libarchive.read import file_reader
    from opendrop.config import AirDropConfig
    from opendrop.server import AirDropServer, AirDropServerHandler

    class Handler(AirDropServerHandler):
        timeout = 30

        def handle_upload(self):
            if (self.headers.get("Content-Type", "").lower() != "application/x-cpio"
                    or self.headers.get("Transfer-Encoding", "").lower() != "chunked"):
                self.send_error(400, "Expected chunked CPIO")
                return
            if self.headers.get("Expect", "").lower() == "100-continue":
                self.send_response_only(100)
                self.end_headers()
            try:
                batch = stage_files(spool, ChunkedBody(self.rfile), file_reader)
            except Exception as error:
                LOG.warning("AirDrop receive failed: %s", error)
                self.send_error(400, "AirDrop receive failed")
                return
            LOG.info("Received into local spool: %s", batch.name)
            self.send_response(200)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True

    class Receiver(AirDropServer):
        def _init_server(self):
            Handler.config = self.config
            scope = socket.if_nametoindex(self.config.interface)
            address = (str(self.ip_addr).split("%", 1)[0], self.config.port, 0, scope)
            server = self.ServerClass(address, Handler)
            server.socket = self.config.get_ssl_context().wrap_socket(server.socket, server_side=True)
            return server

    config = AirDropConfig(airdrop_dir=str(spool / ".opendrop"), interface=args.interface,
                           computer_name=args.name)
    receiver = Receiver(config)
    try:
        receiver.start_service()
        receiver.start_server()
    finally:
        receiver.zeroconf.close()
        receiver.http_server.server_close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", default="http://192.168.77.1")
    parser.add_argument("--interface", default="awdl0")
    parser.add_argument("--name", default="MultiDrop")
    parser.add_argument("--spool", type=Path, default=Path.home() / ".local/state/multidrop-airdrop")
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(message)s")
    code = os.environ.get("MULTIDROP_CODE", "")
    if not re.fullmatch(r"[0-9]{4,8}", code):
        parser.error("Set MULTIDROP_CODE to the board's current 4-to-8-digit code (default 1234)")
    spool = args.spool.expanduser().resolve()
    spool.mkdir(mode=0o700, parents=True, exist_ok=True)
    import fcntl

    with (spool / ".lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        stop = threading.Event()
        worker = threading.Thread(target=relay, args=(spool, Board(args.board, code), stop),
                                  daemon=True)
        worker.start()
        try:
            serve(args, spool)
        except KeyboardInterrupt:
            pass
        finally:
            stop.set()


if __name__ == "__main__":
    main()
