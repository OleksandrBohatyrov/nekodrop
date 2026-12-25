// SPDX-License-Identifier: GPL-2.0-only
use super::*;
use crate::recovery_journal as journal;
use journal::tests::{inventory, proxy, session, vendor};
use tempfile::tempdir;

fn bytes(bundle: &Bundle) -> Vec<u8> {
    serde_json::to_vec(bundle).unwrap()
}

fn changed_inf(from: &str, to: &str) -> Vec<u8> {
    let mut bundle = fixture();
    assert!(INF.contains(from));
    bundle.files[0].bytes = INF.replace(from, to).into_bytes();
    bytes(&bundle)
}

#[test]
fn complete_fixture_and_controller_metadata_agree() {
    let original = vendor();
    let data = image();
    assert_eq!(validate(&data, &original), Ok(()));
    assert_eq!(original.sha256, <[u8; 32]>::from(Sha256::digest(&data)));
    let mut state = inventory(original.clone());
    state.packages[0].0.trusted = false;
    assert!(state.exact_package(&original).is_err());
    // Windows' published oemNN.inf name and the file inside a package are distinct.
    let mut different = original;
    different.published_inf = "oem77.inf".into();
    assert!(inventory(vendor()).exact_package(&different).is_err());
}

#[test]
fn wrong_platform_or_dependencies_are_not_inferred() {
    for (from, to) in [
        ("NTamd64", "NTarm64"),
        ("Class=Net", "Class=Display"),
        ("4d36e972", "4d36e973"),
        ("CatalogFile=fixture.cat", "CatalogFile=unrelated.cat"),
        ("@fixture.sys", "@other.sys"),
        ("DefaultDestDir=13", "DefaultDestDir=12"),
        ("ServiceType=1", "ServiceType=2"),
        (r"%13%\fixture.sys", r"%13%\other.sys"),
        ("[Native]", "[Missing]"),
        ("[Models.NTamd64]", "[Models.NTarm64]"),
        ("[Install.NTamd64.Services]", "[Other.Services]"),
    ] {
        assert_eq!(validate(&changed_inf(from, to), &vendor()), Err(Fault::Inf), "{to}");
    }
}

#[test]
fn only_full_lenovo_id_in_the_models_section_matches() {
    for wrong in [
        HARDWARE.replace("485217AA", "885217AA"),
        HARDWARE.replace("REV_00", "REV_01"),
        HARDWARE.replace("DEV_8852", "DEV_A85A"),
        HARDWARE.replace("DEV_8852", "DEV_B852"),
        HARDWARE.replace("DEV_8852", "DEV_C852"),
        HARDWARE.replace("DEV_8852", "DEV_8922"),
        r"PCI\VEN_10EC&DEV_8852".into(),
        format!("{HARDWARE}0"),
        format!(r"{HARDWARE}\SIM1"),
        format!(r"PCI\VEN_10EC&DEV_B852,{HARDWARE}"),
        format!("unsupported\n;{HARDWARE}"),
    ] {
        assert_eq!(validate(&changed_inf(HARDWARE, &wrong), &vendor()), Err(Fault::Identity));
    }
}

#[test]
fn inf_and_expected_driver_identity_must_both_match() {
    for (from, to) in [
        ("6001.0.10.340", "6001.0.10.341"),
        ("Provider=Realtek", "Provider=Other"),
        ("rtwlane6", "WUDFRd"),
        ("0x00000002", "0x00000000"),
    ] {
        assert_eq!(validate(&changed_inf(from, to), &vendor()), Err(Fault::Identity));
    }
    for field in 0..3 {
        let mut wrong = vendor();
        match field {
            0 => wrong.version.push('0'),
            1 => wrong.provider.push('X'),
            _ => wrong.service.push('0'),
        }
        assert_eq!(validate(&image(), &wrong), Err(Fault::Identity));
    }
}

#[test]
fn ambiguous_and_unsupported_inf_syntax_is_rejected() {
    for extra in [
        "[Version]\nClass=Net",
        "ServiceType=1",
        "Include=extra.inf",
        "Needs=Other",
        "[Unknown]",
        "ServiceBinary=other.sys",
        "\0",
    ] {
        let mut bundle = fixture();
        bundle.files[0].bytes.extend_from_slice(extra.as_bytes());
        assert_eq!(validate(&bytes(&bundle), &vendor()), Err(Fault::Inf), "{extra:?}");
    }
    assert!(check_inf(&[0xff, 0xfe, 0], &vendor()).is_err());
}

#[test]
fn traversal_duplicate_and_missing_members_fail_closed() {
    for name in [
        "../fixture.inf", r"..\fixture.inf", r"C:\fixture.inf", "fixture.inf:stream",
        "fixture.inf.", "fixture.sys", "FIXTURE.SYS", "fixture.cat", "other.inf",
    ] {
        let mut bundle = fixture();
        bundle.files[0].name = name.into();
        assert_eq!(validate(&bytes(&bundle), &vendor()), Err(Fault::Members));
    }
    for index in 0..3 {
        let mut bundle = fixture();
        bundle.files[index].bytes.clear();
        assert_eq!(validate(&bytes(&bundle), &vendor()), Err(Fault::Members));
        let mut value = serde_json::to_value(bundle).unwrap();
        value["files"].as_array_mut().unwrap().remove(index);
        assert_eq!(validate(&serde_json::to_vec(&value).unwrap(), &vendor()), Err(Fault::Format));
    }
}

#[test]
fn bounded_format_rejects_truncation_and_extensions() {
    let data = image();
    for length in [0, 1, data.len() / 2, data.len() - 1] {
        assert_eq!(validate(&data[..length], &vendor()), Err(Fault::Format));
    }
    assert_eq!(validate(&vec![0; MAX_IMAGE + 1], &vendor()), Err(Fault::Format));
    let mut bundle = fixture();
    bundle.files[2].bytes = vec![1; MAX_MEMBER + 1];
    assert_eq!(validate(&bytes(&bundle), &vendor()), Err(Fault::Members));
    let mut value = serde_json::to_value(fixture()).unwrap();
    value["format"] = "v2".into();
    assert_eq!(validate(&serde_json::to_vec(&value).unwrap(), &vendor()), Err(Fault::Format));
    value["format"] = FORMAT.into();
    value["files"][0]["url"] = "unavailable".into();
    assert_eq!(validate(&serde_json::to_vec(&value).unwrap(), &vendor()), Err(Fault::Format));
}

#[test]
fn stale_catalog_detects_each_changed_file() {
    for index in 0..3 {
        let mut bundle = fixture();
        // INF comment changes do not affect the model but must affect membership.
        bundle.files[index].bytes[3] ^= 1;
        assert_eq!(validate(&bytes(&bundle), &vendor()), Err(Fault::Catalog));
    }
}

fn repacked() -> Vec<u8> {
    let mut bundle = fixture();
    bundle.files[2].bytes.push(1);
    let revised = catalog(&bundle.files[0].bytes, &bundle.files[2].bytes);
    bundle.files[1].bytes = revised;
    bytes(&bundle)
}

#[test]
fn self_consistent_replacement_is_not_a_trust_source() {
    let different = repacked();
    assert_eq!(validate(&different, &vendor()), Err(Fault::Trust));
    let mut replacement = vendor();
    replacement.sha256 = Sha256::digest(&different).into();
    let mut state = inventory(replacement.clone());
    state.packages[0] = (state.devices[0].1.clone(), different);
    let dir = tempdir().unwrap();
    assert!(journal::capture(dir.path(), session(), proxy(), &state).is_err());
    assert!(!dir.path().join(journal::JOURNAL_NAME).exists());
}

struct LocalOnly {
    reads: usize,
    replace_at: usize,
    native: bool,
}

impl journal::RecoveryBackend for LocalOnly {
    fn observe(&mut self) -> journal::Result<journal::Inventory> {
        self.reads += 1;
        let mut state = inventory(if self.native { vendor() } else { proxy() });
        if self.reads == self.replace_at {
            state.packages[0].1 = repacked();
        }
        Ok(state)
    }

    fn restore_once(&mut self, _: &journal::Snapshot, _: &[u8]) -> journal::Receipt {
        panic!("invalid package reached restore")
    }
}

#[test]
fn replacement_before_or_after_intent_never_dispatches() {
    for replace_at in [1, 2] {
        let dir = tempdir().unwrap();
        journal::capture(dir.path(), session(), proxy(), &inventory(vendor())).unwrap();
        let mut backend = LocalOnly { reads: 0, replace_at, native: false };
        assert!(matches!(
            journal::resume(dir.path(), &session(), &mut backend),
            Err(journal::Error::Blocked)
        ));
        assert_eq!(backend.reads, replace_at);
        let mut file = journal::open(dir.path(), false).unwrap();
        let phase = journal::read(&mut file).unwrap().phase;
        assert_eq!(phase == journal::Phase::Saved, replace_at == 1);
    }
}

#[test]
fn verified_session_does_not_skip_package_recheck() {
    let dir = tempdir().unwrap();
    journal::capture(dir.path(), session(), proxy(), &inventory(vendor())).unwrap();
    let mut backend = LocalOnly { reads: 0, replace_at: 2, native: true };
    assert_eq!(journal::resume(dir.path(), &session(), &mut backend).unwrap(), journal::Outcome::Verified);
    assert!(matches!(
        journal::resume(dir.path(), &session(), &mut backend),
        Err(journal::Error::Blocked)
    ));
}

#[test]
fn changed_container_cannot_replace_the_saved_image() {
    let mut bundle = fixture();
    bundle.files.swap(0, 2);
    let reordered = bytes(&bundle);
    assert_eq!(validate(&reordered, &vendor()), Ok(()));
    let mut state = inventory(vendor());
    state.packages[0].1 = reordered;
    assert!(state.exact_package(&vendor()).is_err());
}
