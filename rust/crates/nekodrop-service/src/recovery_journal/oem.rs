// SPDX-License-Identifier: GPL-2.0-only
//! Strict offline fixture format. Never accept these synthetic files as Windows
//! signature evidence. There is deliberately no filesystem or network resolver.
use super::{Package, HARDWARE};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};

const MAX_IMAGE: usize = 64 * 1024;
const MAX_MEMBER: usize = 8192;
const FORMAT: &str = "nekodrop-offline-oem-v1";
const CATALOG_PIN: &str = "8448ad1370e5aaf78c7553e42022655d4e3d1fd6e18c8e010ef5d68bb0df362e";
const INF: &str = r#"; OFFLINE FIXTURE ONLY - not an installable driver
[Version]
Signature="$Windows NT$"
Class=Net
ClassGuid={4d36e972-e325-11ce-bfc1-08002be10318}
Provider=Realtek
DriverVer=01/01/2020,6001.0.10.340
CatalogFile=fixture.cat

[Manufacturer]
Realtek=Models,NTamd64

[Models.NTamd64]
Fixture=Install,PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA&REV_00

[DestinationDirs]
DefaultDestDir=13

[Install.NTamd64]
CopyFiles=@fixture.sys

[Install.NTamd64.Services]
AddService=rtwlane6,0x00000002,Native

[Native]
ServiceType=1
StartType=3
ErrorControl=1
ServiceBinary=%13%\fixture.sys
"#;
const SYS: &[u8] = b"NEKODROP SYNTHETIC SYS / NO EXECUTABLE CODE";

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Member {
    name: String,
    bytes: Vec<u8>,
}

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Bundle {
    format: String,
    files: [Member; 3],
}

#[derive(Debug, PartialEq, Eq)]
pub(super) enum Fault {
    Format,
    Members,
    Inf,
    Identity,
    Catalog,
    Trust,
}

fn digest(bytes: &[u8]) -> String {
    hex::encode(Sha256::digest(bytes))
}

// The simulated CAT binds both names and byte streams. It is not a PKCS#7 file.
fn catalog(inf: &[u8], sys: &[u8]) -> Vec<u8> {
    format!("MOCK-CAT-1\nfixture.inf={}\nfixture.sys={}\n", digest(inf), digest(sys))
        .into_bytes()
}

fn fixture() -> Bundle {
    let member = |name: &str, bytes: &[u8]| Member {
        name: name.into(),
        bytes: bytes.to_vec(),
    };
    Bundle {
        format: FORMAT.into(),
        files: [
            member("fixture.inf", INF.as_bytes()),
            member("fixture.cat", &catalog(INF.as_bytes(), SYS)),
            member("fixture.sys", SYS),
        ],
    }
}

pub(super) fn image() -> Vec<u8> {
    serde_json::to_vec(&fixture()).unwrap()
}

fn check_inf(bytes: &[u8], expected: &Package) -> Result<(), Fault> {
    let text = std::str::from_utf8(bytes).map_err(|_| Fault::Inf)?;
    if bytes.iter().any(|&b| !matches!(b, b'\t' | b'\r' | b'\n' | b' '..=b'~')) {
        return Err(Fault::Inf);
    }
    // Literal subset only. No expansion of strings, includes, continuations,
    // implicit architecture fallback or matching by compatible IDs.
    let mut sections = BTreeSet::new();
    let mut entries = BTreeMap::new();
    let mut section = "";
    for raw in text.lines() {
        let line = raw.trim();
        if line.is_empty() || line.starts_with(';') {
            continue;
        }
        if let Some(name) = line.strip_prefix('[').and_then(|s| s.strip_suffix(']')) {
            if name.is_empty() || !sections.insert(name) {
                return Err(Fault::Inf);
            }
            section = name;
            continue;
        }
        let (key, value) = line.split_once('=').ok_or(Fault::Inf)?;
        if section.is_empty() || entries.insert((section, key.trim()), value.trim()).is_some() {
            return Err(Fault::Inf);
        }
    }

    // Validate the section graph before checking identity fields. A missing
    // section is a layout error even if it would also hide the service name.
    let layout = BTreeSet::from([
        "Version",
        "Manufacturer",
        "Models.NTamd64",
        "DestinationDirs",
        "Install.NTamd64",
        "Install.NTamd64.Services",
        "Native",
    ]);
    if sections != layout {
        return Err(Fault::Inf);
    }

    // Only the referenced model, install and service sections count. Every
    // directive must be consumed; extra dependencies are unsupported.
    let required = [
        ("Version", "Signature", r#""$Windows NT$""#),
        ("Version", "Class", "Net"),
        ("Version", "ClassGuid", "{4d36e972-e325-11ce-bfc1-08002be10318}"),
        ("Version", "CatalogFile", "fixture.cat"),
        ("Manufacturer", "Realtek", "Models,NTamd64"),
        ("DestinationDirs", "DefaultDestDir", "13"),
        ("Install.NTamd64", "CopyFiles", "@fixture.sys"),
        ("Native", "ServiceType", "1"),
        ("Native", "StartType", "3"),
        ("Native", "ErrorControl", "1"),
        ("Native", "ServiceBinary", r"%13%\fixture.sys"),
    ];
    for (name, key, value) in required {
        if entries.remove(&(name, key)) != Some(value) {
            return Err(Fault::Inf);
        }
    }
    let driver = format!("01/01/2020,{}", expected.version);
    let model = format!("Install,{HARDWARE}");
    let service = format!("{},0x00000002,Native", expected.service);
    if expected.provider != "Realtek" || expected.service != "rtwlane6"
        || expected.version != "6001.0.10.340"
        || entries.remove(&("Version", "Provider")) != Some(expected.provider.as_str())
        || entries.remove(&("Version", "DriverVer")) != Some(driver.as_str())
        || entries.remove(&("Models.NTamd64", "Fixture")) != Some(model.as_str())
        || entries.remove(&("Install.NTamd64.Services", "AddService")) != Some(service.as_str())
    {
        return Err(Fault::Identity);
    }
    if !entries.is_empty() {
        return Err(Fault::Inf);
    }
    Ok(())
}

pub(super) fn validate(image: &[u8], expected: &Package) -> Result<(), Fault> {
    if image.is_empty() || image.len() > MAX_IMAGE {
        return Err(Fault::Format);
    }
    let bundle: Bundle = serde_json::from_slice(image).map_err(|_| Fault::Format)?;
    if bundle.format != FORMAT {
        return Err(Fault::Format);
    }
    let mut members = BTreeMap::new();
    for file in &bundle.files {
        if !matches!(file.name.as_str(), "fixture.inf" | "fixture.cat" | "fixture.sys")
            || file.bytes.is_empty() || file.bytes.len() > MAX_MEMBER
            || members.insert(file.name.as_str(), file.bytes.as_slice()).is_some()
        {
            return Err(Fault::Members);
        }
    }
    let inf = members["fixture.inf"];
    let sys = members["fixture.sys"];
    let cat = members["fixture.cat"];
    check_inf(inf, expected)?;
    if cat != catalog(inf, sys).as_slice() {
        return Err(Fault::Catalog);
    }
    // Rebuilding a self-consistent simulated catalog is insufficient.
    if digest(cat) != CATALOG_PIN {
        return Err(Fault::Trust);
    }
    Ok(())
}

mod tests;
