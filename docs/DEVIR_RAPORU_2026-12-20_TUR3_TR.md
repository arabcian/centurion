# Centurion — Tur 3 devir raporu (20 Aralık 2026)

Kaynak talimat: `EXPERIMENTAL_HANDOFF_2026-12-20_TUR2_TR.md` (origin/experimental). Açık maddeler kullanıcıya tek tek
"1 — Yap / 2 — Atla" olarak soruldu; yalnız onaylananlar kodlandı. Dal: `claude/practical-maxwell-5frx6j`,
PR: https://github.com/arabcian/centurion/pull/4. experimental ve main'e push yapılmadı (izin verilmedi), force push yok,
canlı sysfs/SMU/EC/SCX yazma ya da donanım/stres deneyi yok, güvenlik kapıları gevşetilmedi, sim baseline yeniden yazılmadı.

## 1. Commit zinciri (origin/experimental üstüne, eskiden yeniye)

| SHA | Madde | Özet | Kanıt |
|---|---|---|---|
| deea765 | Madde 1a | healthcenter: ASan altında tepe bellek denetimi atlanır | healthcenter testi ASan'da geçti |
| 0ad3191 | Madde 1b | calsim: güç bütçesi oturum medyanına göre merkezlenir (runner ile aynı) | regret tolerans içine döndü; ayrıntı commit mesajında |
| cd71b30 | AT-C6 | Kalibrasyon sekmesinde baseline drift ve oturum gürültüsü grafiği | Qt testleri |
| 2556fc0 | Arşiv | 332 arşiv satırının güncel koda göre yeniden sınıflanması | belge |
| 36e3bf7 | LLT-07 | Test komutlarında CENTURION_BUILD_TESTS | belge |
| d7823dc | WK-NET | Bağlantı günlüğü kuyruk sınırı ve aynı saniye sırası testleri | netpage (ASan) geçti |
| aed4e16 | WK-IO | Okunamayan imza / Health Center store durumları tek tek | calib load_ 7 test, healthcenter geçti |
| 624fa50 | HC-10 (+HC39 hata düzeltmesi) | HC39/HC41 CPU sıcaklığı kullandığını söyler; HC39 ambient kullanabilir (binsBetween `a`/`an`) | yeni test düzeltmesiz başarısız |
| b912e82 | HC-UI-03 | Her genel bakış kartı eski sonucu gösterdiğinde işaretlenir | hometab testi düzeltmesiz başarısız |
| 6039938 | HC-11 | HC21 okunamayan journal'dan "temiz OOM" demez | healthcenter |
| 0075cdc | Bölüm 5 | 100 GUI ID'nin kod/test taraması | belge |
| fe43543 | CAL-* | 20 CAL maddesi ve Bölüm 4 paketlerinin karşılaştırması | belge |
| 2749445 | DEAD | Kullanılmayan `sched_feature_state_for_test` silindi | clippy temiz, lib 728 geçti |
| b499da1 | AUDIT-15 | 25 görünüm/rapor dosyasının satır satır denetimi (21 bulgu) | `docs/AUDIT15_GORUNUM_DOSYALARI_2026-12-20_TR.md` |
| d863aa0 | A15-01 | GUI olay sınıflayıcısı F2FS hatalarını health.rs gibi tanır | eventinfo testi (olumlu/olumsuz) |
| 00ef781 | A15-02/03/04 | Boot Advisor, V/F eğrisi, cihaz bilgisi metinleri tr() içinde | tam CTest 152/152 |
| 567e720 | A15-05 | Art arda Reload'da yalnız en yeni yanıt | derleme (bu pencerenin birim testi yok) |
| eb166d3 | A15-06 | Boot Advisor seçimleri sekme dönüşünde korunur | derleme (test hedefi yok) |
| d5ecc43 | A15-07 | AER yeteneği yalnız `aer_dev_correctable` varsa | insight testleri |
| c580976 | A15-08 | SMT kardeşleri throttle sayacında bir kez sayılır | component/health/report testleri |
| be9a605 | A15-09 | Ölü değişken silindi | evidence/advanced testleri |
| d7b2632, f413540 | AT-A3 teşhis | `calsim::seen_dump` + `scripts/seen_rules.py` + rapor | `docs/AT-A3_SEEN_TESHIS_2026-12-20_TR.md` |
| c54c6e8 | AT-A3 (a) | SEEN_ALPHA %5 → %3; eski yöntem kıyası %5'te sabit | seen_test_rates geçti |
| 8bc18ee | AT-A3 (b) | sim_regression cover toleransı bir aralık adımı | sim_regression geçti |
| aa75a83 | AT-A3 (c) | Holdout makine 43 kalıcı seen koruması | seen_test_rates (7/19/43) geçti |

Atlanan: AT-C5 (Field A/B + MangoHud).

## 2. Son test durumu (bu konteyner)

- Qt: tam CTest 152/152 (Debug, ASan, `ASAN_OPTIONS=detect_leaks=0 QT_QPA_PLATFORM=offscreen`).
- Rust: helper lib 728, centurion-calibrate 66 geçti; clippy `--all-targets` uyarısız.
- Uzun simülasyonlar (release): `sim_regression`, `seen_test_rates`, `optimism_sim_regression`, `loso_against_loo` — 4/4 geçti.
  Debug derlemede çok daha uzun sürer; sayılar release ölçümüdür.
- Önceden var olan hata (bu turda değil, origin/experimental'da da var): `gui/tests/health_ui_static_test.py` —
  "older saved event days" ve "responsive overview" başarısız.
- Uzak CI bu dal için incelenmedi.

## 3. Açık kabul maddeleri

- AT-A3: ayrı senaryo 19'un seen tespiti 0,841 (< %90). α=0,03 tek noktalı bir geçiş penceresidir (0,02/0,04 düşer):
  model değişikliklerinde yeniden ölç. Cover 0,833 (baseline 0,917) fa20275 bütçe kovaryansından; kök neden bir aralık.
- AUDIT-15'in düzeltilmeyen bulguları (A15-10…A15-21): kayıtta, düşük önem.
- Donanım gerektiren kabuller değişmedi (handoff §8 küme 2, 3, 6, 7 ve HC/SC gerçek GUI kabulü): gerçek SCX/Polkit/restore,
  SMU/EC/NVIDIA/EFI, model matrisi.
- experimental ve main eşitliği: kullanıcı notuna göre experimental'ın main ile aynı tutulması isteniyor; şu an experimental
  main'in önünde. Bu turda dokunulmadı, ayrıca sorulmalı. Bu dalın experimental'a alınması da kullanıcı kararı (PR #4).

## 4. Sonnet'e çeviri devri (I18N)

Kullanıcı kararı: çeviriler bu turda yapılmadı, Sonnet'e bırakıldı.

- Sayım (`lupdate` bir kopya üzerinde, 20 Aralık, bu dalın son hâli): **531** `type="unfinished"` metin
  (önceki sayım 450; artış bu turdaki yeni/sarılan metinlerden: Boot Advisor açıklamaları ve bölüm başlıkları,
  V/F eğri eksenleri, cihaz bilgisi başlığı, HC-10 iki ayrıntı, HC-11 Unknown başlığı ve üç ayrıntısı, HC-UI-03
  "Not updated · result from %1").
- Yöntem:
  1. `/usr/lib/qt6/bin/lupdate -locations none gui/src -ts gui/i18n/centurion_tr.ts`
     (CMake: `qt_add_translations(centurion TS_FILES i18n/centurion_tr.ts …)`; uyarılar — "tr() cannot be called without
     context", "lacks Q_OBJECT" — önceden vardır ve bu turla ilgili değildir).
  2. Her `unfinished` girdiyi Türkçeye çevir; `type="unfinished"` özniteliğini kaldır.
  3. Yer tutucuları (`%1`, `%2`, `%n`), `&&`, `&` hızlandırıcılarını, HTML etiketlerini ve satır sonlarını koru.
  4. Teknik kimlikleri çevirme: çekirdek parametreleri (`preempt=full`, `amd_pstate=active` …), dosya yolları, komutlar
     (`grub-mkconfig`, `mdadm`), sürücü/modül adları, HC/H kodları, birimler (mV, MHz, °C).
  5. Doğrula: `ctest -R translation` ve TR arayüzde Boot Advisor, Kalibrasyon, Health sekmelerine göz at.
- Not: Cihaz bilgisi rapor gövdesi bilinçli olarak İngilizce bırakıldı (geliştiriciye gönderilen hata raporu metni).

## 5. Yeniden üretme

```
cmake --build build -j8 && (cd build && ASAN_OPTIONS=detect_leaks=0 QT_QPA_PLATFORM=offscreen ctest -j8)
cargo test -p centurion-helpers --locked --lib
cargo test -p centurion-helpers --locked --release --bin centurion-calibrate calsim::sim_regression -- --ignored --nocapture
cargo test -p centurion-helpers --locked --release --bin centurion-calibrate calsim::seen_test_rates -- --ignored --nocapture
CENTURION_SEEN_DUMP=/tmp/seen.jsonl cargo test -p centurion-helpers --locked --release --bin centurion-calibrate calsim::seen_dump -- --ignored --exact
python3 scripts/seen_rules.py /tmp/seen.jsonl
```
