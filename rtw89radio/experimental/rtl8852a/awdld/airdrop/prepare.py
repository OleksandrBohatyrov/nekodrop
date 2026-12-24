# SPDX-License-Identifier: GPL-2.0-only
"""Attach the test only to a disposable, detached CI worktree."""
from pathlib import Path
import os
import shutil
import subprocess
import sys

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
with receiver.open("a", encoding="utf-8") as out:
    out.write("""
#[cfg(test)]
pub(crate) async fn ax_dispatch(
    tls: tokio::io::DuplexStream, peer_ip: String, settings: Settings,
    incoming: Arc<Incoming>, mut stop_rx: watch::Receiver<bool>,
) {
""" + dispatch)
shutil.copyfile(Path(__file__).with_name("session.rs"), src / "ax_session.rs")
with (src / "sender.rs").open("a", encoding="utf-8") as out:
    out.write('\n#[cfg(test)]\n#[path = "ax_session.rs"]\nmod ax_session;\n')
