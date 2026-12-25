// SPDX-License-Identifier: GPL-2.0-only
// One sender and two receivers on a private AWDL link. No host interfaces.
use super::{Fault, Link, Node, Scenario, Trace, DNS};
use super::super::{tls, NAME, WAIT};
use crate::engine::{Events, Incoming, SettingsData};
use crate::{mdns, receiver};
use smoltcp::socket::udp;
use smoltcp::wire::{EthernetAddress, HardwareAddress, TcpPacket};
use std::net::Ipv6Addr;
use std::sync::{Arc, Mutex};
use tokio::io::{AsyncReadExt, AsyncWriteExt};

const IDS: [u8; 3] = [1, 7, 8];

fn address(index: usize) -> Ipv6Addr {
    Ipv6Addr::new(0xfe80, 0, 0, 0, 0, 0, 0, u16::from(IDS[index]))
}

fn mac(index: usize) -> [u8; 6] { [2, 0, 0, 0, 0, IDS[index]] }

pub(super) fn node(index: usize, stream: bool) -> Node {
    let hw = HardwareAddress::Ethernet(EthernetAddress(mac(index)));
    let mut node = Node::build(IDS[index], address(index), stream, hw);
    if !stream { node.iface.join_multicast_group(mdns::GROUP).unwrap(); }
    node.poll(0);
    // No router on this link. Keep only the membership state, not MLD reports.
    for report in node.device.tx.drain(..) {
        assert_eq!(&report[38..54], &"ff02::16".parse::<Ipv6Addr>().unwrap().octets());
    }
    node
}

// The router returns the actual OWL-decoded bytes and the recipient index.
// Check delivery independently against the Ethernet destination.
async fn route(link: &mut Link, from: usize, packet: &[u8]) -> Vec<(usize, Vec<u8>)> {
    assert!((62..=1294).contains(&packet.len()));
    assert_eq!(&packet[6..12], &mac(from));
    let tx = link.0.stdin.as_mut().unwrap();
    tx.write_u8(from as u8).await.unwrap();
    tx.write_u16_le(packet.len() as u16).await.unwrap();
    tx.write_all(packet).await.unwrap();
    tx.flush().await.unwrap();
    let rx = link.0.stdout.as_mut().unwrap();
    let targets: Vec<_> = (0..3).filter(|&j| j != from &&
        (packet[0] & 1 != 0 || packet[..6] == mac(j))).collect();
    assert_eq!(rx.read_u8().await.unwrap() as usize, targets.len());
    let mut deliveries = Vec::new();
    for target in targets {
        assert_eq!(rx.read_u8().await.unwrap() as usize, target);
        assert_eq!(rx.read_u16_le().await.unwrap() as usize, packet.len());
        let mut data = vec![0; packet.len()];
        rx.read_exact(&mut data).await.unwrap();
        assert_eq!(data, packet);
        deliveries.push((target, data));
    }
    deliveries
}

pub(super) struct Neighbors {
    target: usize,
    observer: Node,
    solicitation: bool,
    advertisement: bool,
}

impl Neighbors {
    pub(super) fn new(target: usize) -> Self {
        Self { target, observer: node(3-target, false), solicitation: false, advertisement: false }
    }

    pub(super) fn verify(&self) {
        assert!(self.solicitation && self.advertisement);
        assert!(self.observer.device.tx.is_empty());
        println!("NDP resolved {} via NS/NA, no TCP delivery to {}", address(self.target), self.observer.addr);
    }

    pub(super) async fn route(&mut self, link: &mut Link, nodes: &mut [Node; 2],
                               i: usize, trace: &mut Trace, now: i64) {
        let from = [0, self.target][i];
        let to = [self.target, 0][i];
        while let Some(frame) = nodes[i].device.tx.pop_front() {
            let ip = &frame[14..];
            let deliveries = route(link, from, &frame).await;
            match ip[6] {
                58 => {
                    assert_eq!(ip[7], 255);
                    assert_eq!(&ip[48..64], &address(self.target).octets());
                    assert_eq!(&ip[66..72], &mac(from));
                    if i == 0 {
                        assert_eq!(ip[40], 135);
                        assert_eq!(deliveries.len(), 2);
                        self.solicitation = true;
                    } else {
                        assert!(self.solicitation);
                        assert_eq!(ip[40], 136);
                        assert_eq!(deliveries.len(), 1);
                        self.advertisement = true;
                    }
                }
                6 => {
                    assert!(self.advertisement);
                    assert_eq!(&frame[..6], &mac(to));
                    assert_eq!(deliveries.len(), 1);
                    let tcp = TcpPacket::new_checked(&ip[40..]).unwrap();
                    assert!(tcp.verify_checksum(&address(from).into(), &address(to).into()));
                    assert!(!tcp.rst());
                    if tcp.syn() { assert_eq!(tcp.ack(), i == 1); }
                    trace.syn[i] |= tcp.syn();
                    trace.fin[i] |= tcp.fin();
                    trace.packets += 1;
                    assert!(trace.packets <= 110);
                }
                other => panic!("unexpected next header {other}"),
            }
            for (index, bytes) in deliveries {
                if index == to {
                    nodes[1-i].device.rx.push_back(bytes);
                } else {
                    assert_eq!(index, 3-self.target);
                    assert_eq!((ip[6], ip[40]), (58, 135));
                    self.observer.device.rx.push_back(bytes);
                    self.observer.poll(now);
                    assert!(self.observer.device.tx.is_empty());
                }
            }
        }
    }
}

struct Group {
    nodes: [Node; 3],
    clock: i64,
}

impl Group {
    async fn multicast(&mut self, link: &mut Link, from: usize, data: &[u8]) -> Vec<(usize, Vec<u8>)> {
        self.clock += 1;
        let src = &mut self.nodes[from];
        src.sockets.get_mut::<udp::Socket>(src.handle)
            .send_slice(data, (mdns::GROUP, DNS)).unwrap();
        src.poll(self.clock);
        let frame = src.device.tx.pop_front().unwrap();
        assert_eq!(&frame[..6], &[0x33, 0x33, 0, 0, 0, 0xfb]);
        assert_eq!(&frame[38..54], &mdns::GROUP.octets());
        assert_eq!((frame[20], frame[21]), (17, 255));
        assert!(src.device.tx.is_empty());
        let mut out = Vec::new();
        for (index, packet) in route(link, from, &frame).await {
            let dst = &mut self.nodes[index];
            dst.device.rx.push_back(packet);
            dst.poll(self.clock);
            let sock = dst.sockets.get_mut::<udp::Socket>(dst.handle);
            let (body, meta) = sock.recv().unwrap();
            assert_eq!(meta.endpoint, (address(from), DNS).into());
            assert_eq!(meta.local_address, Some(mdns::GROUP.into()));
            assert_eq!(body, data);
            out.push((index, body.to_vec()));
            assert!(!sock.can_recv());
        }
        assert_eq!(out.len(), 2);
        out
    }

    async fn announce(&mut self, link: &mut Link, seen: &mut mdns::Instances, index: usize, alive: bool) {
        let name = format!("0200000000{:02x}", IDS[index]);
        let service = mdns::Service::new(receiver::SERVICE_TYPE, &name, &format!("{name}.local"),
            address(index), receiver::DEFAULT_PORT + index as u16, &format!("flags={}", receiver::DEFAULT_FLAGS));
        let packets = self.multicast(link, index, &service.response(alive)).await;
        let (_, reply) = packets.into_iter().find(|(i, _)| *i == 0).unwrap();
        assert!(seen.feed(&reply, address(index)));
    }
}

async fn exercise(target: usize, decline: bool, withdraw: bool) {
    assert!(std::env::var_os("NEKODROP_IDENTITY").is_none());
    let mut link = Link::launch("mesh", Some(Fault::Clean));
    let mut group = Group { nodes: std::array::from_fn(|i| node(i, false)), clock: 0 };
    let mut seen = mdns::Instances::new(receiver::SERVICE_TYPE);
    let query = mdns::query(&seen.questions());
    let requests = group.multicast(&mut link, 0, &query).await;
    for (peer, data) in requests {
        let (questions, qu) = mdns::questions(&data);
        assert!(!qu && questions.contains(&(receiver::SERVICE_TYPE.to_string(), 12)));
        group.announce(&mut link, &mut seen, peer, true).await;
    }
    group.announce(&mut link, &mut seen, 1, true).await;
    let devices = seen.devices(WAIT);
    assert_eq!(devices.len(), 2);
    for index in 1..=2 {
        assert_eq!(devices[&address(index)], receiver::DEFAULT_PORT + index as u16);
    }
    println!("mDNS found two receivers, requested {}", address(target));
    if withdraw {
        group.announce(&mut link, &mut seen, target, false).await;
    }
    // Never redirect a request for a withdrawn receiver to another device.
    if let Some(port) = seen.devices(WAIT).get(&address(target)).copied() {
        assert!(!withdraw);
        link.2 = Some(target);
        let dest = std::env::temp_dir().join(format!("ax-mesh-{}", uuid::Uuid::new_v4()));
        std::fs::create_dir(&dest).unwrap();
        let settings = Arc::new(Mutex::new(SettingsData {
            name: format!("Receiver {}", IDS[target]), model: receiver::DEFAULT_MODEL.into(),
            dest: dest.clone(), ask: true, port, flags: receiver::DEFAULT_FLAGS,
            max_receive_percent: 30, interface_index: 0, preserve_timestamps: false, original_media: false,
        }));
        let incoming = Incoming::new(Events::stdout(), settings.clone());
        let data: Vec<u8> = (0..4097).map(|i| (i * 13 + target) as u8).collect();
        let scenario = if decline { Scenario::Decline } else { Scenario::Accept };
        tls::exercise(&mut link, address(target), settings, incoming.clone(), &data, scenario).await;
        assert!(!incoming.busy());
        if !decline {
            let path = dest.join(NAME);
            assert_eq!(std::fs::read(&path).unwrap(), data);
            std::fs::remove_file(path).unwrap();
        }
        std::fs::remove_dir(dest).unwrap();
        group.announce(&mut link, &mut seen, target, false).await;
    } else {
        assert!(withdraw && link.2.is_none());
    }
    let remaining = seen.devices(WAIT);
    assert_eq!(remaining.len(), 1);
    assert!(remaining.contains_key(&address(3-target)));
    group.announce(&mut link, &mut seen, 3-target, false).await;
    assert!(seen.devices(WAIT).is_empty());
    link.close().await;
}

async fn run(target: usize, decline: bool, withdraw: bool) {
    tokio::time::timeout(std::time::Duration::from_secs(25), exercise(target, decline, withdraw))
        .await.unwrap();
}

#[tokio::test]
async fn first_receiver() { run(1, false, false).await; }
#[tokio::test]
async fn second_receiver() { run(2, false, false).await; }
#[tokio::test]
async fn decline_no_fallback() { run(2, true, false).await; }
#[tokio::test]
async fn withdrawn_no_fallback() { run(1, false, true).await; }
