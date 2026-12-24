# SPDX-License-Identifier: MIT
"""Give each process one already connected, local, byte-mode pipe handle."""
import _winapi as win
from contextlib import ExitStack
import ctypes
import os
import secrets
import subprocess
import sys
import threading
import time


def launch(binary, handle, mode, frames=None, output=None):
    info = subprocess.STARTUPINFO()
    info.lpAttributeList = {"handle_list": [handle]}
    os.set_handle_inheritable(handle, True)
    try:
        return subprocess.Popen([binary, "--ax-private", str(handle), mode],
                                startupinfo=info, close_fds=True, stdin=frames, stdout=output)
    finally:
        os.set_handle_inheritable(handle, False)


def stop(process):
    if process.poll() is None:
        process.kill()
    process.wait(timeout=3)


def private_pipe(handles):
    name = "\\\\.\\pipe\\axlab-" + secrets.token_hex(24)
    reject_remote_clients = 0x8
    server = win.CreateNamedPipe(name, win.PIPE_ACCESS_DUPLEX | win.FILE_FLAG_FIRST_PIPE_INSTANCE,
                                 reject_remote_clients, 1, 65536, 65536, 0, win.NULL)
    handles.callback(win.CloseHandle, server)
    peer = win.CreateFile(name, win.GENERIC_READ | win.GENERIC_WRITE, 0, win.NULL,
                          win.OPEN_EXISTING, win.FILE_FLAG_OVERLAPPED, win.NULL)
    handles.callback(win.CloseHandle, peer)
    pid = ctypes.c_ulong()
    if not ctypes.windll.kernel32.GetNamedPipeClientProcessId(
            ctypes.c_void_p(server), ctypes.byref(pid)) or pid.value != os.getpid():
        raise RuntimeError("Not a private pair")
    return server, peer


def read_packet(stream, maximum):
    header = stream.read(2)
    if len(header) != 2:
        raise EOFError("missing relay length")
    length = int.from_bytes(header, "little")
    if not 0 < length <= maximum:
        raise ValueError(f"invalid relay length {length}")
    body = stream.read(length)
    if len(body) != length:
        raise EOFError("partial relay packet")
    return header + body


def send(stream, packet):
    stream.write(packet)
    stream.flush()


def relay(nodes, radios, mode):
    ip = mode in ("ip", "ip_probe")
    limit = 1280 if ip else 1024
    for _ in range(2):  # PSF, MIF
        for i in range(2):
            send(radios[1-i].stdin, read_packet(nodes[i].stdout, 2048))

    def forward(i, packet):
        send(nodes[i].stdin, packet)
        send(radios[1-i].stdin, read_packet(nodes[i].stdout, 2048))
        send(nodes[1-i].stdin, b"\xff\xff")
        decoded = read_packet(nodes[1-i].stdout, limit)
        if decoded != packet:
            raise RuntimeError("OWL payload mismatch")
        return decoded

    if mode == "ip_probe":
        # Transport-only boundary fixture. smoltcp tests validate checksums.
        for i in range(2):
            src, dst = (1, 7) if i == 0 else (7, 1)
            for protocol, length in ((17, 48), (6, 1280)):
                addr = b"\xfe\x80" + bytes(13)
                data = (b"\x60\0\0\0" + (length-40).to_bytes(2, "big") + bytes([protocol, 64])
                        + addr + bytes([src]) + addr + bytes([dst]) + bytes(length-40))
                forward(i, length.to_bytes(2, "little") + data)
    elif mode == "probe":
        for i in range(2):
            for data in (b"\x00", bytes(range(256))*4):
                forward(i, len(data).to_bytes(2, "little") + data)
    else:
        for _ in range(256 if ip else 64):
            direction = sys.stdin.buffer.read(1)
            if direction == b".":
                break
            if direction not in (b"A", b"B"):
                raise ValueError("invalid relay direction")
            packet = read_packet(sys.stdin.buffer, limit)
            send(sys.stdout.buffer, forward(int(direction == b"B"), packet))
        else:
            raise ValueError("relay budget exhausted")
    for proc in nodes + radios:
        send(proc.stdin, b"\0\0")


def run(backend, client, mode):
    with ExitStack() as children:
        processes = []

        def start(proc):
            processes.append(proc)
            children.callback(stop, proc)
            return proc

        with ExitStack() as handles:
            server, peer = private_pipe(handles)
            if mode in ("relay", "probe", "ip", "ip_probe"):
                kind = "ip" if mode.startswith("ip") else "relay"
                other, second = private_pipe(handles)
                nodes = [start(launch(client, handle, "pair_" + side + kind,
                                      subprocess.PIPE, subprocess.PIPE))
                         for handle, side in ((peer, "a"), (second, "b"))]
                radios = [start(launch(backend, handle, "pair_" + kind, subprocess.PIPE,
                                       subprocess.DEVNULL)) for handle in (server, other)]
            elif mode.startswith("pair_"):
                other, second = private_pipe(handles)
                # Cross only the two anonymous fixture streams. Each OWL
                # instance has a private RX backend and a separate peer table.
                a = start(launch(client, peer, "pair_a" + mode[5:], output=subprocess.PIPE))
                a_frames = handles.enter_context(a.stdout)
                b = start(launch(client, second, "pair_b" + mode[5:], output=subprocess.PIPE))
                b_frames = handles.enter_context(b.stdout)
                start(launch(backend, server, mode, b_frames))
                start(launch(backend, other, mode, a_frames))
            else:
                frames = None
                if mode.startswith("owl_"):
                    producer = start(subprocess.Popen([client, "--generate", mode], stdout=subprocess.PIPE))
                    frames = handles.enter_context(producer.stdout)
                start(launch(backend, server, mode, frames))
                start(launch(client, peer, mode))
        # Parent copies must close before either peer waits for EOF.
        if mode in ("relay", "probe", "ip", "ip_probe"):
            # Bound blocking reads even when the parent abandons a session.
            guard = threading.Timer(30, lambda: [stop(p) for p in processes])
            guard.daemon = True
            guard.start()
            children.callback(guard.cancel)
            relay(nodes, radios, mode)
        deadline = time.monotonic() + 15
        for proc in processes:
            if proc.wait(timeout=max(0, deadline - time.monotonic())) != 0:
                raise RuntimeError(f"{mode}: {proc.args[0]} returned {proc.returncode}")
    print(f"PASS private radio_client: {mode}", flush=True, file=sys.stderr)


if __name__ == "__main__":
    run(*sys.argv[1:])
