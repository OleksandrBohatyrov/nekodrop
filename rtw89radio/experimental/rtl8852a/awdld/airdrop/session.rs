// SPDX-License-Identifier: GPL-2.0-only
// Test-only child of sender in the detached CI copy.
use super::{ask_body, format_host, frame_chunk, post_plist, OutgoingFile, Packer, HEADROOM};
use crate::engine::{Events, Incoming, SettingsData};
use crate::http::Conn;
use crate::{mdns, receiver};
use std::net::Ipv6Addr;
use std::process::Stdio;
use std::sync::{Arc, Mutex};
use std::time::Duration;
use tokio::io::{duplex, AsyncReadExt, AsyncWriteExt, DuplexStream};
use tokio::process::{Child, Command};

#[path = "ax_tls.rs"]
pub(super) mod tls;
#[path = "ax_network.rs"]
mod network;

const WAIT: Duration = Duration::from_secs(10);
const TID: &str = "00000000-0000-4000-8000-000000000003";
const NAME: &str = "virtual.bin";
const A: u8 = b'A';
const B: u8 = b'B';

struct Link(Child, Option<network::Fault>, Option<usize>);

impl Link {
    fn open(network: Option<network::Fault>) -> Self {
        let mode = if network.is_some() { "ip" } else { "relay" };
        Self::launch(mode, network)
    }

    fn launch(mode: &str, network: Option<network::Fault>) -> Self {
        let child = Command::new("python")
            .args(["-I", &std::env::var("AX_RUN").unwrap(),
                   &std::env::var("AX_BACKEND").unwrap(), &std::env::var("AX_CLIENT").unwrap(), mode])
            .stdin(Stdio::piped()).stdout(Stdio::piped()).kill_on_drop(true).spawn().unwrap();
        Self(child, network, None)
    }

    async fn pass(&mut self, from: u8, data: &[u8]) -> Vec<u8> {
        assert!((1..=1280).contains(&data.len()));
        let tx = self.0.stdin.as_mut().unwrap();
        tx.write_u8(from).await.unwrap();
        tx.write_u16_le(data.len() as u16).await.unwrap();
        tx.write_all(data).await.unwrap();
        tx.flush().await.unwrap();
        let rx = self.0.stdout.as_mut().unwrap();
        assert_eq!(rx.read_u16_le().await.unwrap() as usize, data.len());
        let mut bytes = vec![0; data.len()];
        rx.read_exact(&mut bytes).await.unwrap();
        assert_eq!(bytes, data);
        bytes
    }

    async fn dns(&mut self, from: u8, data: &[u8]) -> Vec<u8> {
        if self.1.is_some() { network::udp(self, from, data).await }
        else { self.pass(from, data).await }
    }

    async fn close(mut self) {
        self.0.stdin.as_mut().unwrap().write_all(b".").await.unwrap();
        assert!(self.0.wait().await.unwrap().success());
    }

    // One virtual stream. A new connection cannot inherit a previous Ask.
    async fn bridge(&mut self, mut a: DuplexStream, mut b: DuplexStream) {
        let mut left = [0; 512];
        let mut right = [0; 512];
        loop {
            tokio::select! {
                r = a.read(&mut left) => {
                    let len = r.unwrap();
                    if len == 0 { break; }
                    b.write_all(&self.pass(A, &left[..len]).await).await.unwrap();
                }
                r = b.read(&mut right) => {
                    let len = r.unwrap();
                    if len == 0 { break; }
                    a.write_all(&self.pass(B, &right[..len]).await).await.unwrap();
                }
            }
        }
    }
}

async fn discover(link: &mut Link) -> (mdns::Instances, mdns::Service, Ipv6Addr) {
    let addr: Ipv6Addr = "fe80::7".parse().unwrap();
    let mut seen = mdns::Instances::new(receiver::SERVICE_TYPE);
    let query = link.dns(A, &mdns::query_qu(&seen.questions())).await;
    let (questions, unicast) = mdns::questions(&query);
    assert!(unicast && questions.contains(&(receiver::SERVICE_TYPE.to_string(), 12)));
    let wrong = mdns::Service::new("_other._tcp.local", "other", "other.local", addr, 123, "x");
    seen.feed(&link.dns(B, &wrong.response(true)).await, addr);
    assert!(seen.devices(WAIT).is_empty());
    let service = mdns::Service::new(receiver::SERVICE_TYPE, "020000000007", "020000000007.local",
                                    addr, receiver::DEFAULT_PORT, &format!("flags={}", receiver::DEFAULT_FLAGS));
    let answer = link.dns(B, &service.response(true)).await;
    assert!(!seen.feed(&answer[..11], addr));
    assert!(seen.devices(WAIT).is_empty());
    for _ in 0..2 {
        assert!(seen.feed(&answer, addr));
        let devices = seen.devices(WAIT);
        assert_eq!(devices.len(), 1);
        assert_eq!(devices.get(&addr), Some(&receiver::DEFAULT_PORT));
    }
    let endpoint = *seen.devices(WAIT).keys().next().unwrap();
    (seen, service, endpoint)
}

#[derive(Clone, Copy, PartialEq)]
enum Case { Accept, Decline, NoAsk, Abandon }

async fn send<S: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin>(
    stream: S, host: String, case: Case, bytes: &[u8],
) {
    let mut conn = Conn::new(stream);
    let (status, body) = post_plist(&mut conn, &host, "/Discover", &plist::Dictionary::new(), WAIT).await.unwrap();
    assert_eq!(status, 200);
    let reply = plist::from_bytes::<plist::Value>(&body).unwrap().into_dictionary().unwrap();
    assert_eq!(reply.get("ReceiverComputerName").unwrap().as_string(), Some("Virtual receiver"));
    assert_eq!(reply.get("StatusCode").unwrap().as_signed_integer(), Some(100));
    assert!(!reply.contains_key("ReceiverRecordData"));

    let files = [OutgoingFile { path: NAME.into(), name: NAME.into(), size: bytes.len() as u64, mtime: 1700000000 }];
    if case != Case::NoAsk {
        let ask = ask_body("Virtual sender", &files, TID, None);
        assert!(!ask.contains_key("SenderRecordData"));
        let (status, _) = post_plist(&mut conn, &host, "/Ask", &ask, WAIT).await.unwrap();
        if case == Case::Decline {
            assert_eq!(status, receiver::DECLINED_STATUS);
            return;
        }
        assert_eq!(status, 200);
        if case == Case::Abandon { return; }
    }

    let mut packer = Packer::new(&files);
    let head = format!("POST /Upload HTTP/1.1\r\nHost: {host}\r\nTransferID: {TID}\r\nTotalBytes: {}\r\nContent-Type: {}\r\nTransfer-Encoding: chunked\r\n\r\n",
                       bytes.len(), packer.content_type());
    conn.write_all(head.as_bytes()).await.unwrap();
    if case == Case::Accept {
        let mut wire = vec![0; HEADROOM];
        packer.start(&mut wire).unwrap();
        packer.file(&files[0], &mut wire).unwrap();
        packer.data(bytes, &mut wire);
        packer.finish(&mut wire).unwrap();
        conn.write_all(frame_chunk(&mut wire)).await.unwrap();
        conn.write_all(b"0\r\n\r\n").await.unwrap();
    }
    conn.flush().await.unwrap();
    let response = conn.read_head(WAIT).await.unwrap().unwrap();
    assert_eq!(response.status(), if case == Case::Accept { 200 } else { receiver::DECLINED_STATUS });
}

async fn session(case: Case, secure: Option<tls::Scenario>, network: Option<network::Fault>) {
    assert!(std::env::var_os("NEKODROP_IDENTITY").is_none());
    let mut link = Link::open(network);
    let (mut seen, service, addr) = discover(&mut link).await;
    let dest = std::env::temp_dir().join(format!("ax-{}", uuid::Uuid::new_v4()));
    std::fs::create_dir(&dest).unwrap();
    let settings = Arc::new(Mutex::new(SettingsData {
        name: "Virtual receiver".into(), model: receiver::DEFAULT_MODEL.into(), dest: dest.clone(),
        ask: true, port: seen.devices(WAIT)[&addr], flags: receiver::DEFAULT_FLAGS,
        max_receive_percent: 30, interface_index: 0, preserve_timestamps: false, original_media: false,
    }));
    let incoming = Incoming::new(Events::stdout(), settings.clone());
    let interrupted = network.is_some_and(network::Fault::interrupts);
    let bytes: Vec<u8> = if network.is_some() {
        // Reproducible, poorly compressible data spans multiple TCP segments.
        use rand::{RngCore, SeedableRng};
        let mut data = vec![0; if interrupted { 49153 } else { 8193 }];
        rand::rngs::StdRng::seed_from_u64(8852).fill_bytes(&mut data);
        data
    } else {
        (0..4097u32).map(|i| (i.wrapping_mul(2654435761) >> 24) as u8).collect()
    };
    if let Some(scenario) = secure {
        tls::exercise(&mut link, addr, settings, incoming.clone(), &bytes, scenario).await;
    } else {
        let (_stop, rx) = tokio::sync::watch::channel(false);
        let (tx, left) = duplex(8192);
        let (right, receiver_stream) = duplex(8192);
        tokio::join!(
            link.bridge(left, right),
            send(tx, format_host(addr, 0), case, &bytes),
            receiver::ax_dispatch(receiver_stream, "fe80::1".into(), settings, incoming.clone(), rx),
            decide(&incoming, case),
        );
    }
    assert!(!incoming.busy());
    if case == Case::Accept && !interrupted {
        let path = dest.join(NAME);
        assert_eq!(std::fs::read(&path).unwrap(), bytes);
        std::fs::remove_file(path).unwrap();
    }
    assert_eq!(std::fs::read_dir(&dest).unwrap().count(), 0);
    std::fs::remove_dir(dest).unwrap();
    if !interrupted {
        assert!(seen.feed(&link.dns(B, &service.response(false)).await, addr));
        assert!(seen.devices(WAIT).is_empty());
    }
    link.close().await;
}

async fn decide(incoming: &Incoming, case: Case) {
    if case == Case::NoAsk { return; }
    while !incoming.answer("r1", case != Case::Decline) {
        tokio::task::yield_now().await;
    }
    assert!(!incoming.answer("r1", true));
}

async fn run(case: Case) {
    tokio::time::timeout(Duration::from_secs(25), session(case, None, None)).await.unwrap();
}

#[tokio::test]
async fn accepted_upload() { run(Case::Accept).await; }
#[tokio::test]
async fn declined_ask() { run(Case::Decline).await; }
#[tokio::test]
async fn upload_without_ask() { run(Case::NoAsk).await; }
#[tokio::test]
async fn abandoned_ask() { run(Case::Abandon).await; }
