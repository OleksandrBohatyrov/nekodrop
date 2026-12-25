// SPDX-License-Identifier: GPL-2.0-only
//! Offline recovery protocol. No Windows backend, automatic startup or catalog entry.
//! Caller supplies a trusted local directory and an independently remembered session.
//! One fixed-size journal per session. Never repair, reset or delete on a read error.

use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::os::windows::fs::OpenOptionsExt;
use std::path::Path;
use uuid::Uuid;
use windows_sys::Win32::Storage::FileSystem::FILE_FLAG_OPEN_REPARSE_POINT;

const HARDWARE: &str = r"PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA&REV_00";
const JOURNAL_NAME: &str = "rtl8852ae-recovery.v1";
const SLOT: usize = 2048;
const SIZE: usize = SLOT * 4;
const DATA: usize = SLOT - 32;

// An erased sector must not make an already issued operation appear unissued.
fn unused(sequence: u8) -> [u8; SLOT] {
    let mut slot = [0xa5; SLOT];
    slot[0] = sequence;
    slot
}

#[derive(Clone, Debug, Eq, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Session {
    id: Uuid,
    instance: String,
    hardware: String,
}

#[derive(Clone, Debug, Eq, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Package {
    published_inf: String,
    provider: String,
    service: String,
    version: String,
    sha256: [u8; 32],
}

// The inventory, not the journal, must supply fresh trust and compatibility evidence.
#[derive(Clone)]
struct Candidate {
    package: Package,
    trusted: bool,
    hardware: String,
}

#[derive(Clone, Debug, Eq, PartialEq, Serialize, Deserialize)]
struct Snapshot {
    session: Session,
    native: Package,
    proxy: Package,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
enum Phase {
    Saved,
    Intent(Uuid), // issuing boot; until a receipt is durable, the outcome is unknown
    Checking,
    Verified,
}

#[derive(Serialize, Deserialize, Eq, PartialEq)]
#[serde(deny_unknown_fields)]
struct Record {
    schema: u8,
    sequence: u8,
    previous: [u8; 32],
    snapshot: Snapshot,
    phase: Phase,
}

#[derive(Debug, thiserror::Error)]
enum Error {
    #[error("recovery journal I/O: {0}")]
    Io(#[from] io::Error),
    #[error("damaged or incompatible recovery journal")]
    Corrupt,
    #[error("missing, conflicting or untrusted recovery evidence")]
    Blocked,
}

type Result<T> = std::result::Result<T, Error>;

struct Inventory {
    boot: Uuid,
    // All candidates in the binding scope, including other instances of the same ID.
    devices: Vec<(String, Candidate)>,
    // Opaque local package images, never stored in the recovery file.
    packages: Vec<(Candidate, Vec<u8>)>,
    idle_proven: bool,
    bind_pending: bool,
    wlan_ok: bool,
    bluetooth_ok: bool,
}

impl Inventory {
    fn current(&self, session: &Session) -> Result<&Package> {
        let [(instance, device)] = self.devices.as_slice() else {
            return Err(Error::Blocked);
        };
        if instance != &session.instance || device.hardware != session.hardware || !device.trusted
            || self.boot.is_nil() || !self.idle_proven || self.bind_pending
        {
            return Err(Error::Blocked);
        }
        Ok(&device.package)
    }

    fn exact_package(&self, expected: &Package) -> Result<&[u8]> {
        let mut matches = self.packages.iter().filter(|(p, _)| {
            p.package.published_inf.eq_ignore_ascii_case(&expected.published_inf)
        });
        let (Some((candidate, bytes)), None) = (matches.next(), matches.next()) else {
            return Err(Error::Blocked);
        };
        // The OEM fixture format must never authorize a Windows driver.
        #[cfg(test)]
        oem::validate(bytes, expected).map_err(|_| Error::Blocked)?;
        let digest: [u8; 32] = Sha256::digest(bytes).into();
        if !candidate.trusted || candidate.hardware != HARDWARE || &candidate.package != expected
            || bytes.is_empty() || digest != expected.sha256
        {
            return Err(Error::Blocked);
        }
        Ok(bytes)
    }
}

enum Receipt {
    Applied,
    RebootRequired,
    Unknown,
}

trait RecoveryBackend {
    fn observe(&mut self) -> Result<Inventory>;
    fn restore_once(&mut self, snapshot: &Snapshot, verified_image: &[u8]) -> Receipt;
}

#[derive(Debug, Eq, PartialEq)]
enum Outcome {
    CheckAgain,
    AwaitReboot,
    Quarantined,
    Verified,
}

impl Snapshot {
    fn validate(&self) -> Result<()> {
        let valid_inf = |s: &str| {
            s.strip_prefix("oem").and_then(|v| v.strip_suffix(".inf"))
                .is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()))
        };
        let suffix = self.session.instance.strip_prefix(HARDWARE)
            .and_then(|s| s.strip_prefix('\\')).ok_or(Error::Blocked)?;
        if self.session.id.is_nil() || self.session.hardware != HARDWARE
            || suffix.is_empty() || suffix.len() > 128
            || !suffix.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'&')
            || self.native.provider != "Realtek" || self.native.service != "rtwlane6"
            || self.native.version != "6001.0.10.340"
            || self.proxy.service != "WUDFRd" || self.proxy.provider != "winairdrop project"
            || self.proxy.version.is_empty()
            || self.native.published_inf == self.proxy.published_inf
            || self.native.sha256 == self.proxy.sha256
            || [&self.native, &self.proxy].iter().any(|p| {
                !valid_inf(&p.published_inf) || p.sha256 == [0; 32]
            })
        {
            return Err(Error::Blocked);
        }
        Ok(())
    }
}

fn open(dir: &Path, create: bool) -> Result<File> {
    crate::storage::check(dir)?;
    let path = dir.join(JOURNAL_NAME);
    crate::storage::check(&path)?;
    // Exclusive across processes. Never follow a final-component reparse point.
    let f = OpenOptions::new().read(true).write(true).create_new(create)
        .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT).share_mode(0).open(path)?;
    if !f.metadata()?.is_file() {
        return Err(Error::Blocked);
    }
    Ok(f)
}

fn encode(record: &Record) -> Result<[u8; SLOT]> {
    let json = serde_json::to_vec(record).map_err(|_| Error::Corrupt)?;
    if json.len() > DATA {
        return Err(Error::Corrupt);
    }
    let mut slot = [0; SLOT];
    slot[..json.len()].copy_from_slice(&json);
    let digest = Sha256::digest(&slot[..DATA]);
    slot[DATA..].copy_from_slice(&digest);
    Ok(slot)
}

fn allowed(from: Phase, to: Phase) -> bool {
    match (from, to) {
        (Phase::Saved, Phase::Intent(boot)) => !boot.is_nil(),
        (Phase::Saved, Phase::Verified)
        | (Phase::Intent(_), Phase::Checking | Phase::Verified)
        | (Phase::Checking, Phase::Verified) => true,
        _ => false,
    }
}

fn read(file: &mut File) -> Result<Record> {
    if file.metadata()?.len() != SIZE as u64 {
        return Err(Error::Corrupt);
    }
    file.rewind()?;
    let mut last: Option<Record> = None;
    let mut previous = [0; 32];
    let mut empty = false;
    for sequence in 0..4 {
        let mut slot = [0; SLOT];
        file.read_exact(&mut slot)?;
        if slot == unused(sequence) {
            empty = true;
            continue;
        }
        let end = slot[..DATA].iter().position(|&b| b == 0).unwrap_or(DATA);
        let rec: Record = serde_json::from_slice(&slot[..end]).map_err(|_| Error::Corrupt)?;
        if empty || rec.schema != 1 || rec.sequence != sequence || rec.previous != previous
            || encode(&rec)? != slot
        {
            return Err(Error::Corrupt);
        }
        match &last {
            None if rec.phase == Phase::Saved => rec.snapshot.validate()?,
            Some(old) if old.snapshot == rec.snapshot && allowed(old.phase, rec.phase) => {}
            _ => return Err(Error::Corrupt),
        }
        previous.copy_from_slice(&slot[DATA..]);
        last = Some(rec);
    }
    last.ok_or(Error::Corrupt)
}

fn advance(file: &mut File, record: &mut Record, phase: Phase) -> Result<()> {
    if !allowed(record.phase, phase) || record.sequence >= 3 {
        return Err(Error::Corrupt);
    }
    let prior = encode(record)?;
    record.previous.copy_from_slice(&prior[DATA..]);
    record.phase = phase;
    record.sequence += 1;
    file.seek(SeekFrom::Start(record.sequence as u64 * SLOT as u64))?;
    file.write_all(&encode(record)?)?;
    file.sync_all()?;
    Ok(())
}

fn capture(dir: &Path, session: Session, proxy: Package, inventory: &Inventory) -> Result<()> {
    let native = inventory.current(&session)?.clone();
    let snapshot = Snapshot { session, native, proxy };
    snapshot.validate()?;
    inventory.exact_package(&snapshot.native)?;
    let record = Record { schema: 1, sequence: 0, previous: [0; 32], snapshot, phase: Phase::Saved };
    let slot = encode(&record)?;
    let mut file = open(dir, true)?;
    let mut initial = [0; SIZE];
    initial[..SLOT].copy_from_slice(&slot);
    for (index, chunk) in initial.chunks_exact_mut(SLOT).enumerate().skip(1) {
        chunk.copy_from_slice(&unused(index as u8));
    }
    file.write_all(&initial)?;
    file.sync_all()?;
    Ok(())
}

fn resume(dir: &Path, expected: &Session, backend: &mut impl RecoveryBackend) -> Result<Outcome> {
    let mut file = open(dir, false)?;
    let record = read(&mut file)?;
    if record.snapshot.session != *expected {
        return Err(Error::Blocked);
    }
    reconcile(record, backend, |r, phase| advance(&mut file, r, phase))
}

fn reconcile(
    mut record: Record,
    backend: &mut impl RecoveryBackend,
    mut commit: impl FnMut(&mut Record, Phase) -> Result<()>,
) -> Result<Outcome> {
    let expected = record.snapshot.session.clone();
    let inventory = backend.observe()?;
    let current = inventory.current(&expected)?;
    if let Phase::Intent(boot) = record.phase {
        if boot == inventory.boot {
            return Ok(Outcome::AwaitReboot);
        }
    }
    if current == &record.snapshot.native {
        inventory.exact_package(&record.snapshot.native)?;
        if !inventory.wlan_ok || !inventory.bluetooth_ok {
            return Ok(Outcome::Quarantined);
        }
        if record.phase != Phase::Verified {
            commit(&mut record, Phase::Verified)?;
        }
        return Ok(Outcome::Verified);
    }
    if record.phase != Phase::Saved || current != &record.snapshot.proxy {
        return Ok(Outcome::Quarantined);
    }
    inventory.exact_package(&record.snapshot.native)?;
    commit(&mut record, Phase::Intent(inventory.boot))?;
    // A changed target after the durable intent consumes the attempt too.
    let fresh = backend.observe()?;
    if fresh.boot != inventory.boot || fresh.current(&expected)? != &record.snapshot.proxy {
        return Err(Error::Blocked);
    }
    let image = fresh.exact_package(&record.snapshot.native)?;
    match backend.restore_once(&record.snapshot, image) {
        Receipt::Applied => {
            commit(&mut record, Phase::Checking)?;
            Ok(Outcome::CheckAgain)
        }
        Receipt::RebootRequired => Ok(Outcome::AwaitReboot),
        Receipt::Unknown => Ok(Outcome::Quarantined),
    }
}

#[cfg(test)]
mod tests;

#[cfg(test)]
pub(crate) mod coordinator;

#[cfg(test)]
mod oem;
