# SPDX-License-Identifier: GPL-2.0-only
"""Attach the test only to a disposable, detached CI worktree."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tomllib

root = Path(sys.argv[1]).resolve()
if (os.environ.get("GITHUB_ACTIONS") != "true" or
        not root.is_relative_to(Path(os.environ["RUNNER_TEMP"]).resolve()) or
        not (root / ".git").is_file() or
        subprocess.run(["git", "-C", root, "symbolic-ref", "-q", "HEAD"]).returncode != 1):
    sys.exit("Expected a detached runner worktree")

src = root / "rust/crates/nekodrop-airdrop/src"
receiver = src / "receiver.rs"
code = receiver.read_text(encoding="utf-8")
# Reuse the exact post-handshake dispatcher, including its connection finalizer.
# Never invoke the listener, TLS setup, identity store or device enumeration.
start = "    let mut conn = Conn::new(tls);"
end = "\nasync fn reject<"
if code.count(start) != 1 or code.count(end) != 1:
    sys.exit("Review serve_tls boundaries")
dispatch = code[code.index(start):code.index(end)]
if not dispatch.endswith("}\n") or "handle_ask(" not in dispatch or "handle_upload(" not in dispatch:
    sys.exit("Missing AirDrop dispatch loop")
# Observe accepted chunk data only after the actual extractor consumed it.
# Only the disposable test copy has this task-local progress observer.
marker = "                    left -= take as u64;\n                    incoming.progress(acc, extractor.payload_bytes());"
if code.count(marker) != 1:
    sys.exit("Review chunked upload progress observation")
receiver.write_text(code.replace(marker, marker +
    "\n                    let _ = AX_UPLOAD.try_with(|n| n.set(wire_total));"), encoding="utf-8")
with receiver.open("a", encoding="utf-8") as out:
    out.write("""
tokio::task_local! {
    pub(crate) static AX_UPLOAD: std::cell::Cell<u64>;
}

#[cfg(test)]
pub(crate) async fn ax_dispatch<S: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin>(
    tls: S, peer_ip: String, settings: Settings,
    incoming: Arc<Incoming>, mut stop_rx: watch::Receiver<bool>,
) {
""" + dispatch)
# Substitute just the TCP dial in this copy. Preserve the real connector,
# discovery, SendWatch certificate comparison and complete deliver function.
sender = src / "sender.rs"
code = sender.read_text(encoding="utf-8")
start = "    let target = SocketAddr::V6(SocketAddrV6::new(address, port, 0, scope));"
end = "    tune_socket(&tcp);"
if (code.count(start) != 1 or code.count(end) != 1 or code.index(start) >= code.index(end)
        or code.count("TlsStream<TcpStream>") != 3):
    sys.exit("Review connect_tls transport boundaries")
code = (code[:code.index(start)] + "    let tcp = ax_session::tls::take(address, port, scope);"
        + code[code.index(end) + len(end):])
code = code.replace("TlsStream<TcpStream>", "TlsStream<tokio::io::DuplexStream>")
if "TcpStream::connect" in code or "watch.connected(&stream)?" not in code:
    sys.exit("Unexpected sender transport or missing certificate check")
code = code.replace("use tokio::net::TcpStream;", "")
code = code.replace("Ipv6Addr, SocketAddr, SocketAddrV6", "Ipv6Addr")
code = code.replace("is_web_link, tune_socket, DEFAULT_MODEL", "is_web_link, DEFAULT_MODEL")
sender.write_text(code + '\n#[cfg(test)]\n#[path = "ax_session.rs"]\nmod ax_session;\n', encoding="utf-8")
for name in ("session", "tls", "network", "mesh"):
    shutil.copyfile(Path(__file__).with_name(name + ".rs"), src / f"ax_{name}.rs")

# Extend only the detached workspace. Keep Cargo --locked for every dependency.
with (src.parent / "Cargo.toml").open("a", encoding="utf-8") as out:
    out.write("""
[dev-dependencies.smoltcp]
version = "=0.12.0"
default-features = false
features = ["std", "medium-ip", "medium-ethernet", "proto-ipv6", "proto-ipv6-hbh",
            "multicast", "socket-tcp", "socket-udp"]
""")
lock = root / "rust/Cargo.lock"
code = lock.read_text(encoding="utf-8")
start = code.index('name = "nekodrop-airdrop"')
end = code.index("[[package]]", start)
if 'name = "smoltcp"' in code or ' "socket2 0.5.10",' not in code[start:end]:
    sys.exit("Review offline network dependency pins")
code = code[:start] + code[start:end].replace(' "socket2 0.5.10",', ' "smoltcp",\n "socket2 0.5.10",') + code[end:]
expected = code + "\n" + Path(__file__).with_name("network.lock").read_text(encoding="utf-8")
lock.write_text(expected, encoding="utf-8")

# Let Cargo serialize the augmented lock in its canonical workspace order.
# This resolves metadata only. Fail before compilation on any graph change.
subprocess.run(["cargo", "tree", "-p", "nekodrop-airdrop", "--depth", "0"],
               cwd=lock.parent, check=True)


def graph(text):
    packages = tomllib.loads(text)["package"]
    for package in packages:
        if "dependencies" in package:
            package["dependencies"].sort()
    return sorted(packages, key=lambda p: (p["name"], p["version"], p.get("source", "")))


before = graph(expected)
after = graph(lock.read_text(encoding="utf-8"))
if before != after:
    for label, rows, other in (("expected", before, after), ("resolved", after, before)):
        for package in rows:
            if package not in other:
                print(label, package)
    sys.exit("Unexpected change to the locked test dependency graph")
