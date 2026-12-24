# SPDX-License-Identifier: MIT
"""Give each process one already connected, local, byte-mode pipe handle."""
import _winapi as win
from contextlib import ExitStack
import ctypes
import os
import secrets
import subprocess
import sys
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


def run(backend, client, mode):
    with ExitStack() as children:
        processes = []

        def start(proc):
            processes.append(proc)
            children.callback(stop, proc)
            return proc

        with ExitStack() as handles:
            server, peer = private_pipe(handles)
            if mode.startswith("pair_"):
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
        deadline = time.monotonic() + 15
        for proc in processes:
            if proc.wait(timeout=max(0, deadline - time.monotonic())) != 0:
                raise RuntimeError(f"{mode}: {proc.args[0]} returned {proc.returncode}")
    print(f"PASS private radio_client: {mode}", flush=True)


if __name__ == "__main__":
    run(*sys.argv[1:])
