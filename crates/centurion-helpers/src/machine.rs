//! Supported-machine gate shared with the GUI (gui/src/sysinfo.cpp).
//!
//! DMI on these models: sys_vendor "LENOVO", product_name = machine type
//! ("83RU"), product_version / product_family = the marketing name
//! ("Legion Pro 7 16AFR10H", "LOQ 15IRH8", "IdeaPad Gaming 3 15ACH6").

use std::path::{Path, PathBuf};

/// Marketing-name prefixes accepted (case-insensitive, word-anchored).
pub const FAMILIES: &[&str] = &["Legion", "LOQ", "IdeaPad Gaming"];

/// China-market Legion / GeekPro names that may not carry "Legion" in DMI
/// (from LenovoLegionToolkit's allowed-model list): "Y9000P IAX10", "R9000K"…
pub const CN_MODELS: &[&str] = &["Y9000", "R9000", "Y7000", "R7000", "G5000"];

/// A word of the name starts with one of CN_MODELS ("Y9000P" yes, "XY9000" no).
fn names_cn_model(name: &str) -> bool {
    name.to_ascii_uppercase().split(|c: char| !c.is_ascii_alphanumeric())
        .any(|w| CN_MODELS.iter().any(|m| w.starts_with(m)))
}

static DMI_FAKE: std::sync::Mutex<Option<PathBuf>> = std::sync::Mutex::new(None);

/// Tests only, like legion_wmi::set_acpi_fake: this process runs on the laptop whose DMI fields are in `dir`. Before the
/// first question about the machine: some answers are kept for the life of the process. No helper ever sets it.
#[doc(hidden)]
pub fn set_dmi_fake(dir: &Path) { *DMI_FAKE.lock().unwrap_or_else(|e| e.into_inner()) = Some(dir.to_owned()); }

/// The DMI fields of this machine. The unit tests here have none: their result must not depend on the laptop that builds them.
fn dmi_dir() -> PathBuf {
    let real = if cfg!(test) { "/nonexistent-centurion-test" } else { "/sys/class/dmi/id" };
    DMI_FAKE.lock().unwrap_or_else(|e| e.into_inner()).clone().unwrap_or_else(|| real.into())
}

fn read(base: &Path, f: &str) -> String {
    std::fs::read_to_string(base.join(f)).map(|s| s.trim().to_owned()).unwrap_or_default()
}

/// "Legion Pro 7" matches "Legion", "Lenovo LOQ 15IAX9" matches "LOQ",
/// but "Legionnaire" / "BLOQ" do not.
fn names_family(name: &str) -> bool {
    let n = name.to_ascii_lowercase();
    FAMILIES.iter().any(|fam| {
        let f = fam.to_ascii_lowercase();
        n.match_indices(&f).any(|(i, _)| {
            let before = n[..i].chars().next_back().map_or(true, |c| !c.is_ascii_alphanumeric());
            let after = n[i + f.len()..].chars().next().map_or(true, |c| !c.is_ascii_alphanumeric());
            before && after
        })
    })
}

/// Match the extra models by PSREF machine type or full DMI marketing name.
const ADDITIONAL_MODELS: &str = include_str!("additional_lenovo_models.inc");

fn additional_models() -> impl Iterator<Item = (&'static str, &'static str)> + Clone {
    ADDITIONAL_MODELS.lines().filter_map(|line| {
        line.strip_prefix("MODEL(\"")?.strip_suffix("\")")?.split_once("\", \"")
    })
}

fn machine_code(machine_type: &str) -> &str {
    match machine_type.len() {
        4 | 10 if machine_type.bytes().all(|b| b.is_ascii_alphanumeric()) => &machine_type[..4],
        _ => "",
    }
}

fn additional_by_code(machine_type: &str) -> Option<&'static str> {
    let code = machine_code(machine_type);
    additional_models().find(|(mt, _)| code.eq_ignore_ascii_case(mt)).map(|(_, model)| model)
}

fn additional_by_name(names: &[String]) -> Option<&'static str> {
    let names: Vec<_> = names.iter().map(|name| {
        name.split_whitespace().collect::<Vec<_>>().join(" ").to_ascii_lowercase()
    }).collect();
    additional_models().find(|(_, model)| names.iter().any(|name| {
        name.strip_prefix("lenovo ").unwrap_or(name).eq_ignore_ascii_case(model)
    })).map(|(_, model)| model)
}

fn additional_model(machine_type: &str, names: &[String]) -> Option<&'static str> {
    // A matched machine type is stronger evidence than a marketing alias.
    additional_by_code(machine_type).or_else(|| additional_by_name(names))
}

/// The machine type and the marketing name describe different machines
/// (a ThinkBook type with a Legion name, a Legion type with a Yoga name...).
fn dmi_conflict(machine_type: &str, names: &[String]) -> bool {
    let code = machine_code(machine_type);
    let by_code = additional_by_code(machine_type);
    let by_name = additional_by_name(names);
    let gaming_name = names.iter().any(|n| names_family(n) || names_cn_model(n));
    let record = gaming_record(code);
    let gaming_type = record.is_some();
    // A family conflict must not select another family's keyboard polarity.
    if let Some((series, platform)) = record {
        for name in names {
            if gaming_platform_conflict(series, platform, name) { return true; }
            if names_cn_model(name) || (series == Series::IdeaPadGaming && name.eq_ignore_ascii_case("IdeaPad")) { continue; }
            let lower = name.to_ascii_lowercase();
            if lower.contains("thinkpad") || lower.contains("thinkbook") || lower.contains("yoga")
                || (lower.contains("ideapad") && !lower.contains("ideapad gaming"))
                || (lower.contains("ideapad gaming") && series != Series::IdeaPadGaming)
                || (lower.contains("loq") && series != Series::Loq)
                || (lower.contains("legion") && matches!(series, Series::Loq | Series::IdeaPadGaming))
            { return true; }
        }
    }
    if let Some(model) = by_code {
        let expected = series_of(model, "");
        for name in names {
            let observed = series_of(name, "");
            if name.to_ascii_lowercase().contains("thinkpad")
                || (observed != Series::Unknown && observed != expected)
            { return true; }
        }
    }
    let disagree=names.iter().filter_map(|n|additional_by_name(std::slice::from_ref(n)))
        .any(|n|Some(n)!=by_name);
    disagree || (by_code.is_some() && gaming_name) || (gaming_type && by_name.is_some())
        || matches!((by_code, by_name), (Some(a), Some(b)) if a != b)
}

/// Ok(model name) on a supported machine, Err(reason) otherwise.
pub fn check_at(dmi: &Path) -> Result<String, String> {
    let vendor = read(dmi, "sys_vendor");
    let names = [read(dmi, "product_version"), read(dmi, "product_family")];
    let machine_type = read(dmi, "product_name");
    let shown = names.iter().find(|s| !s.is_empty()).cloned().unwrap_or_else(|| machine_type.clone());
    if !vendor.eq_ignore_ascii_case("LENOVO") {
        let what = [vendor.as_str(), shown.as_str()].iter().filter(|s| !s.is_empty()).copied()
            .collect::<Vec<_>>().join(" ");
        let what = if what.is_empty() { "no DMI information".to_owned() } else { what };
        return Err(format!("unsupported machine ({what}): Centurion requires a supported Lenovo model"));
    }
    if names.iter().any(|n| names_family(n) || names_cn_model(n)) {
        Ok(shown)
    } else if let Some(model) = additional_model(&machine_type, &names) {
        Ok(model.to_owned())
    } else if let Some(label) = type_label(&machine_type, &names) {
        Ok(label)
    } else {
        Err(format!("unsupported Lenovo model ({shown}): see Centurion’s supported hardware list"))
    }
}

pub fn check() -> Result<String, String> {
    let dmi = &dmi_dir();
    let model = check_at(dmi)?;
    if !known_at(dmi) { return Err(format!("{model}: discovery only")); }
    Ok(model)
}

/// The additional models must expose the actual WMI interface before Legion methods are used.
pub fn requires_discovered_wmi() -> bool {
    static REQUIRED: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *REQUIRED.get_or_init(|| requires_discovered_wmi_at(&dmi_dir()))
}

fn requires_discovered_wmi_at(dmi: &Path) -> bool {
    let names = [read(dmi, "product_version"), read(dmi, "product_family")];
    !names.iter().any(|n| names_family(n) || names_cn_model(n))
        && (additional_model(&read(dmi, "product_name"), &names).is_some()
            || type_label(&read(dmi, "product_name"), &names).is_some())
}

/// BIOS identity: "SMCN19WW" → prefix "SMCN" (the board family), version 19.
/// Lenovo reuses a prefix across every BIOS release of one board, so firmware
/// quirks are keyed on it (the scheme LenovoLegionToolkit uses).
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Bios { pub prefix: String, pub version: Option<u32> }

pub fn parse_bios(raw: &str) -> Bios {
    let raw = raw.trim();
    let head: String = raw.chars().take(4).collect();
    if head.len() < 4 || !head.chars().all(|c| c.is_ascii_uppercase() || c.is_ascii_digit()) {
        return Bios::default();
    }
    let rest = &raw[4..];
    let version = rest.as_bytes().windows(2).position(|w| w[0].is_ascii_digit() && w[1].is_ascii_digit())
        .and_then(|i| rest[i..i + 2].parse().ok());
    Bios { prefix: head, version }
}

pub fn bios_at(dmi: &Path) -> Bios { parse_bios(&read(dmi, "bios_version")) }
pub fn bios() -> Bios { bios_at(&dmi_dir()) }

/// Known firmware bugs when switching platform profiles, as worked around by
/// LenovoLegionToolkit (PowerModeFeature):
///  - J2CN boards: Quiet → Performance directly misbehaves; go through Balanced.
///  - K1CN boards: leaving Custom directly misbehaves; step through another
///    mode first (Quiet via Performance, Balanced via Quiet, Performance via
///    Balanced, Extreme is simply written twice).
///
/// Returns the mode to write first (kernel names), or None.
pub fn profile_detour(bios: &Bios, from: &str, to: &str) -> Option<&'static str> {
    if bios.prefix.eq_ignore_ascii_case("J2CN") && from == "low-power" && to == "performance" {
        return Some("balanced");
    }
    if bios.prefix.eq_ignore_ascii_case("K1CN") && from == "custom" && to != "custom" {
        return match to {
            "low-power" => Some("performance"),
            "balanced" => Some("low-power"),
            "performance" => Some("balanced"),
            "max-power" => Some("max-power"),
            _ => None,
        };
    }
    None
}

// ── Model database (series / generation / firmware quirks) ──────────────────
//
// Which Legion a machine is decides which optional interfaces Centurion may offer.
// The tables below follow LenovoLegionToolkit's Compatibility.cs (machine-type
// map, model keywords, generation rule, BIOS quirk lists); the code is Centurion's own.

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Series { Legion5, LegionPro5, LegionSlim5, Legion7, LegionPro7, Legion9, LegionGo, LenovoSlim, ThinkBook, Yoga, IdeaPad, LegionLegacy, IdeaPadGaming, Loq, Unknown }

impl Series {
    pub fn name(self) -> &'static str {
        match self {
            Series::Legion5 => "Legion 5", Series::LegionPro5 => "Legion Pro 5", Series::LegionSlim5 => "Legion Slim 5",
            Series::Legion7 => "Legion 7", Series::LegionPro7 => "Legion Pro 7", Series::Legion9 => "Legion 9",
            Series::LegionGo => "Legion Go", Series::LenovoSlim => "Lenovo Slim", Series::LegionLegacy => "Legion",
            Series::ThinkBook => "ThinkBook", Series::Yoga => "Yoga", Series::IdeaPad => "IdeaPad",
            Series::IdeaPadGaming => "IdeaPad Gaming", Series::Loq => "LOQ", Series::Unknown => "unknown",
        }
    }
}

/// DMI product_name prefix (Lenovo machine type) → series.
// Platform suffixes from Lenovo Support (type lookup), LLT and LenovoLegionLinux.
// These identify a product, never an EC layout or a supported write method.
const MACHINE_TYPES: &[(&str, Series, &str)] = &[
    ("81FV", Series::LegionLegacy, "Y530-15ICH"),
    ("81SX", Series::LegionLegacy, "Y540-15IRH"),
    ("81SY", Series::LegionLegacy, "Y540-15IRH-PG0"),
    ("82TF", Series::LegionLegacy, "16IAH7"),
    ("82UG", Series::LegionLegacy, "16ARHA7"),
    ("82Y3", Series::LegionLegacy, "16IRH8"),
    ("82Y4", Series::LegionLegacy, "16APH8"),
    ("82K8", Series::LegionLegacy, "15ACH6"),
    ("82B1", Series::Legion5, "15ARH05H"),
    ("82B5", Series::Legion5, "15ARH05"),
    ("82AU", Series::Legion5, "15IMH05"),
    ("82AW", Series::Legion5, "15IMH05H"),
    ("81Y6", Series::Legion5, "15IMH05H"),
    ("82B3", Series::Legion5, "17IMH05"),
    ("82JH", Series::Legion5, "15ITH6H"),
    ("82JK", Series::Legion5, "15ITH6"),
    ("82JM", Series::Legion5, "17ITH6H"),
    ("82JN", Series::Legion5, "17ITH6"),
    ("82JU", Series::Legion5, "15ACH6H"),
    ("82JW", Series::Legion5, "15ACH6"),
    ("82JY", Series::Legion5, "17ACH6H"),
    ("82K0", Series::Legion5, "17ACH6"),
    ("82NW", Series::Legion5, "15ACH6A"),
    ("83F0", Series::Legion5, "15IAX10"),
    ("83F1", Series::Legion5, "15AKP10"),
    ("83M0", Series::Legion5, "15AHP10"),
    ("83NX", Series::Legion5, "16IAX10"),
    ("83N2", Series::Legion5, "15IAX10"),
    ("83LY", Series::Legion5, "15IRX10"),
    ("83DG", Series::Legion5, "16IRX9"),
    ("83EW", Series::Legion5, "16IRX9"),
    ("83EG", Series::Legion5, "15APH9"),
    ("83JJ", Series::Legion5, "15IRX9"),
    ("82RC", Series::Legion5, "15IAH7"),
    ("82RB", Series::Legion5, "15IAH7H"),
    ("82TB", Series::Legion5, "15IAH7H"),
    ("83EF", Series::Legion5, "15ARP8"),
    ("82RE", Series::Legion5, "15ARH7"),
    ("82RD", Series::Legion5, "15ARH7H"),
    ("83Q7", Series::Legion5, "15AHP11"),
    ("83Q6", Series::Legion5, "15AGP11"),
    ("83RW", Series::Legion5, "15IPH11"),
    ("83VK", Series::Legion5, "15IAX11"),
    ("83DH", Series::LegionSlim5, "16AHP9"),
    ("83EX", Series::LegionSlim5, "16ARP9"),
    ("82Y5", Series::LegionSlim5, "14APH8"),
    ("82Y9", Series::LegionSlim5, "16APH8"),
    ("82YA", Series::LegionSlim5, "16IRH8"),
    ("83D6", Series::LegionSlim5, "16IRH8"),
    ("82JF", Series::LegionPro5, "16ITH6"),
    ("82JD", Series::LegionPro5, "16ITH6H"),
    ("82JS", Series::LegionPro5, "16ACH6"),
    ("82RG", Series::LegionPro5, "16ARH7H"),
    ("82RF", Series::LegionPro5, "16IAH7H"),
    ("83LT", Series::LegionPro5, "16ADR10"),
    ("83F3", Series::LegionPro5, "16IAX10"),
    ("83DF", Series::LegionPro5, "16IRX9"),
    ("83F2", Series::LegionPro5, "16AFR10"),
    ("83LU", Series::LegionPro5, "16IAX10H"),
    ("82WM", Series::LegionPro5, "16ARX8"),
    ("83NN", Series::LegionPro5, "16IRX10"),
    ("82WK", Series::LegionPro5, "16IRX8"),
    ("82JQ", Series::LegionPro5, "16ACH6H"),
    ("83KY", Series::Legion7, "16IAX10"),
    ("83FD", Series::Legion7, "16IRX9"),
    ("82UH", Series::Legion7, "16ARHA7"),
    ("82TD", Series::Legion7, "16IAX7"),
    ("82N6", Series::Legion7, "16ACHG6"),
    ("83V9", Series::Legion7, "15ASH11"),
    ("83Q8", Series::Legion7, "16AGP11"),
    ("83RU", Series::LegionPro7, "16AFR10H"),
    ("83F5", Series::LegionPro7, "16IAX10H"),
    ("83DE", Series::LegionPro7, "16IRX9H"),
    ("82WR", Series::LegionPro7, "16IRX8"),
    ("82WQ", Series::LegionPro7, "16IRX8H"),
    ("82WS", Series::LegionPro7, "16ARX8H"),
    ("83RV", Series::LegionPro7, "16ADR10H"),
    ("83G0", Series::Legion9, "16IRX9"),
    ("83EY", Series::Legion9, "18IAX10"),
    ("83AG", Series::Legion9, "16IRX8"),
    ("83E1", Series::LegionGo, "8APU1"),
    ("81Y4", Series::IdeaPadGaming, "15IMH05"),
    ("82EY", Series::IdeaPadGaming, "15ARH05"),
    ("82K1", Series::IdeaPadGaming, "15IHU6"),
    ("82K2", Series::IdeaPadGaming, "15ACH6"),
    ("82S9", Series::IdeaPadGaming, "15IAH7"),
    ("82SB", Series::IdeaPadGaming, "15ARH7"),
    ("82SA", Series::IdeaPadGaming, "16IAH7"),
    ("82SC", Series::IdeaPadGaming, "16ARH7"),
    ("82XT", Series::Loq, "15APH8"),
    ("82XV", Series::Loq, "15IRH8"),
    ("82XU", Series::Loq, "16APH8"),
    ("82XW", Series::Loq, "16IRH8"),
    ("83DV", Series::Loq, "15IRX9"),
    ("83KH", Series::Loq, "15IRX9"),
    ("83DX", Series::Loq, "15AHP9"),
    ("83JC", Series::Loq, "15ARP9"),
    ("83GS", Series::Loq, "15IAX9"),
    ("83LK", Series::Loq, "15IAX9E"),
    ("83JE", Series::Loq, "15IRX10"),
    ("83JG", Series::Loq, "15AHP10"),
    ("83JH", Series::Loq, "17IRX10"),
    ("83S0", Series::Loq, "15ARP10E"),
];

fn gaming_record(product: &str) -> Option<(Series, &'static str)> {
    let code = machine_code(product.trim());
    MACHINE_TYPES.iter().find(|r| r.0.eq_ignore_ascii_case(code)).map(|r| (r.1, r.2))
}

/// Only compare explicit, catalogued platform codes. Family-only names, unknown
/// platform spellings and regional aliases are not proof of a different machine.
/// A shortened suffix (e.g. Y540-15IRH vs Y540-15IRH-PG0) may be an alias;
/// reject that case only when the explicit series is also catalogued as different.
fn gaming_platform_conflict(expected_series: Series, expected_platform: &str, name: &str) -> bool {
    if names_cn_model(name) { return false; }
    let upper = name.to_ascii_uppercase();
    let expected = expected_platform.to_ascii_uppercase();
    let observed_series = series_of(name, "");
    upper.split(|c: char| !c.is_ascii_alphanumeric() && c != '-').any(|word| {
        if !names_family(name) && upper.trim() != word { return false; }
        if !MACHINE_TYPES.iter().any(|r| r.2.eq_ignore_ascii_case(word)) { return false; }
        let definite_series_conflict = expected_series != Series::LegionLegacy
            && observed_series != Series::LegionLegacy && observed_series != Series::Unknown
            && observed_series != expected_series
            && MACHINE_TYPES.iter().any(|r| r.1 == observed_series && r.2.eq_ignore_ascii_case(word));
        let different_platform = !word.starts_with(&expected) && !expected.starts_with(word);
        different_platform || definite_series_conflict
    })
}

fn missing_name(name: &str) -> bool {
    matches!(name.trim().to_ascii_lowercase().as_str(),
        "" | "none" | "not specified" | "n/a" | "to be filled by o.e.m." | "default string")
}

// Only substitute a type-derived label when DMI supplies no full name.
// Never synthesize evidence for mapped_83ru() or any firmware allowlist.
fn type_label(product: &str, names: &[String]) -> Option<String> {
    let (series, platform) = gaming_record(product)?;
    if !names.iter().all(|s| missing_name(s) || s.eq_ignore_ascii_case(platform)
        || s.eq_ignore_ascii_case(product) || s.eq_ignore_ascii_case("LENOVO")) { return None; }
    let label = match machine_code(product).to_ascii_uppercase().as_str() {
        "82TF" | "82UG" | "82Y3" | "82Y4" | "82K8" => "Legion S7",
        "82AW" => "Legion 5P",
        _ => series.name(),
    };
    Some(format!("{label} {platform}"))
}

/// Machine type first; else the marketing name. "IdeaPad Gaming" is tested
/// before any plain "IdeaPad" rule could apply, and a bare "Legion" is the
/// catch-all for models missing from the table.
pub fn series_of(model: &str, machine_type: &str) -> Series {
    if let Some((series, _)) = gaming_record(machine_type) { return series; }
    let m = model.to_ascii_lowercase();
    if m.contains("legion pro 7") || m.contains("legion 7 pro") { return Series::LegionPro7; }
    if m.contains("legion 7 ") || m.ends_with("legion 7") { return Series::Legion7; }
    if m.contains("legion pro 5") || m.contains("legion 5 pro") { return Series::LegionPro5; }
    if m.contains("legion slim 5") { return Series::LegionSlim5; }
    if m.contains("legion 5 ") || m.ends_with("legion 5") { return Series::Legion5; }
    if m.contains("legion 9 ") || m.ends_with("legion 9") { return Series::Legion9; }
    if m.contains("legion go ") || m.ends_with("legion go") { return Series::LegionGo; }
    if m.contains("loq") { return Series::Loq; }
    if m.contains("ideapad gaming") { return Series::IdeaPadGaming; }
    if m.contains("legion") || names_cn_model(model) { return Series::LegionLegacy; }
    if m.contains("lenovo slim") || m.starts_with("slim ") { return Series::LenovoSlim; }
    if m.contains("thinkbook") { return Series::ThinkBook; }
    if m.contains("yoga") { return Series::Yoga; }
    if m.contains("ideapad") { return Series::IdeaPad; }
    Series::Unknown
}

/// Product generation from the model code: "16AFR10H" → 10, "15ARH05H" → 5,
/// "15IRH8" → 8, "… G4" → 4. 0 = cannot tell (e.g. "Y540-15IRH").
pub fn generation_of(model: &str) -> u32 {
    // Platform codes start with a panel size or an AMD/Intel platform
    // (e.g. 16ACHg6, IRX9). Avoid interpreting Legion5 or LOQ15 as a generation.
    for word in model.split(|ch: char| !ch.is_ascii_alphanumeric()) {
        let platform = word.trim_start_matches(|ch: char| ch.is_ascii_digit());
        let letters = platform.bytes().take_while(u8::is_ascii_alphabetic).count();
        if !(3..=4).contains(&letters) || !matches!(platform.as_bytes()[0], b'A' | b'a' | b'I' | b'i') {
            continue;
        }
        let tail = &platform[letters..];
        let digits = tail.bytes().take_while(u8::is_ascii_digit).count();
        if (1..=2).contains(&digits) {
            if let Ok(v) = tail[..digits].parse() { return v; }
        }
    }
    // Explicit Gen 10, Gen10, G6, G4+. Series numbers (Legion 7) and
    // screen sizes are not evidence for firmware generation quirks.
    let lower = model.to_ascii_lowercase();
    let mut words = lower.split(|ch: char| !ch.is_ascii_alphanumeric()).filter(|s| !s.is_empty());
    while let Some(word) = words.next() {
        let number = if word == "gen" {
            words.next().unwrap_or("")
        } else if let Some(s) = word.strip_prefix("gen").or_else(|| word.strip_prefix('g')) {
            s
        } else { continue };
        if number.len() <= 2 {
            if let Ok(v) = number.parse() { return v; }
        }
    }
    0
}

#[derive(Debug, Clone, PartialEq)]
pub struct Info { pub model: String, pub machine_type: String, pub series: Series, pub generation: u32, pub bios: Bios }

pub fn info_at(dmi: &Path) -> Info {
    let names = [read(dmi, "product_version"), read(dmi, "product_family")];
    let product = read(dmi, "product_name");
    let model = additional_model(&product, &names).map(str::to_owned)
        .or_else(|| type_label(&product, &names))
        .or_else(|| names.iter().find(|n| (names_family(n) || names_cn_model(n)) && generation_of(n) != 0).cloned())
        .or_else(|| names.iter().find(|n| names_family(n) || names_cn_model(n)).cloned())
        .or_else(|| names.iter().find(|s| !missing_name(s)).cloned()).unwrap_or_default();
    let machine_type = machine_code(&product).to_ascii_uppercase();
    let mut generation = generation_of(&model);
    if generation == 0 {
        if let Some((_, platform)) = gaming_record(&product) {
            generation = generation_of(platform);
        }
    }
    Info { series: series_of(&model, &machine_type), generation, bios: bios_at(dmi), model, machine_type }
}

pub fn info() -> &'static Info {
    static I: std::sync::OnceLock<Info> = std::sync::OnceLock::new();
    I.get_or_init(|| info_at(&dmi_dir()))
}

/// First-generation Custom mode (2021/22 boards): broken before these BIOS
/// releases. Some(min) = this BIOS is older than the first working one.
pub fn custom_mode_needs_bios(bios: &Bios) -> Option<u32> {
    const MIN: &[(&str, u32)] = &[("G9CN", 24), ("GKCN", 46), ("H1CN", 39), ("HACN", 31), ("HHCN", 20)];
    let &(_, min) = MIN.iter().find(|(p, _)| bios.prefix.eq_ignore_ascii_case(p))?;
    (bios.version? < min).then_some(min)
}

/// Over Drive through the capability interface is not trusted on Legion 7 / Pro 7 from
/// Gen 10 on: their firmware lists 0x001A0000 on panels without Over Drive
/// (LenovoLegionToolkit GetIsOverdriverSupported).
pub fn overdrive_capability_untrusted(info: &Info) -> bool {
    matches!(info.series, Series::Legion7 | Series::LegionPro7) && info.generation >= 10
}

/// Keyboard RGB the firmware owns, per LenovoLegionToolkit (GetIsExcludedFromLenovoLighting):
/// Legion 7 Gen 6 accepts the lighting commands but ignores them, and GKCN boards
/// before BIOS 54 do the same. Some(reason) = do not promise lighting changes here.
pub fn rgb_firmware_controlled(info: &Info) -> Option<&'static str> {
    if matches!(info.series,Series::Yoga|Series::ThinkBook|Series::IdeaPad|Series::LenovoSlim) {
        return Some("NonGaming keyboard: use the kernel backlight interface; Legion RGB is unavailable");
    }
    if info.series == Series::Legion7 && info.generation == 6 {
        return Some("Legion 7 Gen 6: keyboard RGB is firmware-controlled; lighting commands are accepted but ignored");
    }
    (info.bios.prefix.eq_ignore_ascii_case("GKCN") && info.bios.version.is_some_and(|v| v < 54))
        .then_some("GKCN BIOS before 54: keyboard lighting commands are ignored by the firmware; update the BIOS")
}

/// The EC's Fn-lock bit means the opposite on the IdeaPad-style keyboards
/// (hotkeys are the primary function there): 1 = F1–F12 primary.
pub fn fn_lock_inverted(series: Series) -> bool { matches!(series, Series::IdeaPadGaming | Series::IdeaPad | Series::ThinkBook | Series::Yoga | Series::Unknown) }

// Recognition is shared by the unprivileged inventory and every privileged helper.
pub fn known_at(dmi: &Path) -> bool {
    const CODES: &[&str] = &["8APU1", "17ACH", "17ARH", "17ITH", "17IMH", "17ITL", "16ACH", "16ADR", "16AFR", "16AHP", "16APH", "16ARH", "16ARP", "16ARX", "16IAH", "16IAX", "16IMH", "16IRH", "16IRX", "16ITH", "18IAX", "NX", "15ACH", "15AHP", "15ALC", "15IPH", "15AGP", "16AGP", "15AKP", "15APH", "15ARH", "15ARP", "15ASH", "15IAH", "15IAX", "15IHU", "15IMH", "15IRH", "15IRX", "15ITH", "14AHP", "14APH", "14IRP", "14AKP", "14IRH", "14IAP", "G5000", "R9000", "R7000", "Y9000", "Y7000", "17IR", "15IR", "15IC", "15IK"];
    let names = [read(dmi,"product_version"), read(dmi,"product_family")];
    let product = read(dmi,"product_name");
    if dmi_conflict(&product, &names) { return false; }
    additional_model(&product, &names).is_some()
        || gaming_record(&product).is_some()
        || names.iter().any(|name| name.to_ascii_uppercase().split(|c: char| !c.is_ascii_alphanumeric())
            .any(|word| CODES.iter().any(|code| word.starts_with(*code))))
}

fn mapped_83ru() -> bool { mapped_83ru_at(&dmi_dir()) }

fn mapped_83ru_at(dmi: &Path) -> bool { mapped_at(dmi, "83RU", "16AFR10H") }

/// The exact machine type, and a gaming DMI name that carries the platform code.
fn mapped_at(dmi: &Path, machine_type: &str, platform: &str) -> bool {
    let product = read(dmi,"product_name");
    check_at(dmi).is_ok() && matches!(product.len(),4|10) && product.starts_with(machine_type)
        && product.bytes().all(|b| b.is_ascii_alphanumeric()) && ["product_version","product_family"].iter().any(|key| {
        // The DMI name itself, not a label type_label() derived from the type.
        let name = read(dmi,key);
        names_family(&name) && name.split_whitespace().any(|word| word.eq_ignore_ascii_case(platform))
    })
        && known_at(dmi)
}

pub fn verified_firmware()->bool {
    mapped_83ru() && matches!(read(&dmi_dir(),"bios_version").as_str(),"SMCN19WW"|"SMCN20WW")
}

/// Legion Pro 5 16IRX8 on a BIOS whose DSDT was read: KWCN54WW, and KWCN47WW with the same `\_SB.GZFD` device. It maps the firmware lights and the GPU
/// power limits only: nothing else verified_firmware() stands for exists there in the same form.
pub fn kwcn_firmware()->bool { kwcn_firmware_at(&dmi_dir()) }

fn kwcn_firmware_at(dmi: &Path) -> bool {
    mapped_at(dmi, "82WK", "16IRX8") && matches!(read(dmi,"bios_version").as_str(), "KWCN47WW" | "KWCN54WW")
}

/// Why nothing may be written through ACPI methods (acpi_call) or to the boot logo here. A 16IRX8 whose BIOS is not
/// one whose DSDT was read is read-only on those paths: the same WMI blocks do not tell what their methods do. The kernel's own interfaces (profiles, charge type, PL1/PL2 where it reads them) stay open, and
/// so does the fan curve on every KWCN BIOS (fan_table::write_gate).
pub fn unread_firmware() -> Option<String> { unread_firmware_at(&dmi_dir()) }

fn unread_firmware_at(dmi: &Path) -> Option<String> {
    (machine_code(&read(dmi,"product_name")).eq_ignore_ascii_case("82WK") && !kwcn_firmware_at(dmi)).then(||
        format!("read-only on BIOS {}: only the ACPI tables of KWCN47WW and KWCN54WW were read for the Legion Pro 5 16IRX8, so nothing but the \
            fan curve is written through this BIOS's own methods", read(dmi,"bios_version")))
}

/// A Legion Pro 5 16IRX8 with any BIOS of its family (KWCNnnWW).
pub fn kwcn_family() -> bool { kwcn_family_at(&dmi_dir()) }

fn kwcn_family_at(dmi: &Path) -> bool {
    let bios = read(dmi, "bios_version");
    let version = bios.strip_prefix("KWCN").and_then(|b| b.strip_suffix("WW"));
    mapped_at(dmi, "82WK", "16IRX8") && version.is_some_and(|v| v.len() == 2 && v.bytes().all(|b| b.is_ascii_digit()))
}

// Separate permission records: qualifying a memory layout never enables CPU OC.
pub fn oc_allowed(key:&str)->bool {
    const OC_BIOS:&[(&str,&[&str])]=&[
        ("pbo_scalar",&["SMCN19WW","SMCN20WW"]),
        ("boost_mhz",&["SMCN19WW","SMCN20WW"]),
        ("curve_optimizer",&["SMCN19WW","SMCN20WW"]),
    ];
    let bios=read(&dmi_dir(),"bios_version");
    mapped_83ru() && OC_BIOS.iter().any(|(k,versions)| *k==key && versions.contains(&bios.as_str()))
}

pub fn oc_layout()->bool {
    ["pbo_scalar","boost_mhz","curve_optimizer"].iter().any(|key|oc_allowed(key))
}

// LLT SpectrumKeyboardBacklightController and Compatibility.cs. Firmware
// and installed keyboard options vary within one MT. Hints are for inventory
// only. The HID probe remains authoritative for all lighting commands.
fn lighting_hints(info: &Info) -> serde_json::Value {
    let mt = info.machine_type.as_str();
    let spectrum = match mt {
        "83F2" | "83LT" | "83F3" | "83F0" | "83LY" | "83M0" | "83F1" | "83NX" |
        "83N2" | "83LU" | "83NN" | "83JE" | "83JF" | "83JG" | "83JH" | "83Q1" |
        "83Q6" | "83Q8" | "83RW" | "83VK" => Some("24-zone"),
        "83KY" | "83F5" | "83LV" | "83F6" | "83F4" | "83RU" | "83RV" | "83EY" => Some("per-key"),
        _ => None,
    };
    let panel_excluded = matches!(mt, "82JH" | "82JK" | "82JM" | "82JN" | "82JU" |
        "82JW" | "82JY" | "82K0" | "82K1" | "82K2" | "82NW")
        && gaming_record(mt).is_some_and(|(_, platform)| info.model.to_ascii_uppercase().contains(platform));
    serde_json::json!({"spectrum_hint":spectrum, "alternative_layout":matches!(mt, "83G0" | "83AG"),
        "panel_lighting_excluded":panel_excluded})
}

pub fn policy() -> serde_json::Value {
    let dmi = &dmi_dir();
    let info = info_at(dmi);
    let lenovo = read(dmi,"sys_vendor").eq_ignore_ascii_case("LENOVO");
    let known = check_at(dmi).is_ok() && known_at(dmi);
    let profiles = read(Path::new("/sys/firmware/acpi"), "platform_profile_choices");
    let handlers: Vec<_> = std::fs::read_dir("/sys/class/platform-profile").into_iter().flatten()
        .filter_map(Result::ok).take(32).map(|e| {
            let dir = e.path();
            serde_json::json!({"handler":read(&dir,"name"),"choices":read(&dir,"choices"),"active":read(&dir,"profile")})
        }).collect();
    let wmi: Vec<_> = std::fs::read_dir("/sys/bus/wmi/devices").into_iter().flatten()
        .filter_map(Result::ok).map(|e| e.file_name().to_string_lossy().into_owned()).take(128).collect();
    let thermal_drivers: Vec<_> = ["ideapad_laptop","lenovo_wmi_other","lenovo_wmi_gamezone","lenovo_wmi_capdata01","thinkpad_acpi"]
        .into_iter().filter(|m| Path::new("/sys/module").join(m).exists()).collect();
    serde_json::json!({"known":known, "writable":known, "discovery":lenovo && !known,
        "vendor":read(dmi,"sys_vendor"),"model":info.model,"type":info.machine_type,
        "series":info.series.name(),"generation":info.generation,
        "fn_lock_inverted":known && fn_lock_inverted(info.series),
        "requires_discovered_wmi":requires_discovered_wmi(),
        "bios":read(dmi,"bios_version"),"persistent_firmware":verified_firmware(),
        "firmware_policy":{"aod_edit":verified_firmware(),"firmware_oc_layout":oc_layout(),
            "oc_fields":{"pbo_scalar":oc_allowed("pbo_scalar"),"boost_mhz":oc_allowed("boost_mhz"),
                "curve_optimizer":oc_allowed("curve_optimizer")},
            "bios_discovery_only":known && !oc_layout() && !verified_firmware(),
            "ryzen":crate::smu::advanced::inventory(),
            "display_override":verified_firmware(),"display":"gamezone_probe","logo":"efi_descriptor",
            "aod_restore":"matching_backup"},
        "lighting_hints":if known { lighting_hints(&info) } else { serde_json::Value::Null },
        "keyboard_rgb_block":rgb_firmware_controlled(&info),
        "panel_od_restricted":requires_discovered_wmi() || overdrive_capability_untrusted(&info),
        "thermal_backend":if known && requires_discovered_wmi() {"discovered WMI / kernel platform-profile"} else {"kernel platform-profile"},
        "platform_profiles":profiles,"handlers":handlers,"wmi":wmi,
        "thermal_drivers":thermal_drivers})
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dmi(vendor: &str, version: &str, family: &str) -> tempdir::Dir {
        let d = tempdir::Dir::new();
        for (f, v) in [("sys_vendor", vendor), ("product_version", version), ("product_family", family), ("product_name", "83RU")] {
            std::fs::write(d.0.join(f), format!("{v}\n")).unwrap();
        }
        d
    }

    mod tempdir {
        pub struct Dir(pub std::path::PathBuf);
        impl Dir {
            pub fn new() -> Self {
                use std::sync::atomic::{AtomicU32, Ordering};
                static N: AtomicU32 = AtomicU32::new(0);
                let p = std::env::temp_dir().join(format!("centurion-dmi-{}-{}", std::process::id(), N.fetch_add(1, Ordering::SeqCst)));
                std::fs::create_dir_all(&p).unwrap();
                Dir(p)
            }
        }
        impl Drop for Dir { fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.0); } }
    }

    #[test]
    fn unknown_legion_inventory_only() {
        let d = dmi("LENOVO","Legion Future","Legion");
        std::fs::write(d.0.join("product_name"),"ZZZZ").unwrap();
        assert!(!known_at(&d.0));
        std::fs::write(d.0.join("product_version"),"Legion Pro 7 16AFR10H").unwrap();
        assert!(known_at(&d.0));
    }
    #[test]
    fn accepted() {
        for (ver, fam) in [("Legion Pro 7 16AFR10H", "Legion Pro 7 16AFR10H"), ("LOQ 15IRH8", ""),
                           ("", "IdeaPad Gaming 3 15ACH6"), ("Lenovo Legion Y540-15IRH", "Legion Y540"),
                           ("Legion Go 8APU1", "Legion Go"), ("Lenovo LOQ 15IAX9", "")] {
            let d = dmi("LENOVO", ver, fam);
            assert!(check_at(&d.0).is_ok(), "{ver} / {fam}");
        }
    }

    #[test]
    fn china_models() {
        for ver in ["Lenovo Y9000P IAX10", "R9000K", "Y7000P 2024", "GeekPro G5000 IAX10"] {
            assert!(check_at(&dmi("LENOVO", ver, "").0).is_ok(), "{ver}");
        }
        for ver in ["XY9000", "Y900", "Yoga 9000"] {
            assert!(check_at(&dmi("LENOVO", ver, "").0).is_err(), "{ver}");
        }
        assert!(check_at(&dmi("HP", "Y9000P", "").0).is_err());
    }

    #[test]
    fn bios_and_detours() {
        assert_eq!(parse_bios("SMCN19WW"), Bios { prefix: "SMCN".into(), version: Some(19) });
        assert_eq!(parse_bios("J2CN25WW\n"), Bios { prefix: "J2CN".into(), version: Some(25) });
        assert_eq!(parse_bios("1.19"), Bios::default());
        let (j2, k1, sm) = (parse_bios("J2CN25WW"), parse_bios("K1CN31WW"), parse_bios("SMCN19WW"));
        assert_eq!(profile_detour(&j2, "low-power", "performance"), Some("balanced"));
        assert_eq!(profile_detour(&j2, "balanced", "performance"), None);
        assert_eq!(profile_detour(&k1, "custom", "balanced"), Some("low-power"));
        assert_eq!(profile_detour(&k1, "custom", "custom"), None);
        assert_eq!(profile_detour(&sm, "custom", "balanced"), None);
        assert_eq!(profile_detour(&sm, "low-power", "performance"), None);
    }

    #[test]
    fn extra_models_require_a_lenovo_identity() {
        let mut count = 0;
        for entry in ADDITIONAL_MODELS.lines().filter(|line| line.starts_with("MODEL(")) {
            let (code, model) = entry.strip_prefix("MODEL(\"").unwrap().strip_suffix("\")").unwrap()
                .split_once("\", \"").unwrap();
            let by_code = dmi("LENOVO", "Generic name", "");
            std::fs::write(by_code.0.join("product_name"), format!("{code}0000US")).unwrap();
            assert_eq!(check_at(&by_code.0).as_deref(), Ok(model));
            assert_eq!(info_at(&by_code.0).model, model);
            let by_name = dmi("LENOVO", "", &format!(" Lenovo   {model} "));
            assert_eq!(check_at(&by_name.0).as_deref(), Ok(model));
            let wrong_vendor = dmi("Other Inc.", model, "");
            std::fs::write(wrong_vendor.0.join("product_name"), code).unwrap();
            assert!(check_at(&wrong_vendor.0).is_err());
            count += 1;
        }
        assert_eq!(count, 32);
        let unrelated = dmi("LENOVO", "Yoga Pro 7 14IRH8", "Yoga");
        assert!(check_at(&unrelated.0).is_err());
        let shared_platform = dmi("LENOVO", "Yoga 14APH8", "Yoga");
        assert!(check_at(&shared_platform.0).is_err());
        let partial_type = dmi("LENOVO", "IdeaPad 5", "IdeaPad");
        std::fs::write(partial_type.0.join("product_name"), "82LN0").unwrap();
        assert!(check_at(&partial_type.0).is_err());
    }

    #[test]
    fn refused() {
        for (vendor, ver, fam) in [("LENOVO", "ThinkPad X1 Carbon Gen 11", "ThinkPad X1 Carbon Gen 11"),
                                   ("LENOVO", "IdeaPad 5 14ALC05", "IdeaPad 5 14ALC05"),
                                   ("LENOVO", "Yoga Slim 7", ""), ("Dell Inc.", "Legion", "Legion"),
                                   ("ASUSTeK COMPUTER INC.", "ROG Strix", ""), ("", "", ""),
                                   ("LENOVO", "Legionnaire 1", ""), ("LENOVO", "BLOQ 3", "")] {
            let d = dmi(vendor, ver, fam);
            assert!(check_at(&d.0).is_err(), "{vendor} {ver} / {fam}");
        }
    }

    #[test]
    fn series_and_generation() {
        assert_eq!(series_of("Legion Pro 7 16AFR10H", "83RU"), Series::LegionPro7);
        assert_eq!(series_of("Legion 5 Pro 16ACH6H", "82JQ"), Series::LegionPro5);
        assert_eq!(series_of("Legion 5 15ARH05H", "82B1"), Series::Legion5);
        assert_eq!(series_of("LOQ 15IRH8", "82XV"), Series::Loq);
        assert_eq!(series_of("IdeaPad Gaming 3 15ACH6", "82K2"), Series::IdeaPadGaming);
        assert_eq!(series_of("Lenovo Y9000P IAX10", ""), Series::LegionLegacy);
        assert_eq!(series_of("ThinkPad X1", "21HM"), Series::Unknown);
        // Machine types LenovoLegionToolkit 2.34 added.
        for (mt, s) in [("83Q6", Series::Legion5), ("83VK", Series::Legion5), ("83V9", Series::Legion7)] {
            assert_eq!(series_of("", mt), s, "{mt}");
        }
        for (m, g) in [("Legion Pro 7 16AFR10H", 10), ("Legion 5 15ARH05H", 5), ("LOQ 15IRH8", 8), ("Legion Go 8APU1", 1),
                       ("Legion Y540-15IRH", 0), ("Legion 5 Pro 16ACH6H", 6), ("Y9000P IRX9", 9), ("ThinkBook 16p G4+", 4),
                       ("Legion Slim 7 Gen 7", 7), ("", 0)] {
            assert_eq!(generation_of(m), g, "{m}");
        }
    }

    #[test]
    fn quirk_tables() {
        assert_eq!(custom_mode_needs_bios(&parse_bios("GKCN40WW")), Some(46));
        assert_eq!(custom_mode_needs_bios(&parse_bios("GKCN46WW")), None);
        assert_eq!(custom_mode_needs_bios(&parse_bios("SMCN19WW")), None);
        assert!(fn_lock_inverted(Series::IdeaPadGaming));
        assert!(!fn_lock_inverted(Series::LegionPro7) && !fn_lock_inverted(Series::Loq));
    }

    #[test]
    fn rgb_firmware_quirk() {
        let mk = |model: &str, mt: &str, bios: &str| Info {
            model: model.into(), machine_type: mt.into(), series: series_of(model, mt),
            generation: generation_of(model), bios: parse_bios(bios) };
        assert!(rgb_firmware_controlled(&mk("Legion 7 16ACHg6", "82N6", "GKCN58WW")).is_some());
        assert!(rgb_firmware_controlled(&mk("Legion 5 Pro 16ACH6H", "82JQ", "GKCN50WW")).is_some());
        assert!(rgb_firmware_controlled(&mk("Legion 5 Pro 16ACH6H", "82JQ", "GKCN54WW")).is_none());
        assert!(rgb_firmware_controlled(&mk("Legion 7 16IAX10", "83V9", "Q7CN10WW")).is_none());
        assert!(rgb_firmware_controlled(&mk("Legion Pro 7 16AFR10H", "83RU", "SMCN19WW")).is_none());
        assert!(rgb_firmware_controlled(&mk("Legion 5 15ACH6", "82JW", "")).is_none());
        // GKCN without a readable version: no claim either way.
        assert!(rgb_firmware_controlled(&mk("Legion 5 Pro 16ACH6H", "82JQ", "GKCN")).is_none());
    }

    #[test]
    fn new_machine_types_and_overdrive() {
        let mk = |model: &str, mt: &str| Info {
            model: model.into(), machine_type: mt.into(), series: series_of(model, mt),
            generation: generation_of(model), bios: Bios::default() };
        // 83V9 is a Legion 7 now, so the Gen 10+ Over Drive rule reaches it (it was "Legion" before).
        assert!(overdrive_capability_untrusted(&mk("Legion 7 16IAX10", "83V9")));
        assert!(overdrive_capability_untrusted(&mk("Legion Pro 7 16AFR10H", "83RU")));
        assert!(!overdrive_capability_untrusted(&mk("Legion 7 16ACHg6", "82N6")));
        assert!(!overdrive_capability_untrusted(&mk("Legion 5 15AHP10", "83VK")));
        assert!(!overdrive_capability_untrusted(&mk("Legion 5 15IRX10", "83Q6")));
        // Lower-case or padded DMI machine types still match the table.
        assert_eq!(series_of("", " 83v9 "), Series::Legion7);
        assert_eq!(series_of("", "83q6xxxx"), Series::Unknown);
        assert_eq!(series_of("", "83q6cto1ww"), Series::Legion5);
        // The new Legion 5 machine types keep the Legion Fn-lock meaning.
        assert!(!fn_lock_inverted(series_of("", "83VK")) && !fn_lock_inverted(series_of("", "83Q6")));
    }
}

#[cfg(test)]
mod dmi_policy_tests {
    use super::*;
    struct Dir(std::path::PathBuf);
    impl Drop for Dir { fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.0); } }
    fn dmi(vendor: &str, name: &str, version: &str, family: &str) -> Dir {
        use std::sync::atomic::{AtomicU32, Ordering};
        static N: AtomicU32 = AtomicU32::new(0);
        let p = std::env::temp_dir().join(format!("centurion-review-{}-{}", std::process::id(), N.fetch_add(1, Ordering::SeqCst)));
        std::fs::create_dir_all(&p).unwrap();
        for (f, v) in [("sys_vendor", vendor), ("product_name", name), ("product_version", version), ("product_family", family)] {
            std::fs::write(p.join(f), format!("{v}\n")).unwrap();
        }
        Dir(p)
    }
    fn writable(d: &Dir) -> bool { check_at(&d.0).is_ok() && known_at(&d.0) }

    #[test]
    fn catalog_identity_and_quirks() {
        let mut seen = std::collections::HashSet::new();
        for &(mt, series, platform) in MACHINE_TYPES {
            assert!(seen.insert(mt) && additional_by_code(mt).is_none(), "{mt}");
            for product in [mt.to_owned(), format!("{mt}CTO1WW").to_ascii_lowercase()] {
                let d = dmi("LENOVO", &product, "Not Specified", "");
                assert!(writable(&d), "{product}");
                let info = info_at(&d.0);
                assert_eq!(info.series, series);
                assert_eq!(info.machine_type, mt);
                assert!(info.model.ends_with(platform));
                if !platform.starts_with('Y') { assert_ne!(info.generation, 0, "{mt}"); }
            }
        }
        assert_eq!(seen.len(), 103);
        assert!(!writable(&dmi("LENOVO", "82K2", "LOQ 15IRH8", "")));
        assert!(!writable(&dmi("LENOVO", "83JE", "Legion 5", "")));
        assert!(!writable(&dmi("LENOVO", "82K2X", "", "")));
        assert!(!writable(&dmi("Other", "83JE", "", "")));
        let info = info_at(&dmi("LENOVO", "82N6", "Legion 7", "").0);
        assert_eq!(info.generation, 6);
        assert!(rgb_firmware_controlled(&info).is_some());
        assert!(fn_lock_inverted(info_at(&dmi("LENOVO", "82K2", "", "").0).series));
        assert!(overdrive_capability_untrusted(&info_at(&dmi("LENOVO", "83Q8", "", "").0)));
        assert_eq!(info_at(&dmi("LENOVO", "ZZZZ", "Legion 7", "Legion 7 16IAX10").0).generation, 10);
        assert_eq!(generation_of("Legion 7"), 0);
        assert_eq!(generation_of("Legion 7 Gen 10"), 10);
    }
    #[test]
    fn foreign_vendor_refused() {
        assert!(!writable(&dmi("ASUSTeK", "83RU", "Legion Pro 7 16AFR10H", "Legion Pro 7 16AFR10H")));
    }
    #[test]
    fn target_83ru_known() {
        assert!(writable(&dmi("LENOVO", "83RU", "Legion Pro 7 16AFR10H", "Legion Pro 7 16AFR10H")));
    }
    #[test]
    fn cn_names_known() {
        for n in ["Y9000P IAX10", "R9000K", "Lenovo GeekPro G5000"] {
            assert!(writable(&dmi("LENOVO", "ZZZZ", n, "")), "{n}");
        }
        assert!(!writable(&dmi("LENOVO", "ZZZZ", "XY9000", "")));
    }
    #[test]
    fn additional_models_by_type() {
        let models: Vec<_> = ADDITIONAL_MODELS.lines().filter_map(|l| l.strip_prefix("MODEL(\"")?.strip_suffix("\")")?.split_once("\", \"")).collect();
        assert_eq!(models.len(), 32);
        for (mt, name) in models {
            assert!(writable(&dmi("LENOVO", mt, "", "")), "{mt}");
            assert!(writable(&dmi("LENOVO", "ZZZZ", name, "")), "{name}");
        }
    }
    #[test]
    fn non_gaming_ideapad_slim_refused() {
        assert!(!writable(&dmi("LENOVO", "83E6", "IdeaPad Slim 3 15IRU8", "IdeaPad Slim 3 15IRU8")));
        assert!(!writable(&dmi("LENOVO", "21KC", "ThinkPad X1 Carbon Gen 12", "ThinkPad X1")));
    }
    /// Machine type and marketing name of different machines: inventory only.
    #[test]
    fn mismatched_dmi_fields_inventory_only() {
        assert!(!writable(&dmi("LENOVO", "21J8", "Legion 5 15ACH6", "Legion 5")));
        assert!(!writable(&dmi("LENOVO", "83RU", "ThinkBook 16p G4 IRH", "")));
        assert!(!writable(&dmi("LENOVO", "21J8", "Yoga Pro 7 14APH8", "")));
        assert!(writable(&dmi("LENOVO", "21J8", "ThinkBook 16p G4 IRH", "ThinkBook 16p G4 IRH")));
        assert!(writable(&dmi("LENOVO", "21J80012US", "", "")));
    }
}

// Review ada3751 (item 58): the four new NonGaming records never inherit Legion permissions,
// and conflicting identity fields are refused.
#[cfg(test)]
mod review_ada3751 {
    use super::*;
    fn dmi(vendor: &str, name: &str, version: &str, family: &str) -> std::path::PathBuf {
        use std::sync::atomic::{AtomicU32, Ordering};
        static N: AtomicU32 = AtomicU32::new(0);
        let p = std::env::temp_dir().join(format!("centurion-ada3751-{}-{}", std::process::id(), N.fetch_add(1, Ordering::SeqCst)));
        std::fs::create_dir_all(&p).unwrap();
        for (f, v) in [("sys_vendor", vendor), ("product_name", name), ("product_version", version), ("product_family", family)] {
            std::fs::write(p.join(f), format!("{v}\n")).unwrap();
        }
        p
    }
    // machine::check() = check_at() and known_at(); a conflict leaves discovery only.
    fn writable(d: &std::path::Path) -> bool { check_at(d).is_ok() && known_at(d) }
    const NEW: &[(&str, &str, Series)] = &[
        ("21KG", "ThinkBook 14 G6 IRL", Series::ThinkBook),
        ("83E3", "Yoga Pro 7 14AHP9", Series::Yoga),
        ("82XE", "IdeaPad Slim 5 14ABR8", Series::IdeaPad),
        ("83D8", "Slim 7 14IMH9", Series::LenovoSlim),
    ];

    #[test]
    fn new_models_by_name_type_and_full_mtm() {
        for &(mt, name, series) in NEW {
            for product in [mt.to_owned(), format!("{mt}0001US"), format!("{mt}CTO1WW")] {
                let d = dmi("LENOVO", &product, "", "");
                assert_eq!(check_at(&d).as_deref(), Ok(name), "{product}");
                assert!(writable(&d), "{product}");
                let info = info_at(&d);
                assert_eq!(info.series, series, "{product}");
                assert!(rgb_firmware_controlled(&info).is_some(), "{name}: Legion RGB must stay blocked");
                assert!(!overdrive_capability_untrusted(&info) || series == Series::Unknown);
            }
            let by_name = dmi("LENOVO", "ZZZZ", &format!("Lenovo {name}"), "");
            assert_eq!(check_at(&by_name).as_deref(), Ok(name));
            assert!(!writable(&dmi("Not Lenovo", mt, name, "")), "{name}: wrong vendor");
            // A Legion family string next to a NonGaming machine type is a conflict.
            assert!(!writable(&dmi("LENOVO", mt, "Legion Pro 7 16AFR10H", "")), "{mt} + Legion name");
            // A Legion machine type with a NonGaming name is a conflict, too.
            assert!(!writable(&dmi("LENOVO", "83RU", name, "")), "83RU + {name}");
        }
    }

    #[test]
    fn contradictory_names_between_fields() {
        let all: Vec<_> = ADDITIONAL_MODELS.lines().filter_map(|l| l.strip_prefix("MODEL(\"")?.strip_suffix("\")")?.split_once("\", \"")).collect();
        assert_eq!(all.len(), 32);
        for (i, &(_, a)) in all.iter().enumerate() {
            for &(_, b) in &all[i + 1..] {
                // Unknown machine type: two different marketing names cannot both be true.
                assert!(!writable(&dmi("LENOVO", "ZZZZ", a, b)), "{a} / {b}");
                assert!(!writable(&dmi("LENOVO", "ZZZZ", b, a)), "{b} / {a}");
            }
        }
        // Same name in both fields is consistent.
        assert!(writable(&dmi("LENOVO", "ZZZZ", "Slim 7 14IMH9", "Lenovo Slim 7 14IMH9")));
        // Type of one model and the name of another.
        assert!(!writable(&dmi("LENOVO", "21KG", "Yoga Pro 7 14AHP9", "")));
    }
}

// DMI fixture matrix for the LLT model catalog (LLT_MODEL_HANDOFF_TR.md in docs/archive.tar.xz, P0/P1).
#[cfg(test)]
mod llt_handoff_tests {
    use super::*;
    struct Dir(std::path::PathBuf);
    impl Drop for Dir { fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.0); } }
    fn dmi(vendor: &str, name: &str, version: &str, family: &str) -> Dir {
        use std::sync::atomic::{AtomicU32, Ordering};
        static N: AtomicU32 = AtomicU32::new(0);
        let p = std::env::temp_dir().join(format!("centurion-llt-{}-{}", std::process::id(), N.fetch_add(1, Ordering::SeqCst)));
        std::fs::create_dir_all(&p).unwrap();
        for (f, v) in [("sys_vendor", vendor), ("product_name", name), ("product_version", version), ("product_family", family)] {
            std::fs::write(p.join(f), format!("{v}\n")).unwrap();
        }
        Dir(p)
    }
    fn writable(d: &Dir) -> bool { check_at(&d.0).is_ok() && known_at(&d.0) }
    fn additional() -> Vec<(&'static str, &'static str)> { additional_models().collect() }

    #[test]
    fn every_record_by_type_case_length_vendor() {
        let all: Vec<&str> = MACHINE_TYPES.iter().map(|r| r.0).chain(additional().into_iter().map(|r| r.0)).collect();
        assert_eq!(all.len(), 135);
        for mt in all {
            for product in [mt.to_owned(), mt.to_ascii_lowercase(), format!("{mt}CTO1WW"), format!("{mt}cto1ww").to_ascii_lowercase()] {
                for blank in ["", "Not Specified", "None", "Default string", "To Be Filled By O.E.M."] {
                    assert!(writable(&dmi("LENOVO", &product, blank, blank)), "{product} / {blank:?}");
                    assert!(writable(&dmi("lenovo", &product, blank, "")), "{product} lower-case vendor");
                }
            }
            for bad in [mt[..3].to_owned(), format!("{mt}X"), format!("{mt}CTO1W"), format!("{mt}CTO1WWX"), format!("{mt}-CTO1W"), format!(" {mt} X")] {
                let d = dmi("LENOVO", &bad, "", "");
                assert!(check_at(&d.0).is_err() && !known_at(&d.0), "length {bad:?}");
            }
            for vendor in ["", "ASUSTeK COMPUTER INC.", "LENOVO Inc", "Dell Inc."] {
                assert!(check_at(&dmi(vendor, mt, "", "").0).is_err(), "{vendor:?} {mt}");
            }
        }
    }

    #[test]
    fn conflicting_family_disables_writes() {
        for &(mt, series, _) in MACHINE_TYPES {
            let mut other = vec!["ThinkBook 14 G6 IRL", "Yoga Pro 7 14AHP9", "ThinkPad X1 Carbon Gen 11", "IdeaPad Slim 5 14IMH9"];
            match series {
                Series::Loq => other.extend(["Legion 5 15IRX10", "IdeaPad Gaming 3 15ACH6"]),
                Series::IdeaPadGaming => other.extend(["LOQ 15IRH8", "Legion 5 15ACH6"]),
                _ => other.extend(["LOQ 15IRH8", "IdeaPad Gaming 3 15ACH6"]),
            }
            for name in other {
                for (v, f) in [(name, ""), ("", name)] {
                    assert!(!writable(&dmi("LENOVO", mt, v, f)), "{mt} + {name}");
                }
            }
        }
        for (mt, _) in additional() {
            for name in ["Legion 5 15IRX10", "LOQ 15IRH8", "IdeaPad Gaming 3 15ACH6", "ThinkPad X1 Carbon Gen 11", "Y9000P IAX10"] {
                assert!(!writable(&dmi("LENOVO", mt, name, "")), "{mt} + {name}");
            }
        }
    }

    #[test]
    fn confirmed_gaming_platform_conflicts_leave_inventory_only() {
        let full = "Legion Pro 7 16AFR10H";
        for (mt, name) in [
            ("83RU", "Legion 5 15ARH05H"),
            ("83ructo1ww", "legion 5 15arh05h"),
            ("83RU", "Legion Pro 7 16IRX9H"),
            ("83RU", "Legion Pro 5 16AFR10"),
            ("83KY", "Legion 5 16IAX10"), // same platform code, catalogued different series
            ("83RU", "15ARH05H"),
        ] {
            for (v, f) in [(name, "Legion"), ("Legion", name)] {
                let d = dmi("LENOVO", mt, v, f);
                assert!(check_at(&d.0).is_ok(), "{mt} {v}/{f}: inventory");
                assert!(!known_at(&d.0), "{mt} {v}/{f}: writes");
            }
        }
        let d = dmi("LENOVO", "83RU", full, "Legion 5 15ARH05H");
        assert!(!mapped_83ru_at(&d.0));
        let d = dmi("LENOVO", "83RU", "Legion 5 15ARH05H", full);
        assert!(!mapped_83ru_at(&d.0));
    }

    #[test]
    fn gaming_platform_aliases_and_catalog_are_preserved() {
        for &(mt, series, platform) in MACHINE_TYPES {
            let marketing = format!("{} {platform}", series.name());
            assert!(!dmi_conflict(mt, &[marketing, series.name().into()]), "{mt}");
            assert!(!dmi_conflict(mt, &[platform.into(), "Not Specified".into()]), "{mt}");
        }
        for (mt, v, f) in [
            ("83RU", "Legion Pro 7 16AFR10H", "Legion"),
            ("83RU", "Legion Pro 7", "Not Specified"),
            ("83RU", "Legion Pro 7 16AFR10HX", ""),
            ("83RU", "R9000K", ""),
            ("81SY", "Legion Y540-15IRH", ""),
            ("82RF", "Legion 5 Pro 16IAH7H", "Legion"),
            ("83KY", "Legion 7 16IAX10", "Legion 7"),
            ("83RU", "", ""),
        ] {
            assert!(writable(&dmi("LENOVO", mt, v, f)), "{mt} {v}/{f}");
        }
    }

    #[test]
    fn type_only_machines_need_discovered_wmi() {
        for &(mt, ..) in MACHINE_TYPES {
            assert!(requires_discovered_wmi_at(&dmi("LENOVO", mt, "", "").0), "{mt}");
        }
        for (mt, name) in additional() {
            assert!(requires_discovered_wmi_at(&dmi("LENOVO", mt, "", "").0), "{mt}");
            assert!(requires_discovered_wmi_at(&dmi("LENOVO", "ZZZZ", name, "").0), "{name}");
            // Non-gaming keyboards never get Legion RGB commands.
            let info = info_at(&dmi("LENOVO", mt, "", "").0);
            assert!(rgb_firmware_controlled(&info).is_some(), "{mt} {name} {:?}", info.series);
        }
        // A full gaming marketing name keeps the verified path.
        assert!(!requires_discovered_wmi_at(&dmi("LENOVO", "83RU", "Legion Pro 7 16AFR10H", "Legion Pro 7 16AFR10H").0));
    }

    #[test]
    fn type_83ru_alone_grants_no_firmware_layout() {
        let full = "Legion Pro 7 16AFR10H";
        assert!(mapped_83ru_at(&dmi("LENOVO", "83RU", full, full).0));
        assert!(mapped_83ru_at(&dmi("LENOVO", "83RUCTO1WW", full, "").0));
        for (v, f) in [("", ""), ("Not Specified", "Not Specified"), ("16AFR10H", ""), ("", "16AFR10H"),
                       ("16AFR10H", "16AFR10H"), ("LENOVO", "16AFR10H"), ("83RU", "16AFR10H")] {
            assert!(!mapped_83ru_at(&dmi("LENOVO", "83RU", v, f).0), "{v:?} / {f:?}");
        }
        assert!(!mapped_83ru_at(&dmi("LENOVO", "83F2", full, full).0));
        assert!(!mapped_83ru_at(&dmi("ASUSTeK", "83RU", full, full).0));
    }

    #[test]
    fn kwcn_map_needs_the_exact_model_and_bios() {
        let full = "Legion Pro 5 16IRX8";
        let at = |vendor, mt, name, bios: &str| {
            let d = dmi(vendor, mt, name, name);
            std::fs::write(d.0.join("bios_version"), format!("{bios}\n")).unwrap();
            kwcn_firmware_at(&d.0)
        };
        assert!(at("LENOVO", "82WK", full, "KWCN54WW") && at("LENOVO", "82WKCTO1WW", full, "KWCN54WW") && at("LENOVO", "82WK", full, "KWCN47WW"));
        for bios in ["KWCN46WW", "KWCN48WW", "KWCN53WW", "KWCN55WW", "SMCN19WW", ""] { assert!(!at("LENOVO", "82WK", full, bios), "{bios}"); }
        assert!(!at("LENOVO", "82WR", "Legion Pro 7 16IRX8", "KWCN54WW"), "same BIOS family, another machine");
        assert!(!at("LENOVO", "82WK", "", "KWCN54WW") && !at("LENOVO", "82WK", "16IRX8", "KWCN54WW"));
        assert!(!at("ASUSTeK", "82WK", full, "KWCN54WW"));
    }

    #[test]
    fn a_16irx8_with_unread_tables_is_read_only() {
        let full = "Legion Pro 5 16IRX8";
        let at = |mt, name, bios: &str| {
            let d = dmi("LENOVO", mt, name, name);
            std::fs::write(d.0.join("bios_version"), format!("{bios}\n")).unwrap();
            assert!(!kwcn_firmware_at(&d.0) || kwcn_family_at(&d.0));
            (unread_firmware_at(&d.0), kwcn_family_at(&d.0))
        };
        assert!(at("82WK", full, "KWCN53WW").0.is_some_and(|why| why.contains("BIOS KWCN53WW")));
        for bios in ["KWCN47WW", "KWCN54WW"] { assert_eq!(at("82WK", full, bios), (None, true)); }
        // Anything short of the exact model and BIOS stays closed; other machine types are not concerned.
        // The fan curve is open on the whole BIOS family (second value).
        for (mt, name, bios, fan) in [("82WK", full, "KWCN42WW", true), ("82WKCTO1WW", full, "KWCN46WW", true), ("82wk", full, "KWCN47WW", false),
            ("82WK", "", "KWCN54WW", false), ("82WK", full, "", false), ("82WK", full, "KWCNWW", false), ("82WK", full, "KWCN4XWW", false), ("82WK", full, "LPCN47WW", false)] {
            let (why, open) = at(mt, name, bios);
            assert!(why.is_some() && open == fan, "{mt} {name:?} {bios:?}");
        }
        for (mt, name, bios) in [("82WR", "Legion Pro 7 16IRX8", "KWCN47WW"), ("83RU", "Legion Pro 7 16AFR10H", "SMCN20WW"), ("83DF", "Legion Pro 5 16IRX9", "N0CN30WW")] {
            assert_eq!(at(mt, name, bios), (None, false), "{mt}");
        }
        // The DMI of the archive: recognised, and never taken for a 16AFR10H.
        let d = dmi("LENOVO", "82WK", full, full);
        let info = info_at(&d.0);
        assert!(known_at(&d.0) && check_at(&d.0).is_ok() && !mapped_83ru_at(&d.0));
        assert_eq!((info.series, info.generation, info.machine_type.as_str()), (Series::LegionPro5, 8, "82WK"));
    }

    #[test]
    fn generation_not_from_series_or_serial() {
        for (mt, name, generation) in [("81SX", "Legion Y540-15IRH", 0), ("82B1", "Legion 5 15ARH05H", 5),
            ("82JU", "Legion 5 15ACH6H", 6), ("82RF", "Legion 5 Pro 16IAH7H", 7), ("82XV", "LOQ 15IRH8", 8),
            ("83GS", "LOQ 15IAX9", 9), ("83JE", "LOQ 15IRX10", 10), ("83Q8", "Legion 7 16AGP11", 11)] {
            for (v, f) in [("", ""), (name, name), ("Not Specified", name)] {
                let d = dmi("LENOVO", mt, v, f);
                std::fs::write(d.0.join("product_serial"), "PF4G7X11\n").unwrap();
                assert_eq!(info_at(&d.0).generation, generation, "{mt} {v:?}/{f:?}");
            }
        }
        for name in ["Legion 7", "Legion 5", "LOQ15", "Legion5", "LOQ", "Legion 9 PF4G7X11"] {
            assert_eq!(info_at(&dmi("LENOVO", "ZZZZ", name, "").0).generation, 0, "{name}");
        }
    }

    #[test]
    fn machine_policy_quirks() {
        let info = |mt: &str| info_at(&dmi("LENOVO", mt, "", "").0);
        let i = info("82N6");
        assert_eq!((i.series, i.generation), (Series::Legion7, 6));
        assert!(rgb_firmware_controlled(&i).is_some());
        let i = info("83Q8");
        assert_eq!((i.series, i.generation), (Series::Legion7, 11));
        assert!(overdrive_capability_untrusted(&i));
        assert!(fn_lock_inverted(info("82K2").series));
        assert!(!fn_lock_inverted(info("83JE").series));
        // Same answers with the marketing name present.
        assert!(fn_lock_inverted(info_at(&dmi("LENOVO", "82K2", "IdeaPad Gaming 3 15ACH6", "IdeaPad Gaming 3 15ACH6").0).series));
        assert!(!fn_lock_inverted(info_at(&dmi("LENOVO", "83JE", "LOQ 15IRX10", "LOQ 15IRX10").0).series));
    }

    #[test]
    fn lighting_hints_inventory() {
        let hints = |mt: &str, name: &str| lighting_hints(&info_at(&dmi("LENOVO", mt, name, name).0));
        for name in ["", "LOQ 15IRX10"] { assert_eq!(hints("83JE", name)["spectrum_hint"], "24-zone"); }
        for name in ["", "Legion Pro 7 16AFR10H"] { assert_eq!(hints("83RU", name)["spectrum_hint"], "per-key"); }
        for name in ["", "Legion 9 16IRX8"] { assert_eq!(hints("83AG", name)["alternative_layout"], true); }
        for name in ["", "Legion 5 15ACH6H"] { assert_eq!(hints("82JU", name)["panel_lighting_excluded"], true); }
        // Lower-case DMI machine type gives the same hints.
        assert_eq!(hints("83jecto1ww", "")["spectrum_hint"], "24-zone");
        assert_eq!(hints("83AG", "")["spectrum_hint"], serde_json::Value::Null);
        assert_eq!(hints("83JE", "")["panel_lighting_excluded"], false);
    }
}
