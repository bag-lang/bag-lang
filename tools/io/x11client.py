#!/usr/bin/env python3
"""B-05: a small X11 protocol client for the harness: an independent peer of the runtime's.

Python and sockets only, sharing no code with selfhost/native/64-nsys.bag or the C
runtime. It reads windows back (GetImage, GetGeometry, GetProperty), sends events
(SendEvent), and on a private server drives the real input path (XTEST).
"""
import os, socket, struct, subprocess, time, pathlib


class XError(Exception):
    def __init__(self, code):
        super().__init__(f"X error {code}")
        self.code = code


class X11:
    def __init__(self, display, cookie=None, end=None):
        """`end`: the time.monotonic() by which everything must be answered. It can be changed later; None waits for ever."""
        self.s, self.end = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM), end
        self.wait()
        try:
            self.s.connect(f"/tmp/.X11-unix/X{display}")
        except OSError:
            self.wait()
            self.s.connect(f"\0/tmp/.X11-unix/X{display}")  # WSL 2: the directory is read-only
        name, data = (b"MIT-MAGIC-COOKIE-1\0\0", cookie) if cookie else (b"", b"")
        self.wait()
        self.s.sendall(struct.pack("<BxHHHHxx", 0x6C, 11, 0, 18 if cookie else 0, len(data)) + name + data)
        head = self.read(8)
        rest = self.read(struct.unpack_from("<H", head, 6)[0] * 4)
        if head[0] != 1:
            raise OSError(f"X setup refused: status {head[0]}")
        self.base, self.mask = struct.unpack_from("<II", rest, 4)
        vendor, = struct.unpack_from("<H", rest, 16)
        nf = rest[21]
        self.kmin, self.kmax = rest[26], rest[27]
        at = 32 + (vendor + 3) // 4 * 4 + 8 * nf
        self.root, = struct.unpack_from("<I", rest, at)
        self.atoms = {}
        self.xtest = None
        self.keys = None
        self.time = 1000
        self.seq = 0

    def wait(self):
        """The next socket operation may take what is left of the time. With nothing left, none starts and no answer counts."""
        left = None if self.end is None else self.end - time.monotonic()
        if left is not None and left <= 0:
            raise TimeoutError("the X server did not answer in time")
        self.s.settimeout(left)

    def read(self, n):
        b = b""
        self.wait()
        while len(b) < n:
            k = self.s.recv(n - len(b))
            if not k:
                raise ConnectionResetError("X connection closed")
            b += k
            self.wait()
        return b

    def request(self, data, reply=False):
        self.seq += 1
        self.wait()
        self.s.sendall(data)
        if not reply:
            return None
        while True:
            head = self.read(32)
            if head[0] == 0:
                raise XError(head[1])
            if head[0] == 1:
                return head + self.read(struct.unpack_from("<I", head, 4)[0] * 4)

    def sync(self):
        return self.request(struct.pack("<BxH", 43, 1), True)

    def atom(self, name):
        if name not in self.atoms:
            n = name.encode()
            p = (len(n) + 3) // 4 * 4
            r = self.request(struct.pack("<BxHHxx", 16, 2 + p // 4, len(n)) + n.ljust(p, b"\0"), True)
            self.atoms[name], = struct.unpack_from("<I", r, 8)
        return self.atoms[name]

    def children(self, w):
        r = self.request(struct.pack("<BxHI", 15, 2, w), True)
        n, = struct.unpack_from("<H", r, 16)
        return list(struct.unpack_from(f"<{n}I", r, 32))

    def tree(self, w=None):
        out = []
        for c in self.children(w or self.root):
            try:
                out.append(c)
                out.extend(self.tree(c))
            except XError:
                pass  # gone in between
        return out

    def prop(self, w, name):
        """(type atom, bytes), or None when the property is not there."""
        r = self.request(struct.pack("<BxHIIIII", 20, 6, w, self.atom(name), 0, 0, 1 << 20), True)
        typ, = struct.unpack_from("<I", r, 8)
        if typ == 0:
            return None
        n, = struct.unpack_from("<I", r, 16)
        return typ, r[32:32 + n * max(1, r[1] // 8)]

    def geometry(self, w):
        r = self.request(struct.pack("<BxHI", 14, 2, w), True)
        return struct.unpack_from("<HH", r, 16)

    def resize(self, w, width, height):
        """ConfigureWindow(width, height), as a window manager does it."""
        self.request(struct.pack("<BxHIHxxII", 12, 5, w, 12, width, height))
        self.sync()

    def image(self, w, width, height):
        """0x00RRGGBB per pixel, rows top-down, from a depth-24 window (LSB-first, 32 bits per pixel)."""
        r = self.request(struct.pack("<BBHIHHHHI", 73, 2, 5, w, 0, 0, width, height, 0xFFFFFFFF), True)
        px = struct.unpack_from(f"<{width * height}I", r, 32)
        return [v & 0xFFFFFF for v in px]

    def keymap(self):
        """keysym -> keycode, from each keycode's first keysym."""
        if self.keys is None:
            n = self.kmax - self.kmin + 1
            r = self.request(struct.pack("<BxHBBxx", 101, 2, self.kmin, n), True)
            per = r[1]
            self.keys = {}
            for k in range(n):
                sym, = struct.unpack_from("<I", r, 32 + 4 * per * k)
                if sym and sym not in self.keys:
                    self.keys[sym] = self.kmin + k
        return self.keys

    def send_event(self, w, event):
        self.request(struct.pack("<BBHII", 25, 0, 11, w, 0) + event)

    def key_event(self, w, code, keycode, time_stamp=None):
        """code 2 KeyPress, 3 KeyRelease."""
        if time_stamp is None:
            self.time += 1
            time_stamp = self.time
        self.send_event(w, struct.pack("<BBHIIIIhhhhHBx", code, keycode, 0, time_stamp, self.root, w, 0, 0, 0, 0, 0, 0, 1))

    def focus_out(self, w):
        self.send_event(w, struct.pack("<BBHIB", 10, 3, 0, w, 0).ljust(32, b"\0"))

    def close_request(self, w):
        self.send_event(w, struct.pack("<BBHIIII", 33, 32, 0, w, self.atom("WM_PROTOCOLS"), self.atom("WM_DELETE_WINDOW"), 0).ljust(32, b"\0"))

    def set_focus(self, w):
        self.request(struct.pack("<BBHII", 42, 1, 3, w, 0))

    def fake_key(self, keycode, down):
        """XTEST FakeInput: the server's real key path, to whichever window has the focus."""
        if self.xtest is None:
            n = b"XTEST"
            r = self.request(struct.pack("<BxHHxx", 98, 2 + 2, len(n)) + n.ljust(8, b"\0"), True)
            if not r[8]:
                raise OSError("no XTEST on this server")
            self.xtest = r[9]
        self.request(struct.pack("<BBHBBHIIHHHH", self.xtest, 2, 9, 2 if down else 3, keycode, 0, 0, 0, 0, 0, 0, 0).ljust(36, b"\0"))
        self.sync()


class Xvfb:
    """A private X server. With a cookie it accepts only that cookie, from an authority file written here.

    -noreset: without it the server starts over whenever its last client leaves, as the readiness probe below does, and
    a client that connects at that moment can be cut off (R3 PL-01: every time with xorg-server 21.1.25). `noreset` is
    False only for the control that shows keeps_state() can tell.
    """

    def __init__(self, display, work, cookie=None, noreset=True):
        self.display = display
        self.cookie = cookie
        self.auth = pathlib.Path(work) / f"Xauthority-{display}"
        argv = ["Xvfb", f":{display}", "-screen", "0", "1400x900x24", "-nolisten", "tcp"] + ["-noreset"] * noreset
        if cookie:
            self.auth.write_bytes(authority_entry(256, b"localhost", str(display).encode(), cookie))
            argv += ["-auth", str(self.auth)]
        pathlib.Path(f"/tmp/.X{display}-lock").unlink(missing_ok=True)  # of a killed earlier server
        self.p = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            self.connected(20, "it did not start").s.close()
        except BaseException:
            self.stop()  # nobody else has a handle on it yet
            raise

    def connected(self, seconds, what):
        """A client, all of whose answers must come within `seconds`. While the server starts, or starts over, it may refuse or
        cut one off: try again until then."""
        end = time.monotonic() + seconds
        while True:
            try:
                return X11(self.display, self.cookie, end)
            except (ConnectionError, FileNotFoundError, EOFError, TimeoutError) as ex:
                if self.p.poll() is not None or time.monotonic() > end:
                    raise RuntimeError(f"Xvfb :{self.display}: {what}: exit {self.p.poll()}, {type(ex).__name__}: {ex}") from ex
                time.sleep(0.05)

    def keeps_state(self):
        """Whether an atom made by the only client is still there for the next one.

        False only if a later client was answered that the atom does not exist. A client that is cut off has seen the
        server start over, but could have been cut off by something else, so it asks again; any other error is raised."""
        name = b"BAG_HARNESS_STATE"
        intern = lambda x, only: struct.unpack_from("<I", x.request(  # noqa: E731
            struct.pack("<BBHHxx", 16, only, 2 + (len(name) + 3) // 4, len(name)) + name.ljust((len(name) + 3) // 4 * 4, b"\0"), True), 8)[0]

        def ask(only):
            end = time.monotonic() + 10
            while True:
                x = self.connected(max(end - time.monotonic(), 0), "no new client is accepted")
                try:
                    return intern(x, only)
                except (ConnectionError, EOFError):  # not TimeoutError: then the time is over
                    if time.monotonic() > end:
                        raise
                finally:
                    x.s.close()
        if ask(0) == 0:
            raise RuntimeError(f"Xvfb :{self.display} made no atom")
        end = time.monotonic() + 0.5  # the server notices a client's end in its own time
        while time.monotonic() < end:
            if ask(1) == 0:
                return False
            time.sleep(0.05)
        return True

    def stop(self):
        if self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.p.kill()
                self.p.wait()


def authority_entry(family, address, number, cookie, name=b"MIT-MAGIC-COOKIE-1"):
    field = lambda b: struct.pack(">H", len(b)) + b
    return struct.pack(">H", family) + field(address) + field(number) + field(name) + field(cookie)
