# Centurion · Claude test devri sonucu · `32d9722`

**21 Aralık 2026 · `arabcian/centurion`**

## Test edilen uç

- Test edilen tam SHA: `32d9722d4746d0d67222aeea4d994a533c45571d`. Uzaktaki `main` ve `experimental` test başlarken bu commit'teydi.
- Devirdeki sekiz commit (`0e940bc`, `ade1dd9`, `e09babc`, `ab4ac6a`, `c033f65`, `dd79fa3`, `9e8b531`, `32d9722`) iki dalın geçmişinde de var (`git merge-base --is-ancestor`).
- Test sırasında, kullanıcının isteğiyle iki dal `8c8a691`'e ileri sarıldı. Bu commit, önceki Claude kabul raporunun (`59f8a11`) cherry-pick'idir ve yalnız `docs/` altına dosya ekler. Derlenen ve test edilen kaynak ağacı değişmedi, bu yüzden aşağıdaki sonuçlar `8c8a691` için de geçerli.
- Rapor commit'lenirken dallar `76df545`'e ilerlemişti. Araya giren `dc89e1b` (A15-19), `f1c1ec3` (A15-20) ve `76df545` (A15-15) bu turda **test edilmedi**.
- Tek checkout, tek Qt derleme dizini (`build-claude-acceptance`). ASan çalışması bu dizinden ayrı tutuldu; ayrıntı A15-11'de.

## Ortam

| | |
| --- | --- |
| İşletim sistemi | Ubuntu 24.04.5 LTS (bulut konteyneri, gerçek cihaz yok) |
| Derleyici | g++ 13.3.0, CMake 3.28.3, Ninja |
| Qt | 6.4.2 (Ubuntu paketleri; CMake alt sınırı 6.4). xkbcommon yok: klavye etiketleri US'e düşer, bu turu etkilemez. |
| Rust | rustc 1.97.0, cargo 1.97.0 |

## Ortak derleme ve testler

| Komut | Çıkış | Sonuç |
| --- | --- | --- |
| `cargo test --locked -p centurion-helpers --lib` | 0 | 752 geçti, 0 başarısız, 4 yok sayılan |
| `cargo test --locked -p centurion-helpers --bin centurion-calibrate` | 0 | 66 geçti, 0 başarısız, 9 yok sayılan |
| `cmake -S gui -B build-claude-acceptance -G Ninja -DCENTURION_BUILD_TESTS=ON` | 0 | |
| `cmake --build build-claude-acceptance --target centurion centurion-advanceddiagnostics-test centurion-autotunereport-test centurion-hometab-test centurion-gui-tests centurion-eventinfo-test` | 0 | 328 adım. 59 uyarı, hepsi GCC 13'ün `-Walloc-size-larger-than` uyarısı (`<new>` içinde, bu turun dosyaları dışında) |
| `QT_QPA_PLATFORM=offscreen ctest --test-dir build-claude-acceptance --output-on-failure -R '^(advanceddiagnostics\|autotunereport\|overviewrefresh\|int64spinbox\|eventinfo)$'` | 0 | 5/5 test geçti |

`--locked` derleme bu kez eksiksiz çalıştı. Kilitli `serde` sürümü (1.0.230) indirildi ve önbellek sürümüne düşülmedi.

Qt test programları kendi kontrol sayılarını yazdırmıyor; ilk başarısız kontrolde duruyorlar. Kaynaktaki `CHECK(` satırları şöyle: `overviewrefresh` (`hometab --overview`) 52, `advanceddiagnostics` 195, `int64spinbox` 60, `eventinfo` 58, `autotunereport` 19. Döngü içindeki kontroller birden çok kez çalışıyor.

Kabul derlemesi en sonda temiz kaynakla yeniden yapıldı ve ctest yine 5/5 geçti. Geçici test yamaları geri alındı; çalışma ağacı temiz.

## Madde sonuçları

| Madde | Durum | Gerekçe |
| --- | --- | --- |
| AT-A3 | **FAIL** | Bağımsız makinelerde güçlü etki tespiti 71 ve 181'de 0.859 (< 0.90). Yanlış alarm sınırları üç makinede de tutuyor. Ayrıntılar aşağıda. |
| A15-13 | **PASS** | `advanceddiagnostics` geçti. İlgisiz olay ile Taint D birlikte görünüyor. Oops+Taint D ve bad-page+Taint B tek Attention veriyor. Soft lockup Taint L'yi ikinci kez saymıyor. EPERM'de (`components_error`) taint bulgusu sürüyor. Tanınmayan bitler (20, 63) Bilinmiyor olarak görünüyor. |
| A15-14 | **PASS** | `advanceddiagnostics` şu durumların hepsinde Bilinmiyor veriyor: boş yanıt/zaman aşımı, EPERM, tümü okunamayan btrfs, karışık hacimler, eksik mount envanteri, eksik kmsg, hatalı mount kaydı, kısmi F2FS, bilinmeyen boş alan. Testte bulunmayan üç durumu geçici kontrolle doğruladım: doğrulanmış boş envanter **Info**, tam taramada %98 doluluk **Review**, tam taramada doğrulanmış hata **Attention** veriyor (`docs/qa/claude-32d9722/h05_extra.diff`). Tam temiz tarama testte OK. |
| A15-11 | **PASS** | `overviewrefresh` şunları kapsıyor ve geçti: hızlı kapat-aç sonrası eski yanıt, sırada veya çalışırken sayfayı yok etme, helper zaman aşımı, 20 ardışık refresh'in tek taramada birleşmesi. Testte olmayan `worstChanged` yeniden girişini geçici kontrollerle denedim (`docs/qa/claude-32d9722/overview_extra.diff`): slot içinden `refresh()`, slot içinden sayfayı silme, sırada iken silme. Hepsi geçti. Aynı test `-DCENTURION_SANITIZE=ON` (ASan+UBSan) derlemesinde, sızıntı denetimi açık ve kapalı iki çalıştırmada temiz çıktı. Uygulama kapanışı ayrı senaryo olarak koşulmadı. Kodda yanıt `QPointer` ve `helperContext_` ile bağlanıyor; ASan süreci QApplication yıkımında hata vermedi. |
| A15-10 | **PASS** | Eksik, 0, -1, 1000.5 ve gelecek zaman için düğme kapalı, `healthReviewUnavailable` gerekçesi görünür, ayar yazılmıyor. Geçerli değer kaydediliyor, yeni sayfada okunuyor. Daha yeni olay kartı düğmeyi yeniden açıyor. |
| A15-12 | **PASS** | Soğutma için eksik, 0 ve 1.5 değerleri Bilinmiyor; geçerli zaman tarih olarak görünüyor. Pil/SMART'ta eksik ve `2026-02-30` Bilinmiyor; açık `1970-01-01` tarih olarak görünüyor. Yedekte 0 gün, saat dilimli doğrulama, yalnız tarih ve geçersiz tarih ayrı kontrol ediliyor. **Not:** `2026-01-02T12:34:56+03:00` yerel saate çevrilmiyor; UTC'deki test makinesinde de `12:34` görünüyor. Gösterilen saat kaydın kendi saat dilimindeki saat. |
| A15-17 | **PASS** | `int64spinbox` geçti. Kapsadığı senaryolar: Qt yapıştırma (aralık dışında son geçerli değer kalıyor), negatif önek ara durumları, INT64_MIN/MAX ve taşma, bayt ve zaman ekleri, `fixup`. Geçerli birim dönüşümü (`16 GiB`) ve programatik `setValue` sınırlandırması sürüyor. |
| A15-18 | **FAIL** (dar kenar durumu) | Listelenen tüm senaryolar Qt ve Rust testlerinde geçti. Qt ile Rust'ı 20.000 rastgele os-release girdisiyle ayrıca karşılaştırdım. Girdilerin 43'ünde sonuç farklı, 4'ünde seçilen aile de farklı. Farkların hepsi aynı durumdan geliyor: dosya ters bölü ve CR ile bitiyor, ardından LF yok. Ayrıntı aşağıda. |

### AT-A3 simülasyonları

Beş komut da `cargo test --locked --release -p centurion-helpers --bin centurion-calibrate "calsim::<case>" -- --ignored --exact --nocapture` biçiminde çalıştı. Tohumlar, alfa, toleranslar ve baseline değiştirilmedi. `CENTURION_SIM_BASELINE=write` kullanılmadı.

| Test | Çıkış | Sonuç |
| --- | --- | --- |
| `seen_independent_holdout` | 101 | **FAIL**: "independent seen acceptance failed on machines [71, 181]" |
| `seen_test_rates` | 0 | geçti |
| `sim_regression` | 0 | geçti |
| `optimism_sim_regression` | 0 | geçti |
| `loso_against_loo` | 0 | geçti |

Bağımsız makineler (her biri 4 tohum). Bilinmiyor sonuçlar kaçan tespit olarak sayıldı:

| Makine | Güçlü etki tespiti | Gerçekçi senaryoda yanlış alarm | Saf gürültüde yanlış alarm | Durum |
| --- | --- | --- | --- | --- |
| 71 | 0.859 = 61/71, 4 Bilinmiyor | 0.028 = 2/72, 6 Bilinmiyor | 0.005 = 1/192, 145 Bilinmiyor | FAIL (tespit) |
| 113 | 0.925 = 99/107, 0 Bilinmiyor | 0.023 = 1/44, 2 Bilinmiyor | 0.005 = 1/192, 167 Bilinmiyor | PASS |
| 181 | 0.859 = 61/71, 3 Bilinmiyor | 0.047 = 3/64, 4 Bilinmiyor | 0.005 = 1/192, 121 Bilinmiyor | FAIL (tespit) |

Payları oran × payda hesabıyla yazdım; çıktı yalnız oranları veriyor.

Geliştirme makineleri (`seen_test_rates`, eski yöntem → yeni yöntem):

| Senaryo | Gürültüde yanlış alarm | Gerçekçi senaryoda yanlış alarm | Tespit |
| --- | --- | --- | --- |
| 7 | 0.007 → 0.014 | 0.000 → 0.024 | 0.811 → 0.906 (hedef 0.90) |
| 19 | 0.000 → 0.007 | 0.024 → 0.024 | 0.797 → 0.841 |
| 43 | 0.000 → 0.014 | 0.028 → 0.028 | 0.782 → 0.836 |

Kapsama ve regret (`sim_regression`):

| Senaryo | Hedef | Yanlış seçim | Regret | %90 kapsama | Yanlış görme |
| --- | --- | --- | --- | --- | --- |
| classic | powersave | 0.250 | 0.009 | 0.667 | 0.000 |
| classic | gaming | 0.167 | 0.120 | 0.667 | 0.000 |
| classic | throughput | 0.250 | 0.009 | 0.667 | 0.000 |
| classic | desktop | 0.187 | 0.048 | 0.667 | 0.000 |
| realistic | powersave | 0.021 | 0.010 | 0.833 | 0.024 |
| realistic | gaming | 0.069 | 0.111 | 0.833 | 0.024 |
| realistic | throughput | 0.076 | 0.062 | 0.833 | 0.024 |
| realistic | desktop | 0.118 | 0.104 | 0.833 | 0.024 |

İyimserlik (`optimism_sim_regression`): regret 12 satırın hiçbirinde artmadı. classic/gaming 0.1200 → 0.1100 (çıkarılan gerçek sonuçlar: 1 non-positive, 0 positive). Diğer satırlar değişmedi.

LOSO ve LOO karşılaştırması (`loso_against_loo`):

| Oturum sapması | LOO R² | LOO kapsama | LOSO R² | LOSO kapsama |
| --- | --- | --- | --- | --- |
| 0.03 | 0.76 | 0.94 | 0.55 | 0.96 |
| 0.10 | 0.83 | 0.95 | 0.30 | 0.72 |

AT-A3 açık kalıyor. Yanlış alarm hedefleri (≤ %5) üç bağımsız makinede de tutuyor. Tutmayan hedef, makine 71 ve 181'deki güçlü etki tespiti.

### A15-18: Qt/Rust ayrışması

- Girdi kümesi: `gen.py`, tohum 18. Anahtarlar `ID`, `ID_LIKE` ve `PRETTY_NAME` (önünde boşluk ve sekme olan biçimler dahil). Değerlerde tırnak, ters bölü, `$`, ters tırnak, `#`, CR ve CRLF var.
- Karşılaştırılanlar: Qt `distroprofile::familyOf` ve `osReleaseField` ile Rust `distro::family` ve `os_release_field`. Dört alan karşılaştırıldı: aile, `PRETTY_NAME`, `ID` ve `ID_LIKE`.
- Sonuç: 20.000 girdinin 19.957'sinde dört alan da aynı.
- Ayrışan 43 girdinin hepsi `\` + `\r` ile bitiyor ve sonda `\n` yok. Kümede bu biçimde biten 103 girdi var.
  - Qt sondaki CR'yi her zaman siliyor. Geriye kalan `\` kaçışsız ters bölü sayılıyor ve satır geçersiz oluyor.
  - Rust'ta `str::lines()` dosya sonundaki tek CR'yi silmiyor. `\` + CR kaçışlı bir CR sayılıyor ve satır geçerli oluyor.
- En küçük örnek: dosya içeriği `ID=Arch\` + CR, LF yok. Qt `""` (bilinmeyen aile), Rust `arch` döndürüyor.
- Gerçek bir os-release dosyasında bu biçim pek olası değil. Yine de iki taraf için "aynı aileyi seçmeli" kriterine karşı bir örnek oluşturuyor. Bu turda düzeltme yapılmadı.

Yeniden üretmek için `docs/qa/claude-32d9722/` içinde `gen.py` (girdi kümesi), `qtdiff.cpp` (Qt tarafı) ve `distro_dump.rs` (geçici Rust testi) var.

## Daha önce yazılmış kabul işleri

Bu turda gerçek cihaz yoktu. Bulut konteynerinde Lenovo donanımı, SMU, NVML, MSR, SCX ya da Plasma oturumu bulunmuyor.

| Paket | Durum | Gerekçe |
| --- | --- | --- |
| NEW-01 / FW-ZERO | **Bekliyor** | Devre göre ayrı tekrar derlemesi gerekmiyor. NEW-01'deki helper başarısızlığı ve boş tarama ayrımı ile FW-ZERO'nun cihazdan bağımsız kanıtı açık. |
| 48H-01 / 02 / 03 / 04 | **Bekliyor** | Gerçek fan, NVML ve Intel MSR gerekiyor. |
| 48H-05 / AT-C4 | **Bekliyor** | GUI/helper uçtan uca testi gerçek cihaz gerektiriyor. |
| 48H-06 / 07 / AT-E1 | **Bekliyor** | sched_ext ve gerçek oturum gerekiyor. |
| 48H-08 / 09 / 10 / 11 | **Bekliyor** | AC, fan, journald ve bootguard için cihaz gerekiyor. |
| SEC-01 / FW-01 | **Bekliyor** | Firmware yönlendirme ve yazma reddi cihaz ve kullanıcı onayı gerektiriyor. |
| SC-GAME / 30C/D / UI-REFRESH | **Bekliyor** | Plasma oturumu ve HiDPI ekran gerekiyor. |
| AT-C2 / LLT-04 / RY-05 / AT-A1 / AT-A2 / AT-OPTIMISM / AT-C3 / AT-C6 | **Bekliyor** | Gerçek imza, DMI, CO readback ve gerçek telemetri gerekiyor. AT-OPTIMISM'in simülasyon kısmı yukarıda geçti; gerçek veri kısmı açık. |
