"""가부 실측용 단순 통과 중계: 127.0.0.1 의 PS5 포트를 실제 PS5 로 그대로 넘긴다.

공식 Veyra 호스트를 127.0.0.1 로 바꿔도 연결되는지, 그리고 중계 한 단계가 더하는
지연이 얼마인지 잰다. 패킷 내용은 건드리지 않는다.
사용: python passthrough_relay.py <PS5 IP> <초>
"""
import selectors
import socket
import statistics
import sys
import time

PS5 = sys.argv[1] if len(sys.argv) > 1 else "192.168.0.78"
DURATION = float(sys.argv[2]) if len(sys.argv) > 2 else 600
LOCAL = "127.0.0.1"
sel = selectors.DefaultSelector()
stats = {}  # 이름 -> [건수, 바이트, 지연 목록(µs)]
log = open(r"C:\dev\vpr\logs\passthrough.log", "a", buffering=1, encoding="utf-8")


def out(msg):
    line = time.strftime("%H:%M:%S ") + msg
    print(line, flush=True)
    log.write(line + "\n")


def note(name, size, t0):
    s = stats.setdefault(name, [0, 0, []])
    s[0] += 1
    s[1] += size
    if len(s[2]) < 200000:
        s[2].append((time.perf_counter_ns() - t0) / 1000)


# ---- UDP: 로컬 포트마다 소켓 하나, PS5 쪽 소켓 하나 ----
class UdpPair:
    def __init__(self, port):
        self.port = port
        self.local = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.local.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
        self.local.bind((LOCAL, port))
        self.remote = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.remote.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
        self.remote.bind(("0.0.0.0", 0))
        self.client = None
        sel.register(self.local, selectors.EVENT_READ, self.from_client)
        sel.register(self.remote, selectors.EVENT_READ, self.from_ps5)

    def from_client(self, sock):
        data, addr = sock.recvfrom(65535)
        t0 = time.perf_counter_ns()
        if self.client != addr:
            out(f"udp {self.port}: Veyra 쪽 주소 {addr}")
            self.client = addr
        self.remote.sendto(data, (PS5, self.port))
        note(f"udp{self.port}_up", len(data), t0)

    def from_ps5(self, sock):
        data, addr = sock.recvfrom(65535)
        t0 = time.perf_counter_ns()
        if self.client:
            self.local.sendto(data, self.client)
            note(f"udp{self.port}_down", len(data), t0)


# ---- TCP 9295: 연결마다 PS5 로 새 연결 ----
def tcp_accept(lsock):
    c, addr = lsock.accept()
    r = socket.create_connection((PS5, 9295), timeout=5)
    for s in (c, r):
        s.setblocking(False)
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    out(f"tcp 9295: 연결 {addr}")
    sel.register(c, selectors.EVENT_READ, lambda s, peer=r: tcp_pipe(s, peer, "tcp_up"))
    sel.register(r, selectors.EVENT_READ, lambda s, peer=c: tcp_pipe(s, peer, "tcp_down"))


def tcp_pipe(src, dst, name):
    try:
        data = src.recv(65536)
    except (BlockingIOError, InterruptedError):
        return
    except OSError:
        data = b""
    if not data:
        for s in (src, dst):
            try:
                sel.unregister(s)
            except Exception:
                pass
            s.close()
        out(f"{name}: 연결 닫힘")
        return
    t0 = time.perf_counter_ns()
    dst.sendall(data)
    note(name, len(data), t0)


lt = socket.socket()
lt.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
lt.bind((LOCAL, 9295))
lt.listen(4)
sel.register(lt, selectors.EVENT_READ, tcp_accept)
pairs = [UdpPair(p) for p in (9296, 9297, 9302)]
out(f"중계 시작: {LOCAL} -> {PS5} (9295/tcp, 9296·9297·9302/udp), {DURATION:.0f}초")

end = time.time() + DURATION
last = time.time()
while time.time() < end:
    for key, _ in sel.select(timeout=0.5):
        key.data(key.fileobj)
    if time.time() - last >= 10:
        last = time.time()
        brief = " ".join(f"{k}={v[0]}" for k, v in sorted(stats.items()))
        out(f"진행 {brief}")

out("== 결과 ==")
for k, (n, b, lat) in sorted(stats.items()):
    if lat:
        lat.sort()
        p50 = statistics.median(lat)
        p99 = lat[min(len(lat) - 1, int(len(lat) * 0.99))]
        out(f"{k}: 패킷 {n}, {b/1e6:.1f}MB, 중계 처리시간 p50={p50:.1f}us p99={p99:.1f}us")
out("PASSTHROUGH_DONE")
