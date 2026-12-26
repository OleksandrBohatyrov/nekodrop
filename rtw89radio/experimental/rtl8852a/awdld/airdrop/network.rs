// SPDX-License-Identifier: GPL-2.0-only
// Test-only, two independent smoltcp IP interfaces. No OS network devices.
use super::{session, tls::Scenario, Case, Link, A, B};
use smoltcp::iface::{Config, Interface, SocketHandle, SocketSet};
use smoltcp::phy::{Device, DeviceCapabilities, Medium, RxToken, TxToken};
use smoltcp::socket::{tcp, udp};
use smoltcp::time::{Duration, Instant};
use smoltcp::wire::{HardwareAddress, IpCidr, TcpPacket};
use std::collections::VecDeque;
use std::net::Ipv6Addr;
use tokio::io::{AsyncReadExt, AsyncWriteExt, DuplexStream};

#[path = "ax_mesh.rs"]
mod mesh;

const MTU: usize = 1280;
const DNS: u16 = 5353;
const CLIENT: u16 = 49152;

#[derive(Default)]
struct Memory {
    ethernet: bool,
    rx: VecDeque<Vec<u8>>,
    tx: VecDeque<Vec<u8>>,
}

struct Rx(Vec<u8>);
struct Tx<'a>(&'a mut VecDeque<Vec<u8>>);

impl RxToken for Rx {
    fn consume<R, F: FnOnce(&[u8]) -> R>(self, f: F) -> R { f(&self.0) }
}

impl TxToken for Tx<'_> {
    fn consume<R, F: FnOnce(&mut [u8]) -> R>(self, len: usize, f: F) -> R {
        assert!(len <= MTU + 14 && self.0.len() < 32);
        let mut packet = vec![0; len];
        let result = f(&mut packet);
        self.0.push_back(packet);
        result
    }
}

impl Device for Memory {
    type RxToken<'a> = Rx;
    type TxToken<'a> = Tx<'a>;

    fn receive(&mut self, _: Instant) -> Option<(Rx, Tx<'_>)> {
        Some((Rx(self.rx.pop_front()?), Tx(&mut self.tx)))
    }

    fn transmit(&mut self, _: Instant) -> Option<Tx<'_>> { Some(Tx(&mut self.tx)) }

    fn capabilities(&self) -> DeviceCapabilities {
        let mut caps = DeviceCapabilities::default();
        caps.medium = if self.ethernet { Medium::Ethernet } else { Medium::Ip };
        caps.max_transmission_unit = if self.ethernet { MTU+14 } else { MTU };
        caps
    }
}

struct Node {
    addr: Ipv6Addr,
    device: Memory,
    iface: Interface,
    sockets: SocketSet<'static>,
    handle: SocketHandle,
}

impl Node {
    fn new(side: u8, stream: bool) -> Self {
        let addr: Ipv6Addr = if side == A { "fe80::1" } else { "fe80::7" }.parse().unwrap();
        Self::build(side, addr, stream, HardwareAddress::Ip)
    }

    fn build(side: u8, addr: Ipv6Addr, stream: bool, hardware: HardwareAddress) -> Self {
        let ethernet = matches!(hardware, HardwareAddress::Ethernet(_));
        let mut device = Memory { ethernet, ..Memory::default() };
        let mut config = Config::new(hardware);
        config.random_seed = u64::from(side);
        let mut iface = Interface::new(config, &mut device, Instant::from_millis(0));
        iface.update_ip_addrs(|ips| ips.push(IpCidr::new(addr.into(), 64)).unwrap());
        let mut sockets = SocketSet::new(vec![]);
        let handle = if stream {
            let buffer = || tcp::SocketBuffer::new(vec![0; 16384]);
            let mut socket = tcp::Socket::new(buffer(), buffer());
            socket.set_ack_delay(None);
            socket.set_nagle_enabled(false);
            socket.set_timeout(Some(Duration::from_secs(8)));
            sockets.add(socket)
        } else {
            let buffer = || udp::PacketBuffer::new(vec![udp::PacketMetadata::EMPTY; 2], vec![0; MTU]);
            let mut socket = udp::Socket::new(buffer(), buffer());
            if ethernet { socket.set_hop_limit(Some(255)); }
            socket.bind((addr, DNS)).unwrap();
            sockets.add(socket)
        };
        Self { addr, device, iface, sockets, handle }
    }

    fn poll(&mut self, ms: i64) {
        self.iface.poll(Instant::from_millis(ms), &mut self.device, &mut self.sockets);
    }

    fn socket(&mut self) -> &mut tcp::Socket<'static> { self.sockets.get_mut(self.handle) }

    async fn receive(&mut self, link: &mut Link, from: u8, packet: &[u8]) {
        assert!(self.device.rx.len() < 32);
        self.device.rx.push_back(link.pass(from, packet).await);
    }
}

// Unicast DNS-SD only. No multicast listener or host resolver.
pub(super) async fn udp(link: &mut Link, from: u8, bytes: &[u8]) -> Vec<u8> {
    let mut src = Node::new(from, false);
    let mut dst = Node::new(if from == A { B } else { A }, false);
    src.sockets.get_mut::<udp::Socket>(src.handle).send_slice(bytes, (dst.addr, DNS)).unwrap();
    src.poll(0);
    let packet = src.device.tx.pop_front().unwrap();
    assert_eq!(packet[6], 17);
    assert_eq!(packet.len(), bytes.len() + 48);
    dst.receive(link, from, &packet).await;
    dst.poll(1);
    let (body, meta) = dst.sockets.get_mut::<udp::Socket>(dst.handle).recv().unwrap();
    assert_eq!(meta.endpoint, (src.addr, DNS).into());
    assert_eq!(body, bytes);
    body.to_vec()
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) enum Fault { Clean, Loss, Reorder, Stop, Remove }

impl Fault {
    pub(super) fn interrupts(self) -> bool { matches!(self, Self::Stop | Self::Remove) }
}

#[derive(Default)]
struct Trace {
    syn: [bool; 2],
    fin: [bool; 2],
    held: Option<Vec<u8>>,
    recovered: bool,
    interrupted: bool,
    packets: usize,
}

impl Trace {
    async fn route(&mut self, link: &mut Link, nodes: &mut [Node; 2], i: usize, fault: Fault) {
        while let Some(packet) = nodes[i].device.tx.pop_front() {
            self.packets += 1;
            assert!(self.packets <= 110);
            let from = [A, B][i];
            let dst = &mut nodes[1-i];
            assert_eq!(packet[6], 6);
            let seg = TcpPacket::new_checked(&packet[40..]).unwrap();
            let src_ip = Ipv6Addr::from(<[u8; 16]>::try_from(&packet[8..24]).unwrap());
            assert!(seg.verify_checksum(&src_ip.into(), &dst.addr.into()));
            assert!(!seg.rst());
            if seg.syn() {
                assert_eq!(seg.ack(), i == 1);
                self.syn[i] = true;
            }
            self.fin[i] |= seg.fin();

            // Faults only affect client data in the transfer connection. Never
            // synthesize ACKs or put lost data directly into a receive queue.
            if i == 0 && fault.interrupts() && !seg.payload().is_empty() {
                let accepted = crate::receiver::AX_UPLOAD.with(|n| n.get());
                if accepted > 0 {
                    assert!(accepted < 49153 && self.syn == [true; 2] && !seg.fin());
                    let op = if fault == Fault::Stop { b'S' } else { b'L' };
                    let tx = link.0.stdin.as_mut().unwrap();
                    tx.write_u8(op).await.unwrap();
                    tx.write_u16_le(packet.len() as u16).await.unwrap();
                    tx.write_all(&packet).await.unwrap();
                    tx.flush().await.unwrap();
                    assert_eq!(link.0.stdout.as_mut().unwrap().read_u8().await.unwrap(), op);
                    println!("Duplex {fault:?} during Upload after {accepted} body bytes");
                    self.interrupted = true;
                    return;
                }
            }
            if i == 0 && matches!(fault, Fault::Loss | Fault::Reorder) && !self.recovered && !seg.payload().is_empty() {
                if let Some(first) = self.held.as_ref() {
                    let old = TcpPacket::new_checked(&first[40..]).unwrap();
                    if fault == Fault::Loss && seg.seq_number() == old.seq_number() {
                        assert_eq!(seg.payload(), old.payload());
                        println!("TCP retransmitted seq={} bytes={}", seg.seq_number().0, seg.payload().len());
                        self.recovered = true;
                    } else if fault == Fault::Reorder && seg.seq_number() != old.seq_number() {
                        dst.receive(link, from, &packet).await;
                        dst.receive(link, from, &packet).await;
                        dst.receive(link, from, first).await;
                        println!("TCP delivered later segment twice before seq={}", old.seq_number().0);
                        self.recovered = true;
                        continue;
                    }
                } else if seg.payload().len() >= 1100 {
                    self.held = Some(packet);
                    continue;
                }
            }
            dst.receive(link, from, &packet).await;
        }
    }
}

pub(super) async fn tcp(link: &mut Link, left: DuplexStream, right: DuplexStream, port: u16,
                         scenario: Option<Scenario>, requested: Fault) {
    let fault = if scenario == Some(Scenario::Accept) { requested } else { Fault::Clean };
    let mut nodes = match link.2 {
        Some(target) => [mesh::node(0, true), mesh::node(target, true)],
        None => [Node::new(A, true), Node::new(B, true)],
    };
    let mut neighbors = link.2.map(mesh::Neighbors::new);
    let client = nodes[0].addr;
    let server = nodes[1].addr;
    nodes[1].socket().listen((server, port)).unwrap();
    let a = &mut nodes[0];
    a.sockets.get_mut::<tcp::Socket>(a.handle)
        .connect(a.iface.context(), (server, port), (client, CLIENT)).unwrap();
    let mut streams = [left, right];
    let mut trace = Trace::default();
    let mut eof = [false; 2];
    let mut established = false;
    let mut buf = [0; 8192];
    for tick in 0..4000 {
        for node in &mut nodes { node.poll(tick * 5); }
        for i in 0..2 {
            if let Some(lan) = neighbors.as_mut() {
                lan.route(link, &mut nodes, i, &mut trace, tick * 5).await;
            } else {
                trace.route(link, &mut nodes, i, fault).await;
                if trace.interrupted {
                    // Dropping both virtual streams propagates the failure to TLS.
                    assert!(established && fault.interrupts());
                    return;
                }
            }
        }
        if !established {
            established = nodes.iter_mut().all(|n| n.socket().state() == tcp::State::Established);
            if !established { continue; }
        }
        for i in 0..2 {
            let socket = nodes[i].socket();
            let stream = &mut streams[i];
            while socket.can_recv() {
                let n = socket.recv_slice(&mut buf).unwrap();
                stream.write_all(&buf[..n]).await.unwrap();
            }
            if !socket.may_recv() && !eof[i] {
                stream.shutdown().await.unwrap();
                eof[i] = true;
            }
            if socket.can_send() {
                let room = buf.len().min(socket.send_capacity() - socket.send_queue());
                tokio::select! {
                    biased;
                    read = stream.read(&mut buf[..room]) => {
                        let n = read.unwrap();
                        if n == 0 { socket.close(); }
                        else { assert_eq!(socket.send_slice(&buf[..n]).unwrap(), n); }
                    }
                    _ = tokio::task::yield_now() => {}
                }
            }
        }
        if nodes.iter_mut().all(|n| !n.socket().is_open()) {
            assert!(!fault.interrupts(), "missing mid-upload interruption");
            if let Some(lan) = &neighbors { lan.verify(); }
            assert_eq!(trace.syn, [true; 2]);
            assert_eq!(trace.fin, [true; 2]);
            assert_eq!(eof, [true; 2]);
            assert_eq!(trace.recovered, fault != Fault::Clean);
            println!("TCP {fault:?} segments={} virtual_ms={}", trace.packets, tick * 5);
            return;
        }
    }
    panic!("TCP did not finish in 20 virtual seconds");
}

async fn run(scenario: Scenario, fault: Fault) {
    let case = if scenario == Scenario::Accept { Case::Accept } else { Case::NoAsk };
    let task = crate::receiver::AX_UPLOAD.scope(std::cell::Cell::new(0), session(case, Some(scenario), Some(fault)));
    tokio::time::timeout(std::time::Duration::from_secs(25), task)
        .await.unwrap();
}

#[tokio::test]
async fn upload() { run(Scenario::Accept, Fault::Clean).await; }
#[tokio::test]
async fn stop_during_upload() { run(Scenario::Accept, Fault::Stop).await; }
#[tokio::test]
async fn remove_during_upload() { run(Scenario::Accept, Fault::Remove).await; }
#[tokio::test]
async fn lost_segment() { run(Scenario::Accept, Fault::Loss).await; }
#[tokio::test]
async fn reordered_duplicate() { run(Scenario::Accept, Fault::Reorder).await; }
#[tokio::test]
async fn declined() { run(Scenario::Decline, Fault::Clean).await; }
#[tokio::test]
async fn changed_receiver() { run(Scenario::Changed, Fault::Clean).await; }
