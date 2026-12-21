# Centurion experimental · Claude test devri sonuçları

**21 Aralık 2026 · `arabcian/centurion` · test edilen SHA `e09babc370bb62bafa32c18299cae270b06ae8cc`**

Uzak `experimental` dalı test başında ve sonunda `e09babc` idi (ilerleme yok, fark incelemesi gerekmedi).
Üç madde aynı checkout'ta (ayrık worktree, detached `e09babc`) ve aynı derleme dizininde (`build-claude-acceptance`) doğrulandı.
Çalıştırma sonunda worktree'de izlenen dosya değişmedi; `CENTURION_SIM_BASELINE=write` kullanılmadı, `SEEN_ALPHA`, tohumlar, tolerans ve baseline dokunulmadı.

## Ortam

| Öğe | Değer |
| --- | --- |
| Makine | Claude Code bulut container'ı, Ubuntu 24.04, Linux 6.18, 4 çekirdek, root, DMI yok (Lenovo değil) |
| Rust | rustc / cargo 1.97.0 |
| Qt | 6.4.2 (apt: qt6-base-dev, qt6-svg-dev, qt6-tools-dev, qt6-l10n-tools) |
| CMake / Ninja | 3.28.3 / ninja (Ubuntu paketi) |
| Bağımlılıklar | `--locked` ile crates.io'dan indirildi; kilitli `serde 1.0.230` bu kez mevcuttu, eksik bağımlılık yok |

## Komutlar

| # | Komut | Sonuç |
| --- | --- | --- |
| 1 | `cargo test --locked -p centurion-helpers --lib` | PASS · 751 geçti, 0 kaldı, 4 ignored |
| 2 | `cargo test --locked -p centurion-helpers --bin centurion-calibrate` | PASS · 66 geçti, 0 kaldı, 9 ignored |
| 3 | `… --release … calsim::seen_independent_holdout -- --ignored --exact --nocapture` | **FAIL** · 341.6 s, "independent seen acceptance failed on machines [71, 181]" |
| 4 | `… calsim::seen_test_rates …` | PASS · 150.0 s |
| 5 | `… calsim::sim_regression …` | PASS · 29.8 s |
| 6 | `… calsim::optimism_sim_regression …` | PASS · 65.4 s |
| 7 | `… calsim::loso_against_loo …` | PASS · 20.7 s |
| 8 | `cmake -S gui -B build-claude-acceptance -G Ninja -DCENTURION_BUILD_TESTS=ON` | PASS |
| 9 | `cmake --build build-claude-acceptance --target centurion centurion-advanceddiagnostics-test centurion-autotunereport-test` | PASS · yalnızca GCC 13 `operator new[]` uyarı notu |
| 10 | `ctest --test-dir build-claude-acceptance --output-on-failure -R '^(advanceddiagnostics\|autotunereport)$'` | PASS · 2/2 |

## AT-A3 · Autotune bağlam ve hedefe göre karşıtlık varyansı — **AÇIK (FAIL)**

Bağımsız kabul (`seen_independent_holdout`, senaryo başına 4 sabit tohum). Güçlü etki grubunda Bilinmiyor kaçan tespit sayılır.

| Makine | Saf gürültü yanlış alarm | Gerçekçi yanlış alarm | Güçlü etki tespiti | Hedef |
| --- | --- | --- | --- | --- |
| 71 | 0.005 · payda 192 null, 145 bilinmiyor | 0.028 · payda 72 null, 6 bilinmiyor | **0.859** · payda 71 güçlü, 4 bilinmiyor | **FAIL** (tespit < 0.90) |
| 113 | 0.005 · payda 192 null, 167 bilinmiyor | 0.023 · payda 44 null, 2 bilinmiyor | 0.925 · payda 107 güçlü, 0 bilinmiyor | PASS |
| 181 | 0.005 · payda 192 null, 121 bilinmiyor | 0.047 · payda 64 null, 4 bilinmiyor | **0.859** · payda 71 güçlü, 3 bilinmiyor | **FAIL** (tespit < 0.90) |

- Yanlış alarm ölçütü (≤ %5) üç makinede de tutuyor; 181 gerçekçi senaryoda sınıra yakın (0.047).
- Tespit ölçütü (≥ %90) 71 ve 181'de tutmuyor. 0.859 × 71 ≈ 61 tespit, yani 10 kaçan; bunların 4'ü (71) / 3'ü (181) Bilinmiyor kararı.
- Saf gürültüde null kararlarının büyük bölümü Bilinmiyor (145, 167, 121 / 192). Yanlış alarmı düşük tutan şey büyük ölçüde zayıf kanıtın `unknown` taşınması.

Ek kontroller (hepsi PASS, ölçüt değil bilgi):

- **Geçmiş senaryo** (`seen_test_rates`, önce → sonra): senaryo 7 gürültü 0.007 → 0.014, gerçekçi 0.000 → 0.024, tespit 0.811 → 0.906; senaryo 19 gürültü 0.000 → 0.007, gerçekçi 0.024 → 0.024, tespit 0.797 → 0.841; senaryo 43 gürültü 0.000 → 0.014, gerçekçi 0.028 → 0.028, tespit 0.782 → 0.836. Geçmiş senaryolarda da tespit yalnız 7'de %90'ı geçiyor.
- **Kapsama / regret** (`sim_regression`): classic cover90 0.667, regret 0.009 (powersave) · 0.120 (gaming) · 0.009 (throughput) · 0.048 (desktop), yanlış seen 0.000; realistic cover90 0.833, regret 0.010 · 0.111 · 0.062 · 0.104, yanlış seen 0.024. Baseline toleransı içinde.
- **İyimserlik** (`optimism_sim_regression`, ek düzeltme 0.50): yalnız classic gaming'de regret 0.1200 → 0.1100 ve 1 gerçekten pozitif olmayan seçim kaldırıldı; diğer 11 satırda değişiklik yok; gerçekten pozitif bir seçim hiç kaldırılmadı.
- **LOSO vs LOO** (`loso_against_loo`): oturum sd 0.03 → LOO R² 0.76 kapsama 0.94 · LOSO R² 0.55 kapsama 0.96; oturum sd 0.10 → LOO R² 0.83 kapsama 0.95 · LOSO R² 0.30 kapsama **0.72**. Büyük oturum ofsetinde LOSO kapsaması nominal 0.90'ın altına düşüyor (test yalnız sonluluğu doğruluyor).

Kullanıcıya yansıyan sonuç: Autotune raporu (autotunereport testi PASS) bilinmeyen kararları ayrı gösteriyor; ancak simülasyon, bağımsız makinelerin üçte ikisinde gerçek güçlü etkilerin ~%14'ünün kaçırıldığını gösteriyor. Madde açık kalıyor.

## A15-13 · H19 taint tekilleştirmesi — **PASS (birim/yazılım düzeyi)**

`advanceddiagnostics` testindeki A15-13 kontrolleri geçti; her kabul maddesi testte birebir var:

| Kabul maddesi | Test kontrolü | Sonuç |
| --- | --- | --- |
| Kernel uyarısı + taint D → D görünür | `has(kernel(warn, {1<<7}), Review, "Taint D")` | PASS |
| RCU takılması + taint L → L görünür | `rcu_preempt detected stalls` + bit 14 → "Taint L" | PASS |
| Oops + D tekilleşir | 2 oops + D|M → 1 Attention, "Taint D" yok, "Taint M" var | PASS |
| Soft lockup + L tekilleşir | `watchdog: BUG: soft lockup` + bit 14 → "Taint L" yok | PASS |
| Bad page + B tekilleşir | `BUG: Bad page map` + B|D → 1 Attention ("bad memory page"), D ayrı kalır | PASS |
| EPERM'de taint görünür | `components_error = EPERM` + D → "Taint D" | PASS |
| Bit 20 ve 63 → üst sonuç Bilinmiyor | verdict == Unknown, bulgu "20, 63" | PASS |

Not: commit kabul listesinde olmayan taint bit 19 (`J`, fwctl) tanımı da ekliyor. Gerçek bir taint'li çekirdekte (D/L/B) doğrulanmadı; container çekirdeği taint'siz.

## A15-14 · H05 kapsama doğrulaması — **Yazılım PASS · donanım kontrolü AÇIK**

Birim testi (`advanceddiagnostics`, Rust `mount_inventory_marks_unreadable_malformed_and_truncated_input`) geçti.
Repo testinde birebir olmayan ölçütler için aynı derleme nesnelerine bağlanan ek kontrol yazıldı
(`docs/qa/claude-e09babc/h05_extra.cpp`, 16/16 PASS):

| Kabul maddesi | Sonuç |
| --- | --- |
| Temiz + okunamayan birim birlikte → Bilinmiyor, OK bulgusu yok | PASS (repo testi + ek) |
| Tam kaynak + temiz birim → OK | PASS |
| Doğrulanmış hata → Attention | PASS |
| Doluluk (%98) → Review | PASS |
| Tam ve gerçekten boş envanter → Info | PASS (yalnız ek kontrolde) |
| Eksik mount listesi (`fs_mounts_complete` yok / `fs_mounts` yok) → OK yok | PASS |
| EPERM ve zaman aşımı (boş yanıt) → Bilinmiyor | PASS |
| Kısmi btrfs sayaçları (`stats_complete=0`) → Bilinmiyor; tam sayaçlarla OK | PASS |
| Eksik F2FS bayrağı (`sb_status` yok) → Bilinmiyor | PASS |
| Yeniden bağlanmış yolun üst dizini → boş alan bilinmiyor, OK yok | PASS (ek kontrol: mount noktası olmayan gerçek dizinde `QStorageInfo.rootPath` farklı → `total = -1`, verdict ≠ OK; kontrol olarak `/` gerçek boyutu okuyor) |

### Gerçek sistem kontrolü

- `health-reader` (aynı checkout, `cargo build --locked`) bu container'da `{"op":"diagnostics"}` için `unsupported machine (no DMI information)` ile çıkıyor; GUI `centurion` de desteklenmeyen makinede açılmıyor. **GUI + health-reader ile gerçek sistem kontrolü yapılamadı.**
- Yerine aynı kaynaktan `health_diagnostics::report()` salt-okuma çağrıldı ve çıktı GUI'nin `fsVolumes` + `fsGuard` koduna verildi (`docs/qa/claude-e09babc/h05_real.cpp`). Onarım/yeniden bağlama yapılmadı.
  - Gerçek çekirdek: `fs_mounts_complete = true`, `fs_log_complete = true` (`more=false, lost=0, overrun=false`), 6 disk birimi (ext4 + squashfs).
  - Normal durum: üst sonuç **OK** ("No file system flag or logged error"); ext4 satırları OK, squashfs satırları Info ("not kept (kernel log only)").
  - Yetkisiz kaynak (EPERM yanıtı simüle edildi; container root olduğu için gerçek EPERM üretilemedi): **Bilinmiyor**, "Disk mount inventory unavailable or incomplete" ve "file system log coverage is incomplete".
  - Kısmi kaynak (`fs_log_complete=false`): **Bilinmiyor**, "Verification incomplete for 3 of 6 volume(s)"; ext4 satırları OK kalırken squashfs satırları ayrı Bilinmiyor ("requires a complete kernel log check").
  - Doğrulanmış hata: container'da hatalı birim yok; yalnız birim testinde görüldü.
- Gözlem (risk): `fs_log_complete`, `/dev/kmsg` tamponu açılıştan beri döndüyse (`lost > 0`) veya olay sayfası dolduysa (`more = true`) false olur. Uzun açık kalan ve günlüğü yoğun bir sistemde H05 üst sonucu bu nedenle kalıcı olarak Bilinmiyor görünebilir. Tasarımla tutarlı ama kullanıcının makinesinde görülmeli.

Madde, kullanıcının Legion donanımında (btrfs/F2FS birimleri, gerçek EPERM) GUI + aynı derlemeden health-reader ile kontrol edilene kadar açık.

## Önceki maddeler

NEW-01 ve FW-ZERO için bu turda ayrı geçiş yapılmadı (planlanmamıştı). Ancak `--lib` (751) testleri bu kez kilitli bağımlılıklarla ve tam checkout'ta geçti. NEW-02 atlandı; A15-11 onay bekliyor.

## Özet

| Madde | Durum |
| --- | --- |
| AT-A3 | **AÇIK · FAIL** — tespit 71: 0.859, 181: 0.859 (< 0.90); yanlış alarm her yerde ≤ 0.047 |
| A15-13 | PASS (birim testi); gerçek taint'li çekirdekte görülmedi |
| A15-14 | Yazılım PASS; **donanım kontrolü AÇIK** (container desteklenmeyen makine) |
