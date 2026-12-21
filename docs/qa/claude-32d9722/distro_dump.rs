// Temporary test appended to crates/centurion-helpers/src/distro.rs for the os-release
// Qt/Rust comparison (not committed there). Run:
//   CORPUS=corpus.bin OUT=rust.out cargo test --locked -p centurion-helpers --lib claude_tmp_diff -- --ignored
#[cfg(test)]
mod claude_tmp_diff {
    #[test]
    #[ignore]
    fn dump() {
        let data = std::fs::read(std::env::var("CORPUS").unwrap()).unwrap();
        let hex = |s: &str| s.bytes().map(|b| format!("{b:02x}")).collect::<String>();
        let mut out = String::new();
        for p in data.split(|&b| b == 0) {
            let t = String::from_utf8(p.to_vec()).unwrap();
            out += &format!("{}|{}|{}|{}\n", super::family(&t), hex(&super::os_release_field(&t, "PRETTY_NAME")),
                hex(&super::os_release_field(&t, "ID")), hex(&super::os_release_field(&t, "ID_LIKE")));
        }
        std::fs::write(std::env::var("OUT").unwrap(), out).unwrap();
    }
}
