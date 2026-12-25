// SPDX-License-Identifier: GPL-2.0-only
use super::*;
use crate::recovery_journal::tests::{inventory, proxy, session, vendor};
use crate::supervisor::{offline_supervisor, RadioState};
use serde_json::json;
use std::fs;
use std::process::Command;
use std::sync::Arc;
use std::time::Instant;
use tempfile::{tempdir, TempDir};

mod finalization;

struct Site {
    _root: TempDir,
    owner: Coordinator,
}

impl Site {
    fn new() -> Self {
        let root = tempdir().unwrap();
        let journal = root.path().join("journal");
        let checkpoint = root.path().join("checkpoint");
        let trusted = root.path().join("trusted");
        fs::create_dir(&journal).unwrap();
        fs::create_dir(&checkpoint).unwrap();
        fs::create_dir(&trusted).unwrap();
        let owner = Coordinator { journal, checkpoint, trusted };
        Registry::provision(&owner).unwrap();
        Self { _root: root, owner }
    }

    fn saved() -> Self {
        let site = Self::new();
        site.owner.register(session(), proxy(), &inventory(vendor())).unwrap();
        site
    }

    fn journal(&self) -> PathBuf {
        self.owner.journal.join(JOURNAL_NAME)
    }

    fn checkpoint(&self) -> PathBuf {
        self.owner.checkpoint.join(JOURNAL_NAME)
    }
}

#[derive(Default)]
struct Sim {
    expected: Option<Session>,
    calls: usize,
    reads: usize,
    native: bool,
    receipt: Option<Receipt>,
    busy: bool,
    rebooted: bool,
    lose_wlan: bool,
    crash_marker: Option<PathBuf>,
}

#[derive(Clone, Default)]
struct Backend(Arc<Mutex<Sim>>);

impl RecoveryBackend for Backend {
    fn observe(&mut self) -> Result<Inventory> {
        let mut sim = self.0.lock().unwrap();
        sim.reads += 1;
        let mut state = inventory(if sim.native { vendor() } else { proxy() });
        state.bind_pending = sim.busy;
        state.wlan_ok = !sim.lose_wlan;
        if sim.rebooted {
            state.boot = Uuid::from_u128(8);
        }
        Ok(state)
    }

    fn restore_once(&mut self, snapshot: &Snapshot, bytes: &[u8]) -> Receipt {
        assert_eq!(snapshot.session, self.0.lock().unwrap().expected.clone().unwrap_or_else(session));
        assert_eq!(snapshot.native, vendor());
        assert_eq!(bytes, crate::recovery_journal::oem::image().as_slice());
        let mut sim = self.0.lock().unwrap();
        sim.calls += 1;
        assert_eq!(sim.calls, 1, "duplicate dispatch");
        if let Some(path) = &sim.crash_marker {
            let mut f = File::create_new(path).unwrap();
            f.write_all(b"sent").unwrap();
            f.sync_all().unwrap();
            std::process::exit(75);
        }
        let receipt = sim.receipt.take().unwrap_or(Receipt::Applied);
        sim.native = matches!(receipt, Receipt::Applied);
        receipt
    }
}

fn startup(owner: &Coordinator, backend: &Backend) -> Startup {
    owner.clone().startup(backend.clone())
}

// Real Supervisor commands and watchdog, no WindowsHardwareBackend.
fn boot_parked(site: &Site, backend: &Backend, expected: Decision) {
    let (s, ops) = offline_supervisor(startup(&site.owner, backend));
    assert!(s.handle_command(1, &json!({"do":"wake"})).is_empty());
    s.boot();
    let state = if expected == Decision::Restored { RadioState::Off } else { RadioState::Error };
    assert_eq!(s.state(), state);
    let status = s.handle_command(2, &json!({"do":"status"}));
    assert_eq!(status[0]["detail"], format!("offline recovery: {expected:?}"));
    let reads = backend.0.lock().unwrap().reads;
    s.boot();
    s.woke(Instant::now());
    for action in ["wake", "cards", "wifi-scan", "quit"] {
        assert!(s.handle_command(3, &json!({"do":action})).is_empty());
        s.tick(Instant::now());
    }
    s.shutdown();
    assert_eq!(s.state(), state);
    assert_eq!(backend.0.lock().unwrap().reads, reads);
    assert_eq!(ops(), vec!["load"], "normal startup or hand-back leaked");
}

#[test]
fn no_session_permits_normal_mock_startup() {
    let site = Site::new();
    let backend = Backend::default();
    let (s, ops) = offline_supervisor(startup(&site.owner, &backend));
    s.boot();
    assert_eq!(ops(), vec!["load", "initialize", "manual", "find"]);
    assert_eq!(backend.0.lock().unwrap().reads, 0);
    assert!(!site.journal().exists() && !site.checkpoint().exists());
}

#[test]
fn startup_restores_once_and_restart_only_verifies() {
    let site = Site::saved();
    let backend = Backend::default();
    boot_parked(&site, &backend, Decision::Restored);
    assert_eq!(backend.0.lock().unwrap().reads, 3);
    boot_parked(&site, &backend, Decision::Restored);
    assert_eq!(backend.0.lock().unwrap().reads, 4);
    assert_eq!(backend.0.lock().unwrap().calls, 1);
    assert_eq!(fs::read(site.journal()).unwrap(), fs::read(site.checkpoint()).unwrap());
}

#[test]
fn already_native_skips_dispatch() {
    let site = Site::saved();
    let backend = Backend::default();
    backend.0.lock().unwrap().native = true;
    boot_parked(&site, &backend, Decision::Restored);
    assert_eq!(backend.0.lock().unwrap().calls, 0);
}

#[test]
fn incomplete_or_corrupt_pair_never_looks_clean() {
    for case in 0..5 {
        let site = Site::saved();
        let backend = Backend::default();
        match case {
            0 => fs::remove_file(site.journal()).unwrap(),
            1 => fs::remove_file(site.checkpoint()).unwrap(),
            2 => fs::write(site.journal(), b"broken").unwrap(),
            3 => fs::write(site.checkpoint(), b"broken").unwrap(),
            _ => {
                let other = Site::new();
                let mut id = session();
                id.id = Uuid::from_u128(99);
                other.owner.register(id, proxy(), &inventory(vendor())).unwrap();
                fs::copy(other.checkpoint(), site.checkpoint()).unwrap();
            }
        }
        assert!(site.owner.register(session(), proxy(), &inventory(vendor())).is_err());
        boot_parked(&site, &backend, Decision::Blocked);
        assert_eq!(backend.0.lock().unwrap().reads, 0);
    }
}

#[test]
fn either_copy_rolled_back_is_blocked_before_observation() {
    for checkpoint in [true, false] {
        let site = Site::saved();
        let backend = Backend::default();
        let path = if checkpoint { site.checkpoint() } else { site.journal() };
        let saved = fs::read(&path).unwrap();
        boot_parked(&site, &backend, Decision::Restored);
        fs::write(path, saved).unwrap();
        let restart = Backend::default();
        boot_parked(&site, &restart, Decision::Blocked);
        assert_eq!(restart.0.lock().unwrap().reads, 0);
    }
}

#[test]
fn loss_of_both_copies_does_not_authorize_normal_boot() {
    let site = Site::saved();
    fs::remove_file(site.journal()).unwrap();
    fs::remove_file(site.checkpoint()).unwrap();
    let backend = Backend::default();
    boot_parked(&site, &backend, Decision::Blocked);
    assert!(site.owner.register(session(), proxy(), &inventory(vendor())).is_err());
    assert_eq!(backend.0.lock().unwrap().reads, 0);
}

#[test]
fn rolling_back_both_copies_cannot_rearm_dispatch() {
    let site = Site::saved();
    let old = fs::read(site.journal()).unwrap();
    boot_parked(&site, &Backend::default(), Decision::Restored);
    fs::write(site.journal(), &old).unwrap();
    fs::write(site.checkpoint(), &old).unwrap();
    let restart = Backend::default();
    boot_parked(&site, &restart, Decision::Blocked);
    assert_eq!(restart.0.lock().unwrap().reads, 0);
}

#[test]
fn missing_or_partial_pin_is_never_reconstructed() {
    for len in [0, 1, 31, 32, 33] {
        let site = Site::saved();
        let pin = site.owner.checkpoint.join("startup.lock");
        fs::write(&pin, vec![0; len]).unwrap();
        let restart = Backend::default();
        boot_parked(&site, &restart, Decision::Blocked);
        assert_eq!(restart.0.lock().unwrap().reads, 0);
        assert_eq!(fs::read(pin).unwrap(), vec![0; len]);
    }
}

#[test]
fn interrupted_dual_commit_cannot_dispatch() {
    let site = Site::saved();
    let mut file = open(&site.owner.checkpoint, false).unwrap();
    let mut record = read(&mut file).unwrap();
    advance(&mut file, &mut record, Phase::Intent(Uuid::from_u128(7))).unwrap();
    drop(file);
    let backend = Backend::default();
    boot_parked(&site, &backend, Decision::Blocked);
    assert_eq!(backend.0.lock().unwrap().reads, 0);
}

#[test]
fn concurrent_owner_and_pending_operation_stop_startup() {
    let site = Site::saved();
    let backend = Backend::default();
    let owner = site.owner.lock().unwrap();
    boot_parked(&site, &backend, Decision::Blocked);
    assert_eq!(backend.0.lock().unwrap().reads, 0);
    drop(owner);
    backend.0.lock().unwrap().busy = true;
    boot_parked(&site, &backend, Decision::Blocked);
    assert_eq!(backend.0.lock().unwrap().calls, 0);
}

#[test]
fn verification_failure_does_not_repeat_dispatch() {
    let site = Site::saved();
    let backend = Backend::default();
    backend.0.lock().unwrap().lose_wlan = true;
    boot_parked(&site, &backend, Decision::Quarantined);
    backend.0.lock().unwrap().lose_wlan = false;
    boot_parked(&site, &backend, Decision::Restored);
    assert_eq!(backend.0.lock().unwrap().calls, 1);
}

#[test]
fn reboot_or_unknown_waits_for_new_boot_and_exact_proof() {
    for receipt in [Receipt::RebootRequired, Receipt::Unknown] {
        let site = Site::saved();
        let backend = Backend::default();
        let first = match receipt {
            Receipt::RebootRequired => Decision::AwaitReboot,
            _ => Decision::Quarantined,
        };
        backend.0.lock().unwrap().receipt = Some(receipt);
        boot_parked(&site, &backend, first);
        boot_parked(&site, &backend, Decision::AwaitReboot);
        backend.0.lock().unwrap().rebooted = true;
        boot_parked(&site, &backend, Decision::Quarantined);
        backend.0.lock().unwrap().native = true;
        boot_parked(&site, &backend, Decision::Restored);
        assert_eq!(backend.0.lock().unwrap().calls, 1);
    }
}

#[test]
fn process_exit_inside_supervisor_boot_never_replays() {
    const CHILD: &str = "NEKODROP_OFFLINE_SUPERVISOR_CHILD";
    if std::env::var_os(CHILD).is_some() {
        let owner = Coordinator {
            journal: "journal".into(),
            checkpoint: "checkpoint".into(),
            trusted: "trusted".into(),
        };
        let backend = Backend::default();
        backend.0.lock().unwrap().crash_marker = Some("sent".into());
        let (s, _) = offline_supervisor(startup(&owner, &backend));
        s.boot();
        panic!("child should have exited during dispatch");
    }
    let site = Site::saved();
    let status = Command::new(std::env::current_exe().unwrap())
        .args(["--exact", "recovery_journal::coordinator::tests::process_exit_inside_supervisor_boot_never_replays"])
        .env(CHILD, "1")
        .current_dir(site._root.path())
        .status().unwrap();
    assert_eq!(status.code(), Some(75));
    assert_eq!(fs::read(site._root.path().join("sent")).unwrap(), b"sent");
    let restart = Backend::default();
    boot_parked(&site, &restart, Decision::AwaitReboot);
    assert_eq!(restart.0.lock().unwrap().calls, 0);
}
