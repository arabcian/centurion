# Centurion experimental — Tur 2 devir raporu (20 Aralık 2026)

## 1. Devralma talimatı

- Repo: [arabcian/centurion](https://github.com/arabcian/centurion), dal: [experimental](https://github.com/arabcian/centurion/tree/experimental).
- **Son kod SHA'sı:** [657b4122f3878ff220f626d679c058d1471fc916](https://github.com/arabcian/centurion/commit/657b4122f3878ff220f626d679c058d1471fc916). Bu raporun commit'i yalnızca dokümandır. Uzak ref'i yeniden doğrula; ilerlediyse farkı oku ve yeni değişiklikleri koru.
- Tam başlangıç envanteri: [EXPERIMENTAL_HANDOFF_2026-12-20_TR.md](EXPERIMENTAL_HANDOFF_2026-12-20_TR.md), 321 tarihsel takip satırı. Her satırı gerçek ve yeni bir hata sayma; üst/alt kapsamlar örtüşür.
- İlk turda dokuz ayrı ID onaylandı. Bu turda AT-E1 ve AT-C4 ayrıca onaylandı, AT-C2'nin eksik kısmı devam onayıyla ele alındı. **AT-C5 henüz onaylanmadı.** Kullanıcı devir istemiştir; yeni bir geliştirme başlatma.
- Her yeni özelliği **1 — Yap / 2 — Atla** olarak tek tek sun. Yeni kod için açık onay bekle. Her işlem sonunda SHA, test çıktısı, açık kabul ve sonraki öneriyi Türkçe raporla.
- Gerçek donanımda doğrulanmayan iş KOD / TEST olarak kalır. Fixture, simülasyon, derleme, tarihsel kayıt ve fiziksel readback farklı kanıt türleridir. Uygun cihaz ve açık izin olmadan canlı sysfs/SMU/EC/SCX yazma, yük/ısı/stabilite deneyi veya kurtarma çalıştırma. Recovery, readback, DMI, root/Polkit, allowlist, journal, uyuyan dGPU ve boot guard kapılarını zayıflatma.
- Uzak experimental'e normal fast-forward/lease kullan, force push yapma. main'e dokunma; başka dalları kullanıcı açıkça istemeden birleştirme.

## 2. Tur 2 commit zinciri (ilk devir sonrası, eskiden yeniye)

| Commit | Kapsam | Durum |
|---|---|---|
| [5dd9c0f](https://github.com/arabcian/centurion/commit/5dd9c0f5ea2a3798249492e9d1beb93264355b91) | Çakışan Calibration menü değişkeni ve onaylı kalibrasyon/telemetri kodunun strict Clippy düzeltmeleri. | Build / lint düzeltmesi |
| [216f3f4](https://github.com/arabcian/centurion/commit/216f3f4a4a9c55349fa562180d03bc8b93ce61ed) | Eş bağlamlı confirmation guard'da redundant closure borrow düzeltmesi. | Test geçti |
| [5c6af2d](https://github.com/arabcian/centurion/commit/5c6af2d849c6235b137f4c30d59db57aab5abf3d) | AT-E1: sched_ext scheduler/mod yaşam döngüsü, D-Bus ve doğrudan yol, recovery, fair-class dışlama. | KOD / TEST, fiziksel kabul açık |
| [76f0e45](https://github.com/arabcian/centurion/commit/76f0e45a83f79a64e3338dad7614ae3dffe39fa3) | AT-C2 devamı: read-only CLI JSON, LOSO/LOO, forest plot, Qt Calibration sekmesi. | KOD / TEST, gerçek signature açık |
| [657b412](https://github.com/arabcian/centurion/commit/657b4122f3878ff220f626d679c058d1471fc916) | AT-C4: bağımsız Verify, onaylı preset snapshot, run-ID stop, paired objective CI, geçmiş/sonuç kartı. | KOD / TEST, Polkit ve gerçek rollback açık |

İlk devir doküman commit'i [ba5bdca](https://github.com/arabcian/centurion/commit/ba5bdca8f9196f9d3e4fba02d67d4d413aa5d1f3), ilk onaylı kodun sonu [da4514e](https://github.com/arabcian/centurion/commit/da4514e34b602422ecfc5835575087f17e4063ea). AT-E1, AT-C2 ve AT-C4'ün tamamı doğrudan bu zincirdedir; bu turdaki değişikliklere ait ayrı bir bekleyen kod dalı yoktur.

## 3. Onaylı maddeler ve kalan fiziksel kabul

| ID | Commit | Yazılım kanıtı ve eksik kabul |
|---|---|---|
| AT-C2 | [7d61af7](https://github.com/arabcian/centurion/commit/7d61af7e311b53f66ec5c0b95e82308b1f175bee), [76f0e45](https://github.com/arabcian/centurion/commit/76f0e45a83f79a64e3338dad7614ae3dffe39fa3) | Format 10/11 viewer, read-only show/list JSON, LOSO/LOO, posterior forest plot, kalite, unsafe/soft-unsafe, ortam ve doğrulama geçmişi. Gerçek signature, masaüstü ve 3000+ gerçek tasarım satırı model-fit performansı açık. |
| LLT-04 | [3377e85](https://github.com/arabcian/centurion/commit/3377e8568eb4da5a75e3efb23785095216c36fb6) | DMI politika testleri geçti. Test ortamında read-only 83RU native DMI kabulü LegionPro7 gen10 olarak geçti; donanıma yazılmadı. 15ARH05H, farklı model/alias çelişkileri, gerçek HID/WMI ve write/readback matrisi açık. |
| RY-06 | [ce4726e](https://github.com/arabcian/centurion/commit/ce4726e685561579db77e5d8979fc363a837ba62) | Blind advanced trial rollback reddi. Gerçek canlı readback başarısızlığı, recovery marker, manual recovery, reboot ve başarısız readback'te yazmama açık. |
| RY-05 | [d54cadc](https://github.com/arabcian/centurion/commit/d54cadcd5078cb2dcd5a10f4a4b05c96ec4ff891) | CO sampled verification/possible clamp GUI logu. Gerçek SMU readback, clamp şüphesini kesin neden diye sunmama ve doğru sınıflandırma açık. |
| AT-A1 | [90e3513](https://github.com/arabcian/centurion/commit/90e351357cc92fa89a0caebbebe6ce09adba3cab) | CPU-only telemetri, nuisance weighting, runtel sayaç/delta/EWMA/missing testleri geçti. Gerçek cpuidle, efektif saat, throttling, RAPL, AC/batarya ve düşük güvenli fallback açık. |
| AT-A2 | [fa20275](https://github.com/arabcian/centurion/commit/fa2027585247582a83ac59ad2967805831bfdab5) | CPU power budget gate, model covariance ve optional budget geçmiş uyumluluğu. Gerçek PL1/STAPM, bounded cool wait, tahmin/regret ve enerji kabulü açık. |
| AT-A3 | [7b63ee7](https://github.com/arabcian/centurion/commit/7b63ee75d392a2e0d01f3b09b00883bd27a0e90a) | KISMİ: shrinkage-adjusted seen temel senaryo %86,3 → %94,1; ayrı senaryo %80,3 → %86,4. Ayrı senaryo %90 hedefinin altında. FPR ≤%5 (temel realistic %4,8; ayrı %2,4). Uzun sim_regression başarısız; aşağıya bak. |
| AT-OPTIMISM | [cf6efaa](https://github.com/arabcian/centurion/commit/cf6efaa416c8f39a0cb5cb872fd99309f8b1b984), [216f3f4](https://github.com/arabcian/centurion/commit/216f3f4a4a9c55349fa562180d03bc8b93ce61ed) | Eş kontekstli bağımsız confirmation geçmişi, max +0,50 SD karar koruması; ham tahmin değişmez. Classic Gaming regret 0,1200 → 0,1100; diğer simülasyonlarda değişmedi. Gerçek geçmiş, özel ağırlık/faz karışımı ve kapsama açık. |
| AT-C3 | [da4514e](https://github.com/arabcian/centurion/commit/da4514e34b602422ecfc5835575087f17e4063ea) | Ayrık supervisor, admin Polkit, root scene snapshot, session/phase/heartbeat, run-ID cancellation. Rust/Qt ve sahte child lifecycle geçti. Gerçek Polkit, kapat/aç, logout/shutdown, sahne/fan/sysfs restore/readback, stale worker ve failure recovery açık. |
| AT-E1 | [5c6af2d](https://github.com/arabcian/centurion/commit/5c6af2d849c6235b137f4c30d59db57aab5abf3d) | 8 SCX Rust fixture; tek journal scheduler+mod, allowlist, readback, recovery, EEVDF/BORE dışlama. Gerçek SCX kernel/loader ve doğrudan backend, tüm desteklenen modlar, loader restart, scene/game/reboot restore ve performans/stabilite açık. |
| AT-C4 | [657b412](https://github.com/arabcian/centurion/commit/657b4122f3878ff220f626d679c058d1471fc916) | C3 supervisor'ı Verify'a genişletir. Fixed 4 ABBA, nominal per-objective %95 CI, prediction comparison ve run-ID geçmişi; otomatik Apply yok. Rust/Qt, sahte detached child ve recovery fixture geçti. Gerçek Polkit/restore/readback/AC-batarya/masaüstü kabulü açık. |

Tabloda 11 ayrı ID vardır; AT-C2'nin iki commit'i tek ID'ye aittir. Fiziksel yazma kabulü tamamlanmış iş sayısı olarak raporlanmamalıdır.

## 4. Kritik teknik notlar

### AT-E1 — sched_ext

Ana modül `crates/centurion-helpers/src/scx.rs`; entegrasyon `tune.rs`, `tune-helper.rs`, defaults, autotune/kalibrasyon, stability/health, Qt navigation ve TR katalog. `sched.ext` ve `sched.ext_mode` tek journal anahtarında birleşir. Modlar: auto, gaming, powersave, lowlatency, server. Root sahibi güvenilir scx_loader D-Bus yolu tercih edilir; yoksa doğrulanmış doğrudan executable/args ve sahiplik kullanılır. D-Bus belirsizliği doğrudan fallback ile maskelenmez. Kernel state/ops/enable_seq ve mod readback gerekir. Güvenilir config/allowlist dışındaki argümanlar ve demo/chaos scheduler'ları kullanılmaz; SCX açıkken fair-class knob'ları çatışır. Eski yalnız scheduler adı taşıyan aktif journal'larda güvenli restore için yeterli bilgi yoksa işlem reddedilir; kör restore yapılmaz. Ayrıntı: ROADMAP-AUTOTUNE-KALAN.md E1 ek notları.

### AT-C2 — Calibration diagnostics

`centurion-calibrate --show --json` ve `--list --json` root gerektirmeyen, yazmayan komutlar; metin çıktısı korunur. `calibrate/report.rs` gerçek model fit, objective bazlı LOO/LOSO, %90 posterior aralık, seen z/threshold ve tarihsel kayıt üretir. GUI `calibrationreportpage.*` ağır işi asenkron yardımcı sürece bırakır; 16 MiB çıktı sınırı, timeout ve sayfalama vardır. 3500 satır metadata/1500 etki içeren sentetik Qt fixture gerçekten geçti fakat 3500 gerçek satırın model-fit CPU süresi ölçülmedi. Posterior aralık FPS ya da ABBA confidence interval değildir. Geçmiş 100 ve faza göre 2000 etki sınırları açık belirtilir; eski snapshot viewer tam kaydı korur. Gerçek CLI test ortamında signature owner/mode/type kontrolü nedeniyle okunmadı; bu kullanıcının dosyasının bozuk olduğunu kanıtlamaz. Plan metin/JSON eşdeğerliği ve unprivileged çağrı başarılı.

### AT-C4 — Verify

Ana dosyalar `caljob.rs`, `centurion-calibrate.rs`, `calibrate/report.rs`, `tune-helper.rs`, `optimizetab.cpp`, `calibrationjobstatus.h` ve `calibrationreportpage.*`. Admin helper `verify_now` yalnızca root-approved preset ile tam eşleşen değerleri, tanınan goal ve sonlu bounded weights kabul eder; `/run/centurion/verify-now-preset.json` run-ID ile yetkilendirilmiş snapshot'tır. Çalışan process sonradan değiştirilmiş preset dosyasına dönmez. İkinci çalışma, eski run-ID ile stop ve kalmış recovery journal reddedilir. GUI dört sabit ABBA bloğu (idle, IO yok, fan lock yok) çalıştırır. Desteklenmeyen ayarlar pass olamaz. `--verify-history --json` model fit yapmadan geçmişi döndürür; aynı kayıtlar show JSON'da bulunur. Objective mean/SE, tam blok sayısı, lower/upper ve level ayrı; sequential CLI için per-look düzeltmesi, eski kayıtlarda CI bilinmiyor. As predicted/SURPRISE yalnızca tam, restore edilmiş, aynı referans ve tüm değişiklikleri model kapsayan kanıtta gösterilir. Managed run ID ile eşleşme olmayan durumda eski sonucu yeni sonuç gibi sunma. `abverify` v3 Apply yetkilendirme kapısı (exact values, boot, age, live context, baseline ve pass) korunur. Başarı otomatik Apply değildir. C3 gerçek restore kabulü hâlâ önkoşul; sahte lifecycle fiziksel kanıt değildir.

## 5. Test kanıtı ve CI (devir anındaki gözlem)

Yerel Rust sayıları yalnızca helper lib + centurion-calibrate + tune-helper testlerinin son normal dağılımıdır; tüm workspace'in toplamı değildir. Alt subprocess test satırları tekrar sayılmadı.

| Tur | Helper lib | Calibrate | Tune-helper | Toplam | Not |
|---|---:|---:|---:|---:|---|
| AT-E1 | 726 | 59 | 24 | 809 | Hepsi başarılı; 11 ignored |
| AT-C2 | 726 | 63 | 24 | 813 | Hepsi başarılı; 11 ignored |
| AT-C4 | 727 | 66 | 24 | 817 | Hepsi başarılı; 11 ignored |

Yerel kısıtlı ağda cache'deki dependency sürümleriyle geçici offline lock kullanıldı, repo Cargo.lock geri kondu. Uzak CI gerçek `--locked` workspace ve all-targets Clippy sonuçları ayrı kanıttır.

| CI | Rust workspace --locked + Clippy -D warnings | cargo-deny | Qt GUI |
|---|---|---|---|
| [AT-E1, 50625813359](https://github.com/arabcian/centurion/actions/runs/50625813359) | Başarılı | Başarılı | Debug/ASan derlemesi başarılı, CTest adımı başarısız; sonraki statik testler atlandı |
| [AT-C2, 50629649777](https://github.com/arabcian/centurion/actions/runs/50629649777) | Başarılı | Başarılı | Çalışıyor |
| [AT-C4, 50631646257](https://github.com/arabcian/centurion/actions/runs/50631646257) | Başarılı | Başarılı | Çalışıyor |

Son yerel Qt Release uygulama derlemesi başarılı. AT-C4 hedefli CTest 4/4: calibration-report-page, navigation-targets, calibrationcoverage, calibrationjobstatus. Türkçe katalog 6/6, eski calibrationviewer 3/3, tur42 calibration safety ve ABBA native evidence testi geçti. AT-C4 read-only CLI komutu geçerli JSON ve doğru invalid-argument reddi üretti. Signature gerçek geçmişi sandbox ownership kontrolünde okunamadı. Sahte subprocess harness'ta başlatıcı çıkışı sonrası aynı run ID, immutable snapshot, ikinci calibration/verify reddi, stale stop reddi, restore öncesi stopping ve journal kaldığında recovery_required doğrulandı. Harness root/cihaz işlemlerini taklit etti; gerçek Polkit değildir.

**Açık yerel full CTest:** önceki tur 143/151 başarılı; 8 hata. appearance-layout (CSV dialog cevaplanmadı; C2'de tekrar gözlendi), healthcenter (Unix socket bind), notify/gamemodereply/notifyowner/notifyactivation/sensorclients/screenportal (sandbox D-Bus socket bind izni). Uzak E1 CTest'in hangi alt testte kaldığı bu gözlemle kesinleştirilmedi. CI GUI job loglarını incele; sandbox açıklamasını uzak hataya kanıt olmadan atfetme. Yeni tam yerel CTest seti C4 sonrasında yeniden koşturulmadı.

### Açık model kalite regresyonu — gözden kaçırma

İlk dokuz onaylı kodun uzun ignored simülasyon turu 3/4 geçti: `loso_against_loo`, `optimism_sim_regression`, `seen_test_rates` başarılı; **`sim_regression` başarısız** (900,61 s). Bu sonuç AT-E1 öncesine aittir; son kodda tekrar çalıştırılmadı ve düzelmiş varsayılmamalıdır.

| Gerçekçi senaryo metrikleri | Beklenen baseline | Ölçülen | Durum |
|---|---:|---:|---|
| cover90 | 0,917 | 0,818 | Düşüş 0,099 |
| false_seen | 0,000 | 0,048 | Artış 0,048 |
| Gaming regret | 0,110 | 0,146 | Artış 0,036 |

±0,03 toleransı aşıldı. Ayrı seen senaryosu %86,4 ile %90 hedefinin altında; temel senaryo geçiyor diye genelleme kabulü verme. `CENTURION_SIM_BASELINE=write` ile baseline'ı körlemesine değiştirme; farkın nedenini teşhis et, aynı tohumlarda ve ayrı holdout'ta gerçek kaliteyi ölç. Bu P0/P1 kalite kabul borcudur, yeni algoritma düzeltmesi için kullanıcının onayını al.

LOSO örneği: session_sd 0,03 → LOO R² 0,78 / cover 0,92; LOSO R² 0,63 / cover 0,96. session_sd 0,10 → LOO R² 0,84 / cover 0,94; LOSO R² 0,33 / cover 0,73. LOO'nun yeni oturuma genelleme kanıtı olmadığını koru.

## 6. Devralan model için yeniden üretilebilir yazılım testleri

Önce doğru SHA'yı checkout et. Normal testleri gerçek repo Cargo.lock ile çalıştır; bağlantı sorunu varsa açıkça not et ve kalıcı lock değişikliği yapma.

```bash
git ls-remote origin refs/heads/experimental
cargo test --workspace --locked
cargo clippy --workspace --all-targets --locked -- -D warnings
cargo test -p centurion-helpers --locked --lib scx::tests
cargo test -p centurion-helpers --locked --lib caljob::tests
cargo test -p centurion-helpers --locked --bin centurion-calibrate
cmake -S gui -B build -DCMAKE_BUILD_TYPE=Debug -DCENTURION_BUILD_TESTS=ON -DCENTURION_SANITIZE=ON -DCENTURION_LTO=OFF
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
ctest --test-dir build -R 'calibration-report-page|calibrationjobstatus|calibrationcoverage|navigation-targets' --output-on-failure
python3 gui/tests/translation_tr_test.py
python3 gui/tests/calibrationviewer_static_test.py
python3 gui/tests/tur42_calibration_safety_static_test.py
python3 gui/tests/abverify_native_test.py
# Uzun, CPU yoğun deterministik simülasyonlar; uygun test makinesinde ayrı ayrı:
cargo test -p centurion-helpers --locked --bin centurion-calibrate calsim::sim_regression -- --ignored --nocapture
cargo test -p centurion-helpers --locked --bin centurion-calibrate calsim::seen_test_rates -- --ignored --nocapture
cargo test -p centurion-helpers --locked --bin centurion-calibrate calsim::optimism_sim_regression -- --ignored --nocapture
cargo test -p centurion-helpers --locked --bin centurion-calibrate calsim::loso_against_loo -- --ignored --nocapture
# Root gerektirmeyen read-only CLI:
centurion-calibrate --show --json
centurion-calibrate --list --json
centurion-calibrate --verify-history --json
```

Gerçek donanım testlerinden önce uygun cihaz, kernel config, SCX desteği, boot/preset/scene durumları, recovery journal ve kullanıcı izni doğrulanmalı. Başlangıç/bitiriş readback kayıtları olmadan pass verme. Gerçek test failure'ında journali silme, körlemesine eski değeri yazma, sahte başarı üretme. Test makinesi ile kullanıcının günlük sistemini bir tutma.

## 7. Sonraki geliştirme (henüz onaysız)

**AT-C5 — Field A/B + MangoHud (P2)**

Kullanıcıya tek başına 1 — Yap / 2 — Atla olarak sunulacak. Henüz kodlanmayacak.

- Mevcut field.rs, centurion-gamemode, oyun A/B session kayıtları, GUI Import game CSV ve Calibration geçmişini güncel SHA'da yeniden oku; var olan mekanizmayı tekrar icat etme.
- A/B açık oyunlarda kullanıcının mevcut MangoHud ayarlarını ezmeden log autostart, uygun kullanıcı dizini, oyun/oturum bazında güvenli dosya kimliği ve doğru sahiplik. Uygun log yoksa eksik ölçüm; başarı uydurma.
- Yetki sınırları korunarak otomatik/öngörülebilir içe aktarım, duplicate import ve eşleşmeyen sahne/power/kernel/ölçüm koşulu reddi. Uyuyan GPU'yu sırf veri almak için uyandırma.
- Oyun başına eş A/B ölçümlerinden medyan, %1 low, frametime pacing ve uygun eşleştirilmiş CI; eksik örnekte bilinmiyor, FPS ile kalibrasyon utility birimlerini karıştırma. Karşılaştırma modeli yalnız uygun bağlamda, gerçek oyun verisi ve sentetik tahmin ayrı.
- Önce field.rs fixture/native Qt testi, sonra kullanıcı izinli gerçek oyun testi. Oyun başına birden fazla güvenilir A/B çifti, yeni/different context, MangoHud yapılandırması korunması, log import failure ve restore kabulü.
- Sonra ayrı onayla AT-C6 (baseline drift, medyan/robust SD, kalite/evidence_summary zaman grafikleri).

## 8. Kalan işlerin önceliklendirilmiş kümeleri

| Sıra | Kapsam | Öncelik / kabul |
|---|---|---|
| 1 | Son CI GUI sonucu; full build/CTest, sim_regression ve A3 holdout | P0/P1; önce mevcut hatayı doğrula, baseline'ı değiştirme; yeni düzeltmeye ayrı onay. |
| 2 | AT-E1, AT-C3/AT-C4 gerçek restorasyon ve kurtarma | P0; SCX kernel/loader/doğrudan backend, gerçek Polkit, AC/batarya, scene/game/reboot, cancellation/readback. |
| 3 | AT-C2 gerçek signature ve model süresi | P1; görünürlük, Wayland, 3000+ gerçek fit; eski format/missing field. |
| 4 | AT-C5, AT-C6 | P2; birer birer onay. AT-C5 sıradaki yeni özellik. |
| 5 | AT-A1/A2/A3, AT-OPTIMISM, AT-A8, AT-IO, AT-HW | P0/P1/P2; gerçek ölçüm, power budget, quality/regret ve IO bütçesi; simülasyon eşiği. |
| 6 | RY-01–08, CO-01, NV-01, FW-01/02, MEM-01 | P0/P1; gerçek SMU/EC/NVIDIA/EFI/SPD ve rollback; RY-04 stok ölçüm, RY-07/08 ayrı karar. |
| 7 | LLT-01–08, BOOT-NET | P0/P1/P2; model matrisi, HID/WMI/Fn ve OpenRC. |
| 8 | HC-01–11, HC-UI-*, HC-QA, HC-LIMIT-*, I18N | P0/P1/P2; no-wake, rapor, gerçek GUI, root sınırları, çeviri. |
| 9 | SC-LOG-01–03, SC-GAME, SC-PREVIEW, Scenes, WK-* | P0/P1/P2; async, restore, p50/p95, ASan ve görsel/hardware kabul. |
| 10 | GUI Tur43, 118 GUI ID, FIX-01–21, WANTED/BUILD; CAL/ LIGHT, PKG, AUDIT, DEAD | P0–P3; tam 321 satırlık arşivden yeniden sınıflandır, güvenlik sınırlarını hata sayma. |

İlk devirdeki eksiksiz tarihsel envanter korunmuştur. Önce güncel kodda karşılığı olan maddeleri kontrol et; donanım olmadan kapatılamayan kabulü açık bırak. Kullanıcı farklı bir kapsam seçerse ona uy.
