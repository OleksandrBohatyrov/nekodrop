// SPDX-License-Identifier: GPL-2.0-only
use super::*;
use std::fs;
use std::process::Command;
use tempfile::{tempdir, TempDir};

pub(super) fn session() -> Session {
    Session {
        id: Uuid::from_u128(42),
        instance: format!(r"{HARDWARE}\SIM1"),
        hardware: HARDWARE.into(),
    }
}

pub(super) fn vendor() -> Package {
    Package {
        published_inf: "oem42.inf".into(),
        provider: "Realtek".into(),
        service: "rtwlane6".into(),
        version: "6001.0.10.340".into(),
        sha256: Sha256::digest(b"synthetic OEM package").into(),
    }
}

pub(super) fn proxy() -> Package {
    Package {
        published_inf: "oem99.inf".into(),
        provider: "winairdrop project".into(),
        service: "WUDFRd".into(),
        version: "fixture".into(),
        sha256: Sha256::digest(b"synthetic proxy").into(),
    }
}

fn candidate(package: Package) -> Candidate {
    Candidate { package, trusted: true, hardware: HARDWARE.into() }
}

pub(super) fn inventory(package: Package) -> Inventory {
    Inventory {
        boot: Uuid::from_u128(7),
        devices: vec![(session().instance, candidate(package))],
        packages: vec![(candidate(vendor()), b"synthetic OEM package".to_vec())],
        idle_proven: true,
        bind_pending: false,
        wlan_ok: true,
        bluetooth_ok: true,
    }
}

fn setup() -> TempDir {
    let dir = tempdir().unwrap();
    capture(dir.path(), session(), proxy(), &inventory(vendor())).unwrap();
    dir
}

fn path(dir: &TempDir) -> std::path::PathBuf {
    dir.path().join("rtl8852ae-recovery.v1")
}

struct Fake {
    reads: usize,
    calls: usize,
    receipt: Option<Receipt>,
    observe_at: fn(usize) -> Inventory,
}

impl Fake {
    fn new() -> Self {
        Self {
            reads: 0,
            calls: 0,
            receipt: Some(Receipt::Applied),
            observe_at: |_| inventory(proxy()),
        }
    }

    fn resume(&mut self, dir: &TempDir) -> Result<Outcome> {
        resume(dir.path(), &session(), self)
    }
}

impl RecoveryBackend for Fake {
    fn observe(&mut self) -> Result<Inventory> {
        self.reads += 1;
        Ok((self.observe_at)(self.reads))
    }

    fn restore_once(&mut self, snapshot: &Snapshot, image: &[u8]) -> Receipt {
        assert_eq!(image, b"synthetic OEM package");
        assert_eq!(snapshot.session, session());
        assert_eq!(snapshot.native, vendor());
        assert_eq!(snapshot.proxy, proxy());
        self.calls += 1;
        self.receipt.take().expect("repeated binding")
    }
}

#[test]
fn durable_round_trip_and_terminal_recheck() {
    let dir = setup();
    let mut fake = Fake::new();
    assert_eq!(fake.resume(&dir).unwrap(), Outcome::CheckAgain);
    assert_eq!(fake.calls, 1);
    let mut restart = Fake::new();
    assert_eq!(restart.resume(&dir).unwrap(), Outcome::Quarantined);
    restart.observe_at = |_| inventory(vendor());
    assert_eq!(restart.resume(&dir).unwrap(), Outcome::Verified);
    let bytes = fs::read(path(&dir)).unwrap();
    assert_eq!(restart.resume(&dir).unwrap(), Outcome::Verified);
    restart.observe_at = |_| inventory(proxy());
    assert_eq!(restart.resume(&dir).unwrap(), Outcome::Quarantined);
    assert_eq!(restart.calls, 0);
    assert_eq!(fs::read(path(&dir)).unwrap(), bytes);
}

#[test]
fn capture_requires_native_proof_and_never_overwrites() {
    let dir = tempdir().unwrap();
    for field in 0..8 {
        let mut state = inventory(vendor());
        match field {
            0 => state.devices.clear(),
            1 => state.devices[0].1.package = proxy(),
            2 => state.devices[0].1.trusted = false,
            3 => state.devices[0].1.package.version = "6001.0.10.341".into(),
            4 => state.packages.clear(),
            5 => state.devices[0].1.package.published_inf = r"..\oem42.inf".into(),
            6 => state.idle_proven = false,
            _ => state.packages[0].0.trusted = false,
        }
        assert!(capture(dir.path(), session(), proxy(), &state).is_err());
        assert!(!path(&dir).exists());
    }
    capture(dir.path(), session(), proxy(), &inventory(vendor())).unwrap();
    let bytes = fs::read(path(&dir)).unwrap();
    assert!(capture(dir.path(), session(), proxy(), &inventory(vendor())).is_err());
    assert_eq!(fs::read(path(&dir)).unwrap(), bytes);
}

#[test]
fn missing_conflicting_or_untrusted_evidence_stops_dispatch() {
    let dir = setup();
    let mut fake = Fake::new();
    for field in 0..18 {
        let mut state = inventory(proxy());
        match field {
            0 => state.devices.clear(),
            1 => state.devices.push(state.devices[0].clone()),
            2 => state.devices[0].0.push('2'),
            3 => state.devices[0].1.hardware.push('0'),
            4 => state.devices[0].1.trusted = false,
            5 => state.idle_proven = false,
            6 => state.bind_pending = true,
            7 => state.packages.clear(),
            8 => state.packages.push(state.packages[0].clone()),
            9 => state.packages[0].0.trusted = false,
            10 => state.packages[0].0.hardware.push('0'),
            11 => state.packages[0].0.package.version.push('0'),
            12 => state.packages[0].0.package.sha256[0] ^= 1,
            13 => state.packages[0].0.package.service.push('0'),
            14 => state.packages[0].0.package.provider.push('0'),
            15 => state.packages[0].0.package.published_inf = "oem55.inf".into(),
            16 => state.packages[0].1[0] ^= 1,
            _ => state.boot = Uuid::nil(),
        }
        struct Invalid(Option<Inventory>);
        impl RecoveryBackend for Invalid {
            fn observe(&mut self) -> Result<Inventory> { Ok(self.0.take().unwrap()) }
            fn restore_once(&mut self, _: &Snapshot, _: &[u8]) -> Receipt { panic!("unexpected bind") }
        }
        assert!(matches!(resume(dir.path(), &session(), &mut Invalid(Some(state))), Err(Error::Blocked)));
    }
    fake.observe_at = |_| {
        let mut s = inventory(proxy());
        s.devices[0].1.package.sha256[0] ^= 1;
        s
    };
    assert_eq!(fake.resume(&dir).unwrap(), Outcome::Quarantined);
    assert_eq!(fake.calls, 0);
}

#[test]
fn changed_instance_after_intent_consumes_attempt() {
    let dir = setup();
    let mut fake = Fake::new();
    fake.observe_at = |n| {
        let mut state = inventory(proxy());
        if n == 2 { state.devices[0].0.push('2'); }
        state
    };
    assert!(matches!(fake.resume(&dir), Err(Error::Blocked)));
    assert_eq!(fake.calls, 0);
    assert_eq!(fake.resume(&dir).unwrap(), Outcome::AwaitReboot);
    fake.observe_at = |_| {
        let mut s = inventory(proxy());
        s.boot = Uuid::from_u128(8);
        s
    };
    assert_eq!(fake.resume(&dir).unwrap(), Outcome::Quarantined);
    assert_eq!(fake.calls, 0);
}

#[test]
fn substituted_package_after_intent_never_reaches_executor() {
    let dir = setup();
    let mut fake = Fake::new();
    fake.observe_at = |n| {
        let mut state = inventory(proxy());
        if n == 2 {
            state.packages[0].1.push(0);
        }
        state
    };
    assert!(matches!(fake.resume(&dir), Err(Error::Blocked)));
    assert_eq!(fake.resume(&dir).unwrap(), Outcome::AwaitReboot);
    assert_eq!(fake.calls, 0);
}

#[test]
fn unknown_or_reboot_requires_fresh_boot_and_native_proof() {
    for receipt in [Receipt::Unknown, Receipt::RebootRequired] {
        let dir = setup();
        let mut fake = Fake::new();
        let expected = match receipt {
            Receipt::Unknown => Outcome::Quarantined,
            _ => Outcome::AwaitReboot,
        };
        fake.receipt = Some(receipt);
        assert_eq!(fake.resume(&dir).unwrap(), expected);
        fake.observe_at = |_| inventory(vendor());
        assert_eq!(fake.resume(&dir).unwrap(), Outcome::AwaitReboot);
        fake.observe_at = |_| {
            let mut s = inventory(vendor());
            s.boot = Uuid::from_u128(8);
            s
        };
        assert_eq!(fake.resume(&dir).unwrap(), Outcome::Verified);
        assert_eq!(fake.calls, 1);
    }
}

#[test]
fn native_requires_both_radios_and_exact_package() {
    let dir = setup();
    let mut fake = Fake::new();
    fake.observe_at = |n| {
        let mut s = inventory(vendor());
        match n {
            1 => s.wlan_ok = false,
            2 => s.bluetooth_ok = false,
            3 => s.devices[0].1.package.version.push('0'),
            4 => s.devices[0].1.package.sha256[0] ^= 1,
            _ => {}
        }
        s
    };
    for _ in 0..4 {
        assert_eq!(fake.resume(&dir).unwrap(), Outcome::Quarantined);
    }
    assert_eq!(fake.resume(&dir).unwrap(), Outcome::Verified);
    assert_eq!(fake.calls, 0);
}

#[test]
fn missing_locked_or_stale_session_is_not_recreated() {
    let dir = tempdir().unwrap();
    let mut fake = Fake::new();
    assert!(fake.resume(&dir).is_err());
    assert!(!path(&dir).exists());
    let saved = setup();
    let lock = open(saved.path(), false).unwrap();
    assert!(fake.resume(&saved).is_err());
    drop(lock);
    let mut wrong = session();
    wrong.id = Uuid::new_v4();
    assert!(resume(saved.path(), &wrong, &mut fake).is_err());
    assert_eq!(fake.reads, 0);
}

#[test]
fn corrupt_or_torn_files_never_fall_back() {
    let dir = setup();
    let mut fake = Fake::new();
    fake.resume(&dir).unwrap();
    let bytes = fs::read(path(&dir)).unwrap();
    let mut restart = Fake::new();
    for len in [0, 1, SLOT, SLOT + 1, SIZE - 1, SIZE + 1] {
        let mut bad = bytes.clone();
        bad.resize(len, 0);
        fs::write(path(&dir), bad).unwrap();
        assert!(matches!(restart.resume(&dir), Err(Error::Corrupt)));
    }
    for offset in [0, DATA, SLOT + 9, 2 * SLOT + DATA, SIZE - 1] {
        let mut bad = bytes.clone();
        bad[offset] ^= 1;
        fs::write(path(&dir), &bad).unwrap();
        assert!(matches!(restart.resume(&dir), Err(Error::Corrupt)));
        assert_eq!(fs::read(path(&dir)).unwrap(), bad);
    }
    let mut gap = bytes;
    gap[SLOT..2 * SLOT].copy_from_slice(&unused(1));
    fs::write(path(&dir), gap).unwrap();
    assert!(matches!(restart.resume(&dir), Err(Error::Corrupt)));
    assert_eq!(restart.reads, 0);
}

#[test]
fn valid_checksum_cannot_override_schema_or_transition_rules() {
    let dir = setup();
    let mut fake = Fake::new();
    for fault in 0..5 {
        let mut file = open(dir.path(), false).unwrap();
        let mut record = read(&mut file).unwrap();
        let first = encode(&record).unwrap();
        record.previous.copy_from_slice(&first[DATA..]);
        record.sequence = 1;
        record.phase = Phase::Intent(Uuid::from_u128(7));
        match fault {
            0 => record.schema = 2,
            1 => record.sequence = 2,
            2 => record.phase = Phase::Checking,
            3 => record.previous[0] ^= 1,
            _ => record.snapshot.native.sha256[0] ^= 1,
        }
        file.seek(SeekFrom::Start(SLOT as u64)).unwrap();
        file.write_all(&encode(&record).unwrap()).unwrap();
        drop(file);
        assert!(matches!(fake.resume(&dir), Err(Error::Corrupt)));
        let mut file = open(dir.path(), false).unwrap();
        file.seek(SeekFrom::Start(SLOT as u64)).unwrap();
        file.write_all(&unused(1)).unwrap();
    }
    assert_eq!(fake.reads, 0);
}

#[test]
fn erasing_last_intent_does_not_restore_dispatch_permission() {
    let dir = setup();
    let mut fake = Fake::new();
    fake.receipt = Some(Receipt::Unknown);
    assert_eq!(fake.resume(&dir).unwrap(), Outcome::Quarantined);
    let mut bytes = fs::read(path(&dir)).unwrap();
    let mut restart = Fake::new();
    for erased in [0, 0xff] {
        bytes[SLOT..2 * SLOT].fill(erased);
        fs::write(path(&dir), &bytes).unwrap();
        assert!(matches!(restart.resume(&dir), Err(Error::Corrupt)));
    }
    assert_eq!(restart.reads, 0);
}

// Launch only this test in a child. Exit bypasses Rust destructors while the
// exclusive journal handle is live. A separate marker counts the fake action.
#[test]
fn crash_at_dispatch_boundary() {
    const STEP: &str = "NEKODROP_OFFLINE_CRASH_STEP";
    if let Ok(step) = std::env::var(STEP) {
        struct Abrupt {
            reads: usize,
            before: bool,
        }
        impl RecoveryBackend for Abrupt {
            fn observe(&mut self) -> Result<Inventory> {
                self.reads += 1;
                if self.before && self.reads == 2 {
                    std::process::exit(73);
                }
                Ok(inventory(proxy()))
            }

            fn restore_once(&mut self, _: &Snapshot, _: &[u8]) -> Receipt {
                let mut marker = File::create_new("fake-dispatch").unwrap();
                marker.write_all(b"one").unwrap();
                marker.sync_all().unwrap();
                std::process::exit(74);
            }
        }
        let mut abrupt = Abrupt { reads: 0, before: step == "before" };
        panic!("expected abrupt exit, got {:?}", resume(Path::new("."), &session(), &mut abrupt));
    }
    for (step, code) in [("before", 73), ("after", 74)] {
        let dir = setup();
        let status = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "recovery_journal::tests::crash_at_dispatch_boundary"])
            .env(STEP, step)
            .current_dir(dir.path())
            .status().unwrap();
        assert_eq!(status.code(), Some(code));
        assert_eq!(dir.path().join("fake-dispatch").exists(), step == "after");
        let mut restart = Fake::new();
        assert_eq!(restart.resume(&dir).unwrap(), Outcome::AwaitReboot);
        assert_eq!(restart.calls, 0);
    }
}
