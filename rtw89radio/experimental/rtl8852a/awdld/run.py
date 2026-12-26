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


def transmit(node, sender, op=8):
    frame = read_packet(node.stdout, 2048)
    header = ((op << 12) | (len(frame) - 2)).to_bytes(2, "little")
    send(sender.stdin, header + frame[2:])
    if op != 8:
        if sender.stdout.read(1) != bytes([op]):
            raise RuntimeError("unconfirmed virtual interruption")
        return
    staged = read_packet(sender.stdout, 2048)
    if staged != frame:
        raise RuntimeError("TXWD frame mismatch")
    return staged


def relay(nodes, radios, mode):
    ip = mode in ("ip", "ip_probe", "ip_probe_stop", "ip_probe_loss")
    limit = 1280 if ip else 1024
    for _ in range(2):  # PSF, MIF
        for i in range(2):
            send(radios[1-i].stdin, transmit(nodes[i], radios[i]))

    def forward(i, packet):
        send(nodes[i].stdin, packet)
        send(radios[1-i].stdin, transmit(nodes[i], radios[i]))
        send(nodes[1-i].stdin, b"\xff\xff")
        decoded = read_packet(nodes[1-i].stdout, limit)
        if decoded != packet:
            raise RuntimeError("OWL payload mismatch")
        return decoded

    def interrupt(direction, packet):
        send(nodes[0].stdin, packet)
        transmit(nodes[0], radios[0], 9 if direction == b"S" else 10)

    if mode.startswith("ip_probe"):
        # Transport-only boundary fixture. smoltcp tests validate checksums.
        for i in range(2):
            src, dst = (1, 7) if i == 0 else (7, 1)
            for protocol, length in ((17, 48), (6, 1280)):
                addr = b"\xfe\x80" + bytes(13)
                data = (b"\x60\0\0\0" + (length-40).to_bytes(2, "big") + bytes([protocol, 64])
                        + addr + bytes([src]) + addr + bytes([dst]) + bytes(length-40))
                packet = length.to_bytes(2, "little") + data
                if i == 0:
                    sample = packet
                forward(i, packet)
        if mode != "ip_probe":
            interrupt(b"S" if mode == "ip_probe_stop" else b"L", sample)
    elif mode == "probe":
        for i in range(2):
            for data in (b"\x00", bytes(range(256))*4):
                forward(i, len(data).to_bytes(2, "little") + data)
    else:
        for _ in range(256 if ip else 64):
            direction = sys.stdin.buffer.read(1)
            if direction == b".":
                break
            if ip and direction in (b"S", b"L"):
                interrupt(direction, read_packet(sys.stdin.buffer, limit))
                send(sys.stdout.buffer, direction)
                if sys.stdin.buffer.read(1) != b".":
                    raise RuntimeError("traffic after interruption")
                break
            if direction not in (b"A", b"B"):
                raise ValueError("invalid relay direction")
            packet = read_packet(sys.stdin.buffer, limit)
            send(sys.stdout.buffer, forward(int(direction == b"B"), packet))
        else:
            raise ValueError("relay budget exhausted")
    for proc in nodes + radios:
        send(proc.stdin, b"\0\0")


def mesh(nodes, radios, probe):
    macs = [bytes([2, 0, 0, 0, 0, n]) for n in (1, 7, 8)]
    for _ in range(2):
        for i, node in enumerate(nodes):
            action = transmit(node, radios[i])
            for j, radio in enumerate(radios):
                if i != j:
                    send(radio.stdin, action)

    def route(i, packet):
        if len(packet) < 64 or packet[8:14] != macs[i]:
            raise ValueError("unexpected Ethernet sender")
        send(nodes[i].stdin, packet)
        frame = transmit(nodes[i], radios[i])
        dst = frame[6:12]
        if dst != packet[2:8] or frame[12:18] != macs[i]:
            raise ValueError("unexpected OWL addresses")
        targets = [j for j in range(3) if j != i and (dst[0] & 1 or dst == macs[j])]
        if not targets:
            raise ValueError("no virtual destination")
        result = bytearray([len(targets)])
        for j in targets:
            send(radios[j].stdin, frame)
            send(nodes[j].stdin, b"\xff\xff")
            decoded = read_packet(nodes[j].stdout, 1294)
            if decoded != packet:
                raise RuntimeError("mesh frame mismatch")
            result.append(j)
            result.extend(decoded)
        return result

    if probe:
        for i, mac in enumerate(macs):
            # Transport fixture only. UDP checksums are exercised in smoltcp.
            frame = (b"\x33\x33\0\0\0\xfb" + mac + b"\x86\xdd\x60\0\0\0\0\x08\x11\xff"
                     + b"\xfe\x80" + bytes(13) + mac[-1:] + b"\xff\x02" + bytes(13)
                     + b"\xfb\x14\xe9\x14\xe9\0\x08\0\0")
            if route(i, len(frame).to_bytes(2, "little") + frame)[0] != 2:
                raise RuntimeError("incomplete multicast")
    else:
        for _ in range(256):
            sender = sys.stdin.buffer.read(1)
            if sender == b".":
                break
            if sender not in (b"\0", b"\1", b"\2"):
                raise ValueError("invalid virtual sender")
            send(sys.stdout.buffer, route(sender[0], read_packet(sys.stdin.buffer, 1294)))
        else:
            raise ValueError("mesh budget exhausted")
    for proc in nodes + radios:
        send(proc.stdin, b"\0\0")


def run(backend, client, mode):
    with ExitStack() as children:
        processes = []

        def start(proc):
            processes.append(proc)
            children.callback(stop, proc)
            return proc

        def sender(identity, frames=subprocess.PIPE):
            return start(subprocess.Popen([backend, "--ax-virtual-tx", str(identity)],
                                          stdin=frames, stdout=subprocess.PIPE, close_fds=True))

        with ExitStack() as handles:
            server, peer = private_pipe(handles)
            if mode in ("mesh", "mesh_probe"):
                pairs = [(server, peer), private_pipe(handles), private_pipe(handles)]
                nodes = [start(launch(client, handle, "pair_" + side + "mesh",
                                      subprocess.PIPE, subprocess.PIPE))
                         for side, (_, handle) in zip("abc", pairs)]
                radios = [start(launch(backend, handle, f"duplex_{identity}_pair_mesh", subprocess.PIPE,
                                       subprocess.PIPE)) for identity, (handle, _) in zip((1, 7, 8), pairs)]
            elif mode in ("relay", "probe", "ip", "ip_probe", "ip_probe_stop", "ip_probe_loss"):
                kind = "ip" if mode.startswith("ip") else "relay"
                other, second = private_pipe(handles)
                nodes = [start(launch(client, handle, "pair_" + side + kind,
                                      subprocess.PIPE, subprocess.PIPE))
                         for handle, side in ((peer, "a"), (second, "b"))]
                radios = [start(launch(backend, handle, f"duplex_{identity}_pair_" + kind, subprocess.PIPE,
                                       subprocess.PIPE)) for identity, handle in ((1, server), (7, other))]
            elif mode.startswith("pair_"):
                other, second = private_pipe(handles)
                # Cross only the two anonymous fixture streams. Each OWL
                # instance has a private RX backend and a separate peer table.
                a = start(launch(client, peer, "pair_a" + mode[5:], output=subprocess.PIPE))
                a_frames = handles.enter_context(a.stdout)
                b = start(launch(client, second, "pair_b" + mode[5:], output=subprocess.PIPE))
                b_frames = handles.enter_context(b.stdout)
                a_frames = handles.enter_context(sender(1, a_frames).stdout)
                b_frames = handles.enter_context(sender(7, b_frames).stdout)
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
        if mode in ("relay", "probe", "ip", "ip_probe", "ip_probe_stop", "ip_probe_loss", "mesh", "mesh_probe"):
            # Bound blocking reads even when the parent abandons a session.
            guard = threading.Timer(30, lambda: [stop(p) for p in processes])
            guard.daemon = True
            guard.start()
            children.callback(guard.cancel)
            if mode.startswith("mesh"):
                mesh(nodes, radios, mode == "mesh_probe")
            else:
                relay(nodes, radios, mode)
        deadline = time.monotonic() + 15
        for proc in processes:
            if proc.wait(timeout=max(0, deadline - time.monotonic())) != 0:
                raise RuntimeError(f"{mode}: {proc.args[0]} returned {proc.returncode}")
    print(f"PASS private radio_client: {mode}", flush=True, file=sys.stderr)


if __name__ == "__main__":
    run(*sys.argv[1:])
