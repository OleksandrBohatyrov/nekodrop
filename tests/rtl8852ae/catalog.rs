// SPDX-License-Identifier: GPL-2.0-only
// Included only in the CI test copy of card_catalog.rs.
#[cfg(test)]
mod ax_readiness {
    use super::*;

    #[test]
    fn catalog_matrix() {
        let cases = include_str!("devices.tsv");
        assert_eq!(cases.lines().count(), 11);
        for case in cases.lines() {
            let fields: Vec<_> = case.split('\t').collect();
            let [name, id, result] = fields[..] else { panic!("{case}") };
            let expected = (result != "deny").then_some(result);
            for found in [classify_instance_id(id), match_active(id)] {
                assert_eq!(found.as_ref().map(|p| p.device_id.as_str()), expected, "{name}");
            }
            if let Some(device) = expected {
                let key = match device {
                    "B852" => "rtl8852be",
                    "C852" => "rtl8852ce",
                    "8922" => "rtl8922ae",
                    _ => panic!("{case}"),
                };
                assert_eq!(manual_profile(id, key).unwrap().device_id, device);
            } else {
                for key in ["rtl8852ae", "rtl8922ae"] {
                    assert!(manual_profile(id, key).is_none(), "{name} {key}");
                }
                for key in ["rtl8852be", "rtl8852ce"] {
                    if manual_profile(id, key).is_some() {
                        println!("::warning::K5 Rust {name} accepted manual {key}. Hardware blocked.");
                    }
                }
            }
        }
    }

    #[test]
    fn plugin_constraints() {
        let id = r"PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA&REV_00\SIM1";
        for (label, extra) in [
            ("generic", ""),
            ("subsystem", r#","subsys":"885217AA""#),
            ("revision", r#","rev":"01""#),
        ] {
            let json = format!(r#"{{"api":1,"id":"com.example.radio","name":"Fixture",
                "version":"1.0","entry":{{"exe":"fixture.exe"}},
                "hardware":[{{"vid":"10EC","pid":"8852"{extra}}}]}}"#);
            let manifest = RadioPluginManifest::parse(&json).unwrap();
            assert_eq!(manifest.hardware[0].matches(
                RadioBus::Pci, "10EC", "8852", Some("485217AA"), Some("00")
            ), label == "generic");
            let profiles = profiles_from_radio_plugin(&manifest);
            // card.rs also calls match_profile directly after a manual lookup.
            let matched = match_profile(&profiles, id).is_some();
            assert_eq!(matched, classify_instance_id_with_plugins(id, &profiles).is_some());
            assert!(match_profile(&profiles, r"PCI\VEN_10EC&DEV_B852").is_none());
            if matched {
                println!("::warning::K5 Rust accepted {label} plugin profile. Hardware blocked.");
            }
        }
    }
}
