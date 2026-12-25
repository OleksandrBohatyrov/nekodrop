// SPDX-License-Identifier: GPL-2.0-only
use super::*;
use super::super::lifecycle::Boundary;

fn restored() -> (Site, Backend) {
    let site = Site::saved();
    let backend = Backend::default();
    boot_parked(&site, &backend, Decision::Restored);
    (site, backend)
}

fn closed_copy(root: &Path, id: Uuid) -> PathBuf {
    root.join(format!("closed-{id}")).join(JOURNAL_NAME)
}

fn check_clear(site: &Site) {
    let backend = Backend::default();
    let (s, ops) = offline_supervisor(startup(&site.owner, &backend));
    s.boot();
    assert_eq!(ops(), vec!["load", "initialize", "manual", "find"]);
    assert_eq!(backend.0.lock().unwrap().reads, 0);
}

#[test]
fn three_cycles_keep_archives_and_reject_uuid_reuse() {
    let site = Site::new();
    let mut previous = Vec::new();
    for number in 42..45 {
        let mut id = session();
        id.id = Uuid::from_u128(number);
        site.owner.register(id.clone(), proxy(), &inventory(vendor())).unwrap();
        let mut backend = Backend::default();
        backend.0.lock().unwrap().expected = Some(id.clone());
        boot_parked(&site, &backend, Decision::Restored);
        let bytes = fs::read(site.journal()).unwrap();
        site.owner.finalize(&id, &mut backend, |_| {}).unwrap();
        assert_eq!(backend.0.lock().unwrap().calls, 1);
        assert!(!site.journal().exists() && !site.checkpoint().exists());
        assert!(site.owner.finalize(&id, &mut backend, |_| {}).is_err());
        previous.push((id, bytes));
        for (closed, original) in &previous {
            for root in [&site.owner.journal, &site.owner.checkpoint] {
                assert_eq!(&fs::read(closed_copy(root, closed.id)).unwrap(), original);
            }
            assert!(site.owner.register(closed.clone(), proxy(), &inventory(vendor())).is_err());
        }
        check_clear(&site);
    }
}

#[test]
fn only_verified_exact_owner_can_seal() {
    let site = Site::saved();
    let mut backend = Backend::default();
    assert!(site.owner.finalize(&session(), &mut backend, |_| {}).is_err());
    assert_eq!(backend.0.lock().unwrap().reads, 0);
    boot_parked(&site, &backend, Decision::Restored);
    let mut wrong = session();
    wrong.id = Uuid::from_u128(43);
    assert!(site.owner.finalize(&wrong, &mut backend, |_| {}).is_err());
    let owner = site.owner.lock().unwrap();
    assert!(site.owner.finalize(&session(), &mut backend, |_| {}).is_err());
    drop(owner);
    assert!(site.owner.register(wrong, proxy(), &inventory(vendor())).is_err());
    site.owner.finalize(&session(), &mut backend, |_| {}).unwrap();
    check_clear(&site);
}

#[test]
fn intent_and_checking_cannot_be_archived() {
    for unknown in [false, true] {
        let site = Site::saved();
        let mut backend = Backend::default();
        if unknown {
            backend.0.lock().unwrap().receipt = Some(Receipt::Unknown);
        } else {
            backend.0.lock().unwrap().lose_wlan = true;
        }
        boot_parked(&site, &backend, Decision::Quarantined);
        let bytes = fs::read(site.journal()).unwrap();
        assert!(site.owner.finalize(&session(), &mut backend, |_| {}).is_err());
        assert_eq!(fs::read(site.journal()).unwrap(), bytes);
        assert_eq!(backend.0.lock().unwrap().calls, 1);
    }
}

struct Evidence {
    count: usize,
    fault: fn(&mut Inventory),
    fail_at: usize,
}

impl RecoveryBackend for Evidence {
    fn observe(&mut self) -> Result<Inventory> {
        self.count += 1;
        let mut state = inventory(vendor());
        if self.count == self.fail_at {
            (self.fault)(&mut state);
        }
        Ok(state)
    }
    fn restore_once(&mut self, _: &Snapshot, _: &[u8]) -> Receipt {
        panic!("finalization must never bind")
    }
}

#[test]
fn fresh_proof_is_mandatory_even_after_verified() {
    let (site, _) = restored();
    let faults: [fn(&mut Inventory); 10] = [
        |s| s.devices.clear(),
        |s| s.devices[0].0.push('2'),
        |s| s.devices[0].1.package.version.push('0'),
        |s| s.packages.clear(),
        |s| s.packages[0].1.push(0),
        |s| s.packages[0].0.trusted = false,
        |s| s.idle_proven = false,
        |s| s.bind_pending = true,
        |s| s.wlan_ok = false,
        |s| s.bluetooth_ok = false,
    ];
    for fault in faults {
        let mut backend = Evidence { count: 0, fault, fail_at: 1 };
        assert!(site.owner.finalize(&session(), &mut backend, |_| {}).is_err());
        assert_eq!(backend.count, 1);
        assert!(site.journal().exists() && site.checkpoint().exists());
    }
}

#[test]
fn proof_lost_after_moves_keeps_startup_parked() {
    let (site, backend) = restored();
    let mut changing = Evidence { count: 0, fault: |s| s.idle_proven = false, fail_at: 3 };
    assert!(site.owner.finalize(&session(), &mut changing, |_| {}).is_err());
    assert_eq!(changing.count, 3);
    backend.0.lock().unwrap().busy = true;
    boot_parked(&site, &backend, Decision::Blocked);
    backend.0.lock().unwrap().busy = false;
    boot_parked(&site, &backend, Decision::Restored);
    assert_eq!(backend.0.lock().unwrap().calls, 1);
    check_clear(&site);
}

#[test]
fn archive_collision_never_overwrites() {
    let (site, mut backend) = restored();
    let target = closed_copy(&site.owner.checkpoint, session().id);
    fs::create_dir(target.parent().unwrap()).unwrap();
    fs::write(&target, b"existing").unwrap();
    assert!(site.owner.finalize(&session(), &mut backend, |_| {}).is_err());
    assert_eq!(fs::read(target).unwrap(), b"existing");
    assert!(site.journal().exists() && site.checkpoint().exists());
}

#[test]
fn damaged_or_missing_archive_blocks_boot_and_registration() {
    for missing in [false, true] {
        let (site, mut backend) = restored();
        site.owner.finalize(&session(), &mut backend, |_| {}).unwrap();
        let archive = closed_copy(&site.owner.journal, session().id);
        if missing {
            fs::remove_file(archive).unwrap();
        } else {
            fs::write(archive, b"damaged").unwrap();
        }
        let restart = Backend::default();
        boot_parked(&site, &restart, Decision::Blocked);
        assert_eq!(restart.0.lock().unwrap().reads, 0);
        let mut next = session();
        next.id = Uuid::from_u128(43);
        assert!(site.owner.register(next, proxy(), &inventory(vendor())).is_err());
    }
}

#[test]
fn trusted_head_prevents_replay_of_all_working_files() {
    let site = Site::saved();
    let paths = [
        site.journal(),
        site.checkpoint(),
        site.owner.checkpoint.join("startup.lock"),
        site.owner.checkpoint.join("sessions.v1"),
    ];
    let saved = paths.each_ref().map(|p| fs::read(p).unwrap());
    let mut backend = Backend::default();
    boot_parked(&site, &backend, Decision::Restored);
    site.owner.finalize(&session(), &mut backend, |_| {}).unwrap();
    for (path, old) in paths.iter().zip(saved) {
        fs::write(path, old).unwrap();
    }
    let restart = Backend::default();
    boot_parked(&site, &restart, Decision::Blocked);
    assert_eq!(restart.0.lock().unwrap().reads, 0);
}

#[test]
fn absent_or_damaged_trust_is_not_an_empty_install() {
    for case in 0..5 {
        let site = Site::new();
        let head = site.owner.trusted.join("head.v1");
        let index = site.owner.checkpoint.join("sessions.v1");
        match case {
            0 => fs::remove_file(&head).unwrap(),
            1 => fs::write(&head, [0; 32]).unwrap(),
            2 => fs::write(&head, [0; 31]).unwrap(),
            3 => fs::remove_file(&index).unwrap(),
            _ => fs::write(&index, b"partial").unwrap(),
        }
        let backend = Backend::default();
        boot_parked(&site, &backend, Decision::Blocked);
        assert_eq!(backend.0.lock().unwrap().reads, 0);
        assert!(Registry::provision(&site.owner).is_err());
        assert!(site.owner.register(session(), proxy(), &inventory(vendor())).is_err());
    }
}

#[test]
fn process_exit_at_each_close_boundary_never_rebinds() {
    const CHILD: &str = "NEKODROP_OFFLINE_CLOSE_CHILD";
    if let Ok(step) = std::env::var(CHILD) {
        let owner = Coordinator {
            journal: "journal".into(),
            checkpoint: "checkpoint".into(),
            trusted: "trusted".into(),
        };
        let mut backend = Backend::default();
        backend.0.lock().unwrap().native = true;
        owner.finalize(&session(), &mut backend, |point| {
            if format!("{point:?}") == step {
                std::process::exit(76);
            }
        }).unwrap();
        panic!("expected abrupt exit");
    }
    for point in [
        Boundary::Sealing, Boundary::FirstCopy, Boundary::BothCopies,
        Boundary::PinCleared, Boundary::Closed,
    ] {
        let (site, _) = restored();
        let status = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "recovery_journal::coordinator::tests::finalization::process_exit_at_each_close_boundary_never_rebinds"])
            .env(CHILD, format!("{point:?}"))
            .current_dir(site._root.path())
            .status().unwrap();
        assert_eq!(status.code(), Some(76), "{point:?}");
        if point != Boundary::Closed {
            let restart = Backend::default();
            restart.0.lock().unwrap().native = true;
            boot_parked(&site, &restart, Decision::Restored);
            assert_eq!(restart.0.lock().unwrap().calls, 0);
        }
        check_clear(&site);
    }
}
