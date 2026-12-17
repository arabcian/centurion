//! Supported-machine gate shared with the GUI (gui/src/sysinfo.cpp).
//!
//! DMI on these models: sys_vendor "LENOVO", product_name = machine type
//! ("83RU"), product_version / product_family = the marketing name
//! ("Legion Pro 7 16AFR10H", "LOQ 15IRH8", "IdeaPad Gaming 3 15ACH6").

use std::path::Path;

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
    let gaming_type = MACHINE_TYPES.iter().any(|(mt, _)| mt.eq_ignore_ascii_case(code));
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
    } else {
        Err(format!("unsupported Lenovo model ({shown}): see Centurion’s supported hardware list"))
    }
}

pub fn check() -> Result<String, String> {
    let dmi = Path::new("/sys/class/dmi/id");
    let model = check_at(dmi)?;
    if !known_at(dmi) { return Err(format!("{model}: discovery only")); }
    Ok(model)
}

/// The additional models must expose the actual WMI interface before Legion methods are used.
pub fn requires_discovered_wmi() -> bool {
    static REQUIRED: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *REQUIRED.get_or_init(|| {
        let dmi = Path::new("/sys/class/dmi/id");
        let names = [read(dmi, "product_version"), read(dmi, "product_family")];
        !names.iter().any(|n| names_family(n) || names_cn_model(n))
            && additional_model(&read(dmi, "product_name"), &names).is_some()
    })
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
pub fn bios() -> Bios { bios_at(Path::new("/sys/class/dmi/id")) }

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
const MACHINE_TYPES: &[(&str, Series)] = &[
    ("83F0", Series::Legion5), ("83F1", Series::Legion5), ("83M0", Series::Legion5), ("83NX", Series::Legion5),
    ("83N2", Series::Legion5), ("83LY", Series::Legion5), ("83DG", Series::Legion5), ("83EW", Series::Legion5),
    ("83EG", Series::Legion5), ("83JJ", Series::Legion5), ("82RC", Series::Legion5), ("82RB", Series::Legion5),
    ("82TB", Series::Legion5), ("83EF", Series::Legion5), ("82RE", Series::Legion5), ("82RD", Series::Legion5),
    ("83Q7", Series::Legion5), ("83Q6", Series::Legion5), ("83RW", Series::Legion5), ("83VK", Series::Legion5),
    ("83DH", Series::LegionSlim5), ("83EX", Series::LegionSlim5), ("82Y5", Series::LegionSlim5),
    ("82Y9", Series::LegionSlim5), ("82YA", Series::LegionSlim5), ("83D6", Series::LegionSlim5),
    ("83LT", Series::LegionPro5), ("83F3", Series::LegionPro5), ("83DF", Series::LegionPro5), ("83F2", Series::LegionPro5),
    ("83LU", Series::LegionPro5), ("82WM", Series::LegionPro5), ("83NN", Series::LegionPro5), ("82WK", Series::LegionPro5),
    ("82JQ", Series::LegionPro5),
    ("83KY", Series::Legion7), ("83FD", Series::Legion7), ("82UH", Series::Legion7), ("82TD", Series::Legion7),
    ("82N6", Series::Legion7), ("83V9", Series::Legion7),
    ("83RU", Series::LegionPro7), ("83F5", Series::LegionPro7), ("83DE", Series::LegionPro7), ("82WR", Series::LegionPro7),
    ("82WQ", Series::LegionPro7), ("82WS", Series::LegionPro7),
    ("83G0", Series::Legion9), ("83EY", Series::Legion9),
    ("83E1", Series::LegionGo),
];

/// Machine type first; else the marketing name. "IdeaPad Gaming" is tested
/// before any plain "IdeaPad" rule could apply, and a bare "Legion" is the
/// catch-all for models missing from the table.
pub fn series_of(model: &str, machine_type: &str) -> Series {
    let mt: String = machine_type.trim().chars().take(4).collect::<String>().to_ascii_uppercase();
    if let Some(&(_, s)) = MACHINE_TYPES.iter().find(|(k, _)| *k == mt) { return s; }
    let m = model.to_ascii_lowercase();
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
    let c: Vec<char> = model.chars().collect();
    let take = |i: usize| -> u32 {
        let d: String = c[i..].iter().take(2).take_while(|x| x.is_ascii_digit()).collect();
        d.parse().unwrap_or(0)
    };
    // 1-2 digits right after three letters: the platform code (AFR10, IRH8).
    for i in 3..c.len() {
        if c[i].is_ascii_digit() && c[i - 3..i].iter().all(|x| x.is_ascii_alphabetic()) { return take(i); }
    }
    // "G<n>" / "Gen<n>"-style suffix.
    for i in 1..c.len() {
        if c[i].is_ascii_digit() && c[i - 1].eq_ignore_ascii_case(&'g') {
            let d: String = c[i..].iter().take_while(|x| x.is_ascii_digit()).collect();
            if let Ok(v) = d.parse() { return v; }
        }
    }
    // A lone 1-2 digit number that is not a screen size.
    let mut i = 0;
    while i < c.len() {
        if c[i].is_ascii_digit() {
            let j = (i..c.len()).find(|&k| !c[k].is_ascii_digit()).unwrap_or(c.len());
            if j - i <= 2 {
                let v: u32 = c[i..j].iter().collect::<String>().parse().unwrap_or(0);
                if !(14..=18).contains(&v) { return v; }
            }
            i = j;
        } else { i += 1; }
    }
    0
}

#[derive(Debug, Clone, PartialEq)]
pub struct Info { pub model: String, pub machine_type: String, pub series: Series, pub generation: u32, pub bios: Bios }

pub fn info_at(dmi: &Path) -> Info {
    let names = [read(dmi, "product_version"), read(dmi, "product_family")];
    let product = read(dmi, "product_name");
    let model = additional_model(&product, &names).map(str::to_owned)
        .or_else(|| names.iter().find(|s| !s.is_empty()).cloned()).unwrap_or_default();
    let machine_type: String = product.chars().take(4).collect();
    Info { series: series_of(&model, &machine_type), generation: generation_of(&model), bios: bios_at(dmi), model, machine_type }
}

pub fn info() -> &'static Info {
    static I: std::sync::OnceLock<Info> = std::sync::OnceLock::new();
    I.get_or_init(|| info_at(Path::new("/sys/class/dmi/id")))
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
    const CODES: &[&str] = &["8APU1", "17ACH", "17ARH", "17ITH", "17IMH", "17ITL", "16ACH", "16ADR", "16AFR", "16AHP", "16APH", "16ARH", "16ARP", "16ARX", "16IAH", "16IAX", "16IMH", "16IRH", "16IRX", "16ITH", "18IAX", "NX", "15ACH", "15AHP", "15ALC", "15IPH", "15AKP", "15APH", "15ARH", "15ARP", "15ASH", "15IAH", "15IAX", "15IHU", "15IMH", "15IRH", "15IRX", "15ITH", "14AHP", "14APH", "14IRP", "14AKP", "14IRH", "14IAP", "G5000", "R9000", "R7000", "Y9000", "Y7000", "17IR", "15IR", "15IC", "15IK"];
    let names = [read(dmi,"product_version"), read(dmi,"product_family")];
    let product = read(dmi,"product_name");
    let mt = product.get(..4).unwrap_or("");
    if dmi_conflict(&product, &names) { return false; }
    additional_model(&product, &names).is_some()
        || (matches!(product.len(),4|10) && product.bytes().all(|b| b.is_ascii_alphanumeric())
            && MACHINE_TYPES.iter().any(|(code,_)| code.eq_ignore_ascii_case(mt)))
        || names.iter().any(|name| name.to_ascii_uppercase().split(|c: char| !c.is_ascii_alphanumeric())
            .any(|word| CODES.iter().any(|code| word.starts_with(*code))))
}

fn mapped_83ru() -> bool {
    let dmi = Path::new("/sys/class/dmi/id");
    let product = read(dmi,"product_name");
    check_at(dmi).is_ok() && matches!(product.len(),4|10) && product.starts_with("83RU")
        && product.bytes().all(|b| b.is_ascii_alphanumeric()) && ["product_version","product_family"].iter().any(|key|
        read(dmi,key).split_whitespace().any(|word| word.eq_ignore_ascii_case("16AFR10H")))
        && known_at(dmi)
}

pub fn verified_firmware()->bool {
    mapped_83ru() && matches!(read(Path::new("/sys/class/dmi/id"),"bios_version").as_str(),"SMCN19WW"|"SMCN20WW")
}

// Separate permission records: qualifying a memory layout never enables CPU OC.
pub fn oc_allowed(key:&str)->bool {
    const OC_BIOS:&[(&str,&[&str])]=&[
        ("pbo_scalar",&["SMCN19WW","SMCN20WW"]),
        ("boost_mhz",&["SMCN19WW","SMCN20WW"]),
        ("curve_optimizer",&["SMCN19WW","SMCN20WW"]),
    ];
    let bios=read(Path::new("/sys/class/dmi/id"),"bios_version");
    mapped_83ru() && OC_BIOS.iter().any(|(k,versions)| *k==key && versions.contains(&bios.as_str()))
}

pub fn oc_layout()->bool {
    ["pbo_scalar","boost_mhz","curve_optimizer"].iter().any(|key|oc_allowed(key))
}

pub fn policy() -> serde_json::Value {
    let dmi = Path::new("/sys/class/dmi/id");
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
        "bios":read(dmi,"bios_version"),"persistent_firmware":verified_firmware(),
        "firmware_policy":{"aod_edit":verified_firmware(),"firmware_oc_layout":oc_layout(),
            "oc_fields":{"pbo_scalar":oc_allowed("pbo_scalar"),"boost_mhz":oc_allowed("boost_mhz"),
                "curve_optimizer":oc_allowed("curve_optimizer")},
            "bios_discovery_only":known && !oc_layout() && !verified_firmware(),
            "ryzen":crate::smu::advanced::inventory(),
            "display_override":verified_firmware(),"display":"gamezone_probe","logo":"efi_descriptor",
            "aod_restore":"matching_backup"},
        "keyboard_rgb_block":rgb_firmware_controlled(&info),
        "panel_od_restricted":requires_discovered_wmi() || overdrive_capability_untrusted(&info),
        "thermal_backend":if known && requires_discovered_wmi() {"NonGaming / kernel platform-profile"} else {"kernel platform-profile"},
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
        assert_eq!(count, 14);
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
        assert_eq!(series_of("Legion 5 15ARH05H", "82B1"), Series::LegionLegacy);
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
        assert_eq!(series_of("", "83q6xxxx"), Series::Legion5);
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
        assert_eq!(models.len(), 14);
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
        assert_eq!(all.len(), 14);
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
