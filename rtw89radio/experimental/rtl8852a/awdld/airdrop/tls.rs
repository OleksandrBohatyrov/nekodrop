// SPDX-License-Identifier: GPL-2.0-only
// Only compiled in the disposable test copy of nekodrop-airdrop.
use super::{decide, send, session, Case, Link, NAME, WAIT};
use crate::engine::{Events, Incoming, Settings};
use crate::sender::{self, DeliverError, Outcome, OutgoingFile, SendWatch};
use crate::{identity, receiver};
use rustls::{ClientConfig, ProtocolVersion};
use std::cell::RefCell;
use std::future::Future;
use std::net::Ipv6Addr;
use std::sync::atomic::Ordering;
use std::sync::Arc;
use std::time::Duration;
use tokio::io::{duplex, AsyncReadExt, AsyncWriteExt, DuplexStream};
use tokio_rustls::TlsAcceptor;

tokio::task_local! {
    static ENDPOINT: RefCell<Option<(Ipv6Addr, u16, DuplexStream)>>;
}

// A dial can consume only its own stream, exactly once. No socket fallback.
pub(crate) fn take(address: Ipv6Addr, port: u16, scope: u32) -> DuplexStream {
    ENDPOINT.with(|slot| {
        let (expected, service, stream) = slot.borrow_mut().take().expect("second dial");
        assert_eq!((address, port, scope), (expected, service, 0));
        stream
    })
}

fn server() -> TlsAcceptor {
    // NekoDrop's anonymous Windows identity, never the default profile.
    let dir = std::env::temp_dir().join(format!("ax-keys-{}", uuid::Uuid::new_v4()));
    std::fs::create_dir(&dir).unwrap();
    let config = identity::server_config(&dir).unwrap();
    for file in ["key.self-signed.pem", "certificate.self-signed.pem"] {
        std::fs::remove_file(dir.join(file)).unwrap();
    }
    std::fs::remove_dir(dir).unwrap();
    TlsAcceptor::from(config)
}

#[derive(Clone, Copy, PartialEq)]
pub(super) enum Scenario { Accept, Decline, Cancel, Changed, Reconnect, Shutdown, Interrupted }

struct Peer {
    addr: Ipv6Addr,
    port: u16,
    settings: Settings,
    incoming: Arc<Incoming>,
    client: Arc<ClientConfig>,
    acceptor: TlsAcceptor,
}

impl Peer {
    async fn exchange<T>(&self, link: &mut Link, scenario: Option<Scenario>,
                         client: impl Future<Output = T>) -> T {
        let (tx, left) = duplex(8192);
        let (right, rx) = duplex(8192);
        let slot = RefCell::new(Some((self.addr, self.port, tx)));
        let accept = async {
            let mut stream = self.acceptor.accept(rx).await.unwrap();
            let conn = &stream.get_ref().1;
            assert_eq!(conn.protocol_version(), Some(ProtocolVersion::TLSv1_3));
            assert!(conn.negotiated_cipher_suite().is_some());
            assert!(conn.peer_certificates().is_none());
            match scenario {
                Some(Scenario::Changed | Scenario::Shutdown | Scenario::Interrupted) => {
                    // A certificate change must stop the sender before any HTTP byte.
                    let mut byte = [0];
                    let result = stream.read(&mut byte).await;
                    match scenario {
                        Some(Scenario::Shutdown) => assert_eq!(result.unwrap(), 0),
                        Some(Scenario::Interrupted) =>
                            assert_eq!(result.unwrap_err().kind(), std::io::ErrorKind::UnexpectedEof),
                        _ => assert!(matches!(result, Ok(0)) ||
                            result.is_err_and(|e| e.kind() == std::io::ErrorKind::UnexpectedEof)),
                    }
                }
                _ => {
                    let (_stop, cancel) = tokio::sync::watch::channel(false);
                    receiver::ax_dispatch(stream, "fe80::1".into(), self.settings.clone(),
                                          self.incoming.clone(), cancel).await;
                }
            }
        };
        let transport = async {
            if let Some(fault) = link.1 {
                super::network::tcp(link, left, right, self.port, scenario, fault).await;
            } else {
                link.bridge(left, right).await;
            }
        };
        let (_, result, _) = tokio::join!(transport, ENDPOINT.scope(slot, client), accept);
        assert!(!self.incoming.busy());
        result
    }

    async fn connect(&self) -> tokio_rustls::client::TlsStream<DuplexStream> {
        sender::connect_tls(self.addr, self.port, 0, &self.client, WAIT).await.unwrap()
    }
}

pub(super) async fn exercise(link: &mut Link, addr: Ipv6Addr, settings: Settings,
                             incoming: Arc<Incoming>, bytes: &[u8], scenario: Scenario) {
    assert!(std::env::var_os("NEKODROP_REQUIRE_TPM_IDENTITY").is_none());
    let port = settings.lock().unwrap().port;
    let mut peer = Peer {
        addr, port, settings, incoming: incoming.clone(),
        client: identity::client_config().unwrap(), acceptor: server(),
    };
    let found = peer.exchange(link, None,
        sender::receiver_identity(addr, port, 0, peer.client.clone())).await.unwrap().unwrap();
    assert_eq!(found.name, peer.settings.lock().unwrap().name);
    assert_eq!(found.model.as_deref(), Some(receiver::DEFAULT_MODEL));
    let watch = SendWatch::new(Events::stdout(), "s1".into(), bytes.len() as u64,
                               found.certificate, Box::new(|| {}));

    if scenario == Scenario::Changed {
        // Replace the virtual receiver between discovery and the transfer.
        peer.acceptor = server();
    }
    if matches!(scenario, Scenario::Shutdown | Scenario::Interrupted) {
        peer.exchange(link, Some(scenario), async {
            let mut stream = peer.connect().await;
            watch.connected(&stream).unwrap();
            if scenario == Scenario::Shutdown {
                stream.shutdown().await.unwrap();
            }
        }).await;
        return;
    }
    if scenario == Scenario::Reconnect {
        // Same receiver and same sender, but the prior accepted stream is gone.
        for case in [Case::Abandon, Case::NoAsk] {
            let exchange = peer.exchange(link, None, async {
                let stream = peer.connect().await;
                watch.connected(&stream).unwrap();
                send(stream, sender::format_host(addr, 0), case, bytes).await;
            });
            tokio::join!(exchange, decide(&incoming, case));
        }
        return;
    }

    let path = std::env::temp_dir().join(format!("ax-source-{}", uuid::Uuid::new_v4()));
    if scenario == Scenario::Accept {
        let mut file = std::fs::File::create_new(&path).unwrap();
        std::io::Write::write_all(&mut file, bytes).unwrap();
    }
    let files = [OutgoingFile { path: path.clone(), name: NAME.into(), size: bytes.len() as u64,
                                mtime: 1700000000 }];
    let deliver = sender::deliver(addr, port, 0, peer.client.clone(), "Virtual sender", &files, None, &watch);
    let action = async {
        match scenario {
            Scenario::Accept => decide(&incoming, Case::Accept).await,
            Scenario::Decline => decide(&incoming, Case::Decline).await,
            Scenario::Cancel => {
                while !incoming.busy() { tokio::task::yield_now().await; }
                watch.cancel();
            }
            _ => {}
        }
    };
    let (result, _) = tokio::join!(peer.exchange(link, Some(scenario), deliver), action);
    if scenario == Scenario::Accept {
        assert_eq!(std::fs::read(&path).unwrap(), bytes);
        std::fs::remove_file(path).unwrap();
    }
    assert_eq!(watch.reached.load(Ordering::Acquire), scenario != Scenario::Changed);
    assert_eq!(watch.was_accepted.load(Ordering::Acquire), scenario == Scenario::Accept);
    assert!(!incoming.answer("r1", true));
    if link.1.is_some_and(super::network::Fault::interrupts) {
        assert!(matches!(result, Err(DeliverError::Failed { .. } | DeliverError::Retryable { .. })));
        return;
    }
    match scenario {
        Scenario::Accept => assert_eq!(result.unwrap(), Outcome::Sent),
        Scenario::Decline => assert_eq!(result.unwrap(), Outcome::Declined),
        Scenario::Changed => assert!(matches!(result, Err(DeliverError::ReceiverChanged))),
        Scenario::Cancel => assert!(matches!(result, Err(DeliverError::Cancelled))),
        _ => unreachable!(),
    }
}

async fn run(scenario: Scenario) {
    let case = if scenario == Scenario::Accept { Case::Accept } else { Case::NoAsk };
    tokio::time::timeout(Duration::from_secs(25), session(case, Some(scenario), None)).await.unwrap();
}

#[tokio::test]
async fn accepted_upload() { run(Scenario::Accept).await; }
#[tokio::test]
async fn declined_ask() { run(Scenario::Decline).await; }
#[tokio::test]
async fn cancelled_ask() { run(Scenario::Cancel).await; }
#[tokio::test]
async fn changed_certificate() { run(Scenario::Changed).await; }
#[tokio::test]
async fn consent_is_connection_scoped() { run(Scenario::Reconnect).await; }
#[tokio::test]
async fn close_notify() { run(Scenario::Shutdown).await; }
#[tokio::test]
async fn abrupt_eof() { run(Scenario::Interrupted).await; }
