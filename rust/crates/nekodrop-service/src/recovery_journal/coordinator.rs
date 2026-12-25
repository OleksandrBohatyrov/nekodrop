// SPDX-License-Identifier: GPL-2.0-only
//! Offline startup only. The two trusted, pre-existing directories are independent
//! inputs. Discovery must never create a missing session or heal a disagreement.
use super::*;
use std::path::PathBuf;
use std::sync::Mutex;
mod lifecycle;
use lifecycle::Registry;

#[derive(Debug, PartialEq, Eq)]
pub(crate) enum Decision {
    Clear,
    Restored,
    AwaitReboot,
    Quarantined,
    Blocked,
}

type Check = Box<dyn FnOnce() -> Decision + Send>;

/// One startup decision per Supervisor. A second boot cannot reset a stopped gate.
pub(crate) struct Startup(Mutex<Option<Check>>);

impl Startup {
    pub(crate) fn take(&self) -> Option<Check> {
        self.0.lock().ok()?.take()
    }
}

#[derive(Clone)]
struct Coordinator {
    journal: PathBuf,
    checkpoint: PathBuf,
    trusted: PathBuf,
}

impl Coordinator {
    // Separate from the journal handle so discovery cannot observe a half-created pair.
    fn lock(&self) -> Result<File> {
        if self.journal == self.checkpoint || self.trusted == self.journal
            || self.trusted == self.checkpoint
        {
            return Err(Error::Blocked);
        }
        for dir in [&self.journal, &self.checkpoint, &self.trusted] {
            crate::storage::check(dir)?;
            if !dir.is_dir() {
                return Err(Error::Blocked);
            }
        }
        let path = self.checkpoint.join("startup.lock");
        crate::storage::check(&path)?;
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(false)
            .share_mode(0)
            .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT)
            .open(path)?;
        Ok(file)
    }

    // The persistent lock also pins the last committed record (including session ID).
    // Loss or rollback of both journal copies must not look like a fresh startup.
    fn pin(owner: &mut File, record: &Record) -> Result<()> {
        owner.rewind()?;
        owner.write_all(&encode(record)?[DATA..])?;
        owner.sync_all()?;
        Ok(())
    }

    fn validate_pin(owner: &mut File, record: &Record) -> Result<()> {
        if owner.metadata()?.len() != 32 {
            return Err(Error::Blocked);
        }
        let mut digest = [0; 32];
        owner.rewind()?;
        owner.read_exact(&mut digest)?;
        if digest.as_slice() != &encode(record)?[DATA..] {
            return Err(Error::Blocked);
        }
        Ok(())
    }

    fn register(&self, session: Session, proxy: Package, native: &Inventory) -> Result<()> {
        let mut owner = self.lock()?;
        let mut registry = Registry::load(self)?;
        registry.allow_new(session.id)?;
        if owner.metadata()?.len() != 0 || self.present()? != (false, false) {
            return Err(Error::Blocked);
        }
        capture(&self.checkpoint, session.clone(), proxy.clone(), native)?;
        capture(&self.journal, session, proxy, native)?;
        let saved = read(&mut open(&self.checkpoint, false)?)?;
        if saved != read(&mut open(&self.journal, false)?)? {
            return Err(Error::Blocked);
        }
        Self::pin(&mut owner, &saved)?;
        registry.track(&saved)
    }

    fn present(&self) -> Result<(bool, bool)> {
        let exists = |dir: &Path| -> Result<bool> {
            let path = dir.join(JOURNAL_NAME);
            crate::storage::check(&path)?;
            Ok(path.try_exists()?)
        };
        Ok((exists(&self.checkpoint)?, exists(&self.journal)?))
    }

    fn coordinate(&self, backend: &mut impl RecoveryBackend) -> Result<Decision> {
        let mut owner = self.lock()?;
        let mut registry = Registry::load(self)?;
        if registry.sealing() {
            self.finish(&mut owner, &mut registry, backend)?;
            return Ok(Decision::Restored);
        }
        match self.present()? {
            (false, false) if registry.idle() && owner.metadata()?.len() == 0 => {
                return Ok(Decision::Clear);
            }
            (true, true) => {}
            _ => return Err(Error::Blocked),
        }
        let mut checkpoint = open(&self.checkpoint, false)?;
        let mut journal = open(&self.journal, false)?;
        // One dispatch at most. Applied permits only one immediate verification pass.
        for pass in 0..2 {
            let mut witness = read(&mut checkpoint)?;
            let record = read(&mut journal)?;
            registry.require_active(&record)?;
            Self::validate_pin(&mut owner, &witness)?;
            if witness != record || (pass == 1 && record.phase != Phase::Checking) {
                return Err(Error::Blocked);
            }
            let outcome = reconcile(record, backend, |r, next| {
                // A crash between the two syncs leaves a detectable disagreement.
                advance(&mut checkpoint, &mut witness, next)?;
                advance(&mut journal, r, next)?;
                Self::pin(&mut owner, r)?;
                registry.track(r)
            })?;
            match outcome {
                Outcome::Verified => return Ok(Decision::Restored),
                Outcome::AwaitReboot => return Ok(Decision::AwaitReboot),
                Outcome::Quarantined => return Ok(Decision::Quarantined),
                Outcome::CheckAgain => continue,
            }
        }
        Err(Error::Blocked)
    }

    fn startup(self, mut backend: impl RecoveryBackend + Send + 'static) -> Startup {
        Startup(Mutex::new(Some(Box::new(move || {
            self.coordinate(&mut backend).unwrap_or(Decision::Blocked)
        }))))
    }
}

#[cfg(test)]
mod tests;
