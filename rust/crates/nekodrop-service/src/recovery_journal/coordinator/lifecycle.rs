// SPDX-License-Identifier: GPL-2.0-only
//! Test-only session registry. The head is a separately provisioned trust input.
//! Missing state is an error. A partial update never authorizes a fresh session.
use super::*;
use std::collections::HashSet;
use std::fs;

const MAX_SESSIONS: usize = 256;
const MAX_BYTES: u64 = 128 * 1024;

#[derive(Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Seal {
    id: Uuid,
    digest: [u8; 32],
}

impl Seal {
    fn from_record(record: &Record) -> Result<Self> {
        let mut digest = [0; 32];
        digest.copy_from_slice(&encode(record)?[DATA..]);
        Ok(Self { id: record.snapshot.session.id, digest })
    }
}

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct State {
    version: u8,
    active: Option<Seal>,
    sealing: bool,
    closed: Vec<Seal>,
}

pub(super) struct Registry {
    state: State,
    index: File,
    head: File,
}

fn state_file(path: PathBuf, create: bool) -> Result<File> {
    crate::storage::check(&path)?;
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .create_new(create)
        .share_mode(0)
        .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT)
        .open(path)?;
    if !file.metadata()?.is_file() {
        return Err(Error::Blocked);
    }
    Ok(file)
}

impl Registry {
    fn files(owner: &Coordinator, create: bool) -> Result<(File, File)> {
        let index = state_file(owner.checkpoint.join("sessions.v1"), create)?;
        let head = state_file(owner.trusted.join("head.v1"), create)?;
        Ok((index, head))
    }

    // Only the fixture owner can bootstrap a new, empty site. Never called by boot.
    pub(super) fn provision(owner: &Coordinator) -> Result<()> {
        for dir in [&owner.journal, &owner.checkpoint, &owner.trusted] {
            crate::storage::check(dir)?;
            if fs::read_dir(dir)?.next().is_some() {
                return Err(Error::Blocked);
            }
        }
        let _lock = owner.lock()?;
        let (index, head) = Self::files(owner, true)?;
        let state = State { version: 1, active: None, sealing: false, closed: Vec::new() };
        Self { state, index, head }.save()
    }

    pub(super) fn load(owner: &Coordinator) -> Result<Self> {
        let (mut index, mut head) = Self::files(owner, false)?;
        if index.metadata()?.len() > MAX_BYTES || head.metadata()?.len() != 32 {
            return Err(Error::Corrupt);
        }
        let mut bytes = Vec::new();
        index.read_to_end(&mut bytes)?;
        let mut digest = [0; 32];
        head.read_exact(&mut digest)?;
        let actual: [u8; 32] = Sha256::digest(&bytes).into();
        if actual != digest {
            return Err(Error::Corrupt);
        }
        let state: State = serde_json::from_slice(&bytes).map_err(|_| Error::Corrupt)?;
        if state.version != 1 || state.closed.len() > MAX_SESSIONS
            || (state.sealing && state.active.is_none())
            || (state.active.is_some() && state.closed.len() == MAX_SESSIONS)
        {
            return Err(Error::Corrupt);
        }
        let mut ids = HashSet::new();
        for seal in state.closed.iter().chain(state.active.iter()) {
            if seal.id.is_nil() || !ids.insert(seal.id) {
                return Err(Error::Corrupt);
            }
        }
        for seal in &state.closed {
            for root in [&owner.journal, &owner.checkpoint] {
                verified(&archive(root, seal.id), seal)?;
            }
        }
        Ok(Self { state, index, head })
    }

    fn save(&mut self) -> Result<()> {
        let bytes = serde_json::to_vec(&self.state).map_err(|_| Error::Corrupt)?;
        if bytes.len() as u64 > MAX_BYTES {
            return Err(Error::Blocked);
        }
        self.index.rewind()?;
        self.index.write_all(&bytes)?;
        self.index.set_len(bytes.len() as u64)?;
        self.index.sync_all()?;
        self.head.rewind()?;
        self.head.write_all(&Sha256::digest(&bytes))?;
        self.head.sync_all()?;
        Ok(())
    }

    pub(super) fn idle(&self) -> bool {
        self.state.active.is_none()
    }

    pub(super) fn sealing(&self) -> bool {
        self.state.sealing
    }

    pub(super) fn allow_new(&self, id: Uuid) -> Result<()> {
        if id.is_nil() || !self.idle() || self.state.closed.len() >= MAX_SESSIONS
            || self.state.closed.iter().any(|seal| seal.id == id)
        {
            return Err(Error::Blocked);
        }
        Ok(())
    }

    pub(super) fn track(&mut self, record: &Record) -> Result<()> {
        let next = Seal::from_record(record)?;
        match &self.state.active {
            None if record.phase == Phase::Saved => self.allow_new(next.id)?,
            Some(old) if !self.sealing() && old.id == next.id && old.digest == record.previous => {}
            _ => return Err(Error::Blocked),
        }
        self.state.active = Some(next);
        self.save()
    }

    pub(super) fn require_active(&self, record: &Record) -> Result<()> {
        if self.state.active.as_ref() != Some(&Seal::from_record(record)?) {
            return Err(Error::Blocked);
        }
        Ok(())
    }
}

fn archive(root: &Path, id: Uuid) -> PathBuf {
    root.join(format!("closed-{id}"))
}

fn verified(dir: &Path, seal: &Seal) -> Result<Record> {
    let record = read(&mut open(dir, false)?)?;
    if record.phase != Phase::Verified || &Seal::from_record(&record)? != seal {
        return Err(Error::Blocked);
    }
    Ok(record)
}

// Exactly one location must contain each copy, including after a process exit.
fn locate(root: &Path, seal: &Seal) -> Result<(Record, bool)> {
    let dest = archive(root, seal.id);
    crate::storage::check(&dest)?;
    let src = root.join(JOURNAL_NAME);
    let dst = dest.join(JOURNAL_NAME);
    crate::storage::check(&src)?;
    crate::storage::check(&dst)?;
    match (src.try_exists()?, dst.try_exists()?) {
        (true, false) => Ok((verified(root, seal)?, false)),
        (false, true) => Ok((verified(&dest, seal)?, true)),
        _ => Err(Error::Blocked),
    }
}

fn store_copy(root: &Path, seal: &Seal) -> Result<()> {
    let (_, archived) = locate(root, seal)?;
    if !archived {
        let dest = archive(root, seal.id);
        if !dest.try_exists()? {
            fs::create_dir(&dest)?;
        }
        crate::storage::check(&dest)?;
        let target = dest.join(JOURNAL_NAME);
        if target.try_exists()? {
            return Err(Error::Blocked);
        }
        fs::rename(root.join(JOURNAL_NAME), target)?;
        verified(&dest, seal)?;
    }
    Ok(())
}

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub(super) enum Boundary {
    Sealing,
    FirstCopy,
    BothCopies,
    PinCleared,
    Closed,
}

impl Coordinator {
    // Explicit owner action. Boot can complete an interrupted close but cannot start one.
    pub(super) fn finalize(
        &self,
        expected: &Session,
        backend: &mut impl RecoveryBackend,
        mut reached: impl FnMut(Boundary),
    ) -> Result<()> {
        let mut owner = self.lock()?;
        let mut registry = Registry::load(self)?;
        if registry.sealing() || self.present()? != (true, true) {
            return Err(Error::Blocked);
        }
        let record = read(&mut open(&self.journal, false)?)?;
        if record.snapshot.session != *expected || record.phase != Phase::Verified
            || record != read(&mut open(&self.checkpoint, false)?)?
        {
            return Err(Error::Blocked);
        }
        registry.require_active(&record)?;
        Self::validate_pin(&mut owner, &record)?;
        for root in [&self.journal, &self.checkpoint] {
            if archive(root, expected.id).try_exists()? {
                return Err(Error::Blocked);
            }
        }
        Self::confirm_native(&record, backend)?;
        registry.state.sealing = true;
        registry.save()?;
        reached(Boundary::Sealing);
        self.complete(&mut owner, &mut registry, backend, reached)
    }

    fn confirm_native(record: &Record, backend: &mut impl RecoveryBackend) -> Result<()> {
        let state = backend.observe()?;
        let snapshot = &record.snapshot;
        if state.current(&snapshot.session)? != &snapshot.native || !state.wlan_ok || !state.bluetooth_ok {
            return Err(Error::Blocked);
        }
        state.exact_package(&snapshot.native)?;
        Ok(())
    }

    pub(super) fn finish(
        &self,
        owner: &mut File,
        registry: &mut Registry,
        backend: &mut impl RecoveryBackend,
    ) -> Result<()> {
        self.complete(owner, registry, backend, |_| {})
    }

    fn complete(
        &self,
        owner: &mut File,
        registry: &mut Registry,
        backend: &mut impl RecoveryBackend,
        mut reached: impl FnMut(Boundary),
    ) -> Result<()> {
        let seal = registry.state.active.as_ref().ok_or(Error::Blocked)?;
        let (record, first) = locate(&self.journal, seal)?;
        let (other, second) = locate(&self.checkpoint, seal)?;
        if !registry.sealing() || record != other || (second && !first) {
            return Err(Error::Blocked);
        }
        if !first || !second || owner.metadata()?.len() != 0 {
            Self::validate_pin(owner, &record)?;
        }
        Self::confirm_native(&record, backend)?;
        store_copy(&self.journal, seal)?;
        reached(Boundary::FirstCopy);
        store_copy(&self.checkpoint, seal)?;
        reached(Boundary::BothCopies);
        verified(&archive(&self.journal, seal.id), seal)?;
        verified(&archive(&self.checkpoint, seal.id), seal)?;
        Self::confirm_native(&record, backend)?;
        owner.set_len(0)?;
        owner.sync_all()?;
        reached(Boundary::PinCleared);
        registry.state.closed.push(seal.clone());
        registry.state.active = None;
        registry.state.sealing = false;
        registry.save()?;
        reached(Boundary::Closed);
        Ok(())
    }
}
