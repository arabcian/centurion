/// The GUI's Optimize page as one text: optimizetab.cpp, then every optimizetab_*.cpp by name.
fn optimizetab_source() -> String {
    let dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../gui/src");
    let mut parts: Vec<_> = std::fs::read_dir(&dir).unwrap().map(|e| e.unwrap().path())
        .filter(|p| p.extension().is_some_and(|x| x == "cpp") && p.file_name().unwrap().to_string_lossy().starts_with("optimizetab_"))
        .collect();
    parts.sort();
    parts.insert(0, dir.join("optimizetab.cpp"));
    parts.iter().map(|p| std::fs::read_to_string(p).unwrap()).collect::<Vec<_>>().join("\n")
}
