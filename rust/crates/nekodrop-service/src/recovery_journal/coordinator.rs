// SPDX-License-Identifier: GPL-2.0-only
//! Offline startup only. The two trusted, pre-existing directories are independent
//! inputs. Discovery must never create a missing session or heal a disagreement.
use super::*;
use std::path::PathBuf;
use std::sync::Mutex;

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

struct Coordinator {
    journal: PathBuf,
    checkpoint: PathBuf,
}

impl Coordinator {
    // Separate from the journal handle so discovery cannot observe a half-created pair.
    fn lock(&self) -> Result<File> {
        for dir in [&self.journal, &self.checkpoint] {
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

    fn register(&self, session: Session, proxy: Package, native: &Inventory) -> Result<()> {
        let _owner = self.lock()?;
        if self.present()? != (false, false) {
            return Err(Error::Blocked);
        }
        capture(&self.checkpoint, session.clone(), proxy.clone(), native)?;
        capture(&self.journal, session, proxy, native)
    }

    fn present(&self) -> Result<(bool, bool)> {
        let exists = |dir: &Path| -> Result<bool> {
            let path = dir.join("rtl8852ae-recovery.v1");
            crate::storage::check(&path)?;
            Ok(path.try_exists()?)
        };
        Ok((exists(&self.checkpoint)?, exists(&self.journal)?))
    }

    fn coordinate(&self, backend: &mut impl RecoveryBackend) -> Result<Decision> {
        let _owner = self.lock()?;
        match self.present()? {
            (false, false) => return Ok(Decision::Clear),
            (true, true) => {}
            _ => return Err(Error::Blocked),
        }
        let mut checkpoint = open(&self.checkpoint, false)?;
        let mut journal = open(&self.journal, false)?;
        // One dispatch at most. Applied permits only one immediate verification pass.
        for pass in 0..2 {
            let mut witness = read(&mut checkpoint)?;
            let record = read(&mut journal)?;
            if witness != record || (pass == 1 && record.phase != Phase::Checking) {
                return Err(Error::Blocked);
            }
            let outcome = reconcile(record, backend, |r, next| {
                // A crash between the two syncs leaves a detectable disagreement.
                advance(&mut checkpoint, &mut witness, next)?;
                advance(&mut journal, r, next)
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
