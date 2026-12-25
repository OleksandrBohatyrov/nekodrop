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
                for key in ["rtl8852ae", "rtl8922ae", "rtl8852be", "rtl8852ce"] {
                    assert!(manual_profile(id, key).is_none(), "{name} {key}");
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
            assert!(!matched, "accepted {label} plugin for AE");
            let alias = RadioPluginManifest::parse(&json.replace("8852", "A85A")).unwrap();
            let alias_profiles = profiles_from_radio_plugin(&alias);
            assert!(match_profile(&alias_profiles, &id.replace("8852", "A85A")).is_none());
        }
    }

    #[test]
    fn constraints_survive_conversion_on_unreserved_id() {
        let manifest = RadioPluginManifest::parse(r#"{"api":1,"id":"com.example.radio",
          "name":"Fixture","version":"1.0","entry":{"exe":"fixture.exe"},
          "hardware":[{"vid":"1234","pid":"5678","subsys":"AABB1122","rev":"0A"}]}"#).unwrap();
        let profiles = profiles_from_radio_plugin(&manifest);
        for (suffix, ok) in [
            (r"&subsys_aabb1122&rev_0a\SIM", true),
            (r"&SUBSYS_AABB1122\SIM", false),
            (r"&SUBSYS_AABB1122&REV_0B\SIM", false),
            (r"&SUBSYS_AABB1123&REV_0A\SIM", false),
            (r"&SUBSYS_AABB1122&REV_0A&REV_0A\SIM", false),
            (r"&SUBSYS_AABB1122&REV_0A \SIM", false),
            (r"\SIM&SUBSYS_AABB1122&REV_0A", false),
        ] {
            let id = format!(r"PCI\VEN_1234&DEV_5678{suffix}");
            assert_eq!(match_profile(&profiles, &id).is_some(), ok, "{id}");
            assert_eq!(classify_instance_id_with_plugins(&id, &profiles).is_some(), ok);
        }
    }
}
