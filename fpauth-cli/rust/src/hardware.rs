//! macOS built-in hardware MAC identity reader, integrated from ipatool-rs `host.rs` (MIT).

use std::process::Command;

use anyhow::{Context, Result, bail};
use plist::Value;

/// Read the six-byte IOMACAddress of a built-in network interface (default `en0`).
pub fn hardware_mac_for_interface(interface: &str) -> Result<[u8; 6]> {
    #[cfg(target_os = "macos")]
    {
        let output = Command::new("/usr/sbin/ioreg")
            .args(["-a", "-l", "-p", "IOService"])
            .output()
            .context("read IORegistry hardware identity via /usr/sbin/ioreg")?;
        if !output.status.success() {
            bail!("IORegistry hardware identity query failed");
        }
        ioreg_hardware_mac(&output.stdout, interface)
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = interface;
        bail!("automatic FairPlay hardware identity requires macOS")
    }
}

pub(crate) fn ioreg_hardware_mac(data: &[u8], interface: &str) -> Result<[u8; 6]> {
    let root: Value = plist::from_bytes(data).context("parse IORegistry plist")?;
    fn visit(node: &Value, parent: Option<&Value>, interface: &str) -> Option<[u8; 6]> {
        let dict = node.as_dictionary()?;
        if dict.get("BSD Name").and_then(Value::as_string) == Some(interface)
            && dict.get("IOBuiltin").and_then(Value::as_boolean) == Some(true)
            && let Some(mac) = parent
                .and_then(Value::as_dictionary)
                .and_then(|parent| parent.get("IOMACAddress"))
                .and_then(Value::as_data)
            && let Ok(mac) = <[u8; 6]>::try_from(mac)
        {
            return Some(mac);
        }
        dict.get("IORegistryEntryChildren")?
            .as_array()?
            .iter()
            .find_map(|child| visit(child, Some(node), interface))
    }
    visit(&root, None, interface).with_context(|| {
        format!("built-in interface {interface} has no six-byte parent IOMACAddress")
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_builtin_mac_from_parent_ioreg_node() {
        let mut child = plist::Dictionary::new();
        child.insert("BSD Name".into(), Value::String("en0".into()));
        child.insert("IOBuiltin".into(), Value::Boolean(true));
        let mut parent = plist::Dictionary::new();
        parent.insert("IOMACAddress".into(), Value::Data(vec![1, 2, 3, 4, 5, 6]));
        parent.insert(
            "IORegistryEntryChildren".into(),
            Value::Array(vec![Value::Dictionary(child)]),
        );
        let mut encoded = Vec::new();
        plist::to_writer_xml(&mut encoded, &Value::Dictionary(parent)).unwrap();
        assert_eq!(
            ioreg_hardware_mac(&encoded, "en0").unwrap(),
            [1, 2, 3, 4, 5, 6]
        );
        assert!(ioreg_hardware_mac(&encoded, "en9").is_err());
    }
}
