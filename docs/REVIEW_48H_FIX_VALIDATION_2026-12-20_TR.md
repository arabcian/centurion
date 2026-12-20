# Centurion experimental — 48 saatlik inceleme düzeltmeleri / Claude doğrulama raporu
20 Aralık 2026. Taban: 17f04b6 (experimental HEAD, `REVIEW_48H_FIX_HANDOFF_2026-12-20_TR.md`).
Ortam: Ubuntu 24.04 bulut kapsayıcısı, 4 çekirdek, Qt 6.4.2 (CI ile aynı paketler), GPU/SMU/MSR/EC/NVML/SCX yok.
Gerçek donanım testi yapılmadı. Root, canlı SMU/MSR/EC/NVML/SCX işlemi yapılmadı.

## Komutlar

| Komut | Sonuç |
|---|---|
| `cargo test --locked -p centurion-helpers -p nvcurve --no-fail-fast` | 1046 geçti, 0 başarısız (9efea57 ile birleştirildikten sonra; bu turda 6 yeni test) |
| `cargo clippy --locked -p centurion-helpers -p nvcurve --all-targets -- -D warnings` | temiz |
| `cmake -S gui -B build-review -G Ninja -DCENTURION_BUILD_TESTS=ON -DCENTURION_LTO=OFF` + build | ilk denemede **derlenmedi**, düzeltildi (aşağıda) |
| `QT_QPA_PLATFORM=offscreen ctest --test-dir build-review` | 152/152 geçti |
| CI'daki 44 Python GUI testi | 44/44 (biri madde 8'e göre güncellendi) |

Derleme hatası: `gui/src/optimizetab.cpp` `sameVerificationValues` içinde `const auto x = it.value(), y = b.value(...)`
Qt 6.4'te `QJsonValueConstRef` ve `QJsonValue` olarak farklı çıkarılıyordu. İkisi `const QJsonValue` yapıldı.

## Madde madde

| No | Test | Sonuç | Kapsam / eksik |
|---|---|---|---|
| 1 P1 | ctest `cooling` (`coolingpage_test.cpp`): 450 ms gecikmeli status + iptal; ardından yeni testler | pass | Eski status callback'i maksimum fan isteği yapmıyor (0), fanmax kaydı yok. Mutasyon kontrolü: status ve tick korumaları kaldırılınca test başarısız oluyor. |
| 2 P1 | `trial::tests::legacy_trial_without_power_mode_fails_closed` + mevcut `rollback_*` testleri | pass | Mod kaydı olmayan legacy trial hiç okuma/yazma yapmadan `conflict`. **Test edilmedi:** Performance→Custom mod değişimi, mod anahtar politikası, ilişkili limitler; politika canlı `calctx` okuyor, enjekte edilemiyor. |
| 3 P1 | `ops::reset_tests::partial_clock_offset_reset_is_never_unsupported` | pass | Yalnız özel "Not Supported" sonucu `unsupported`; "Not Supported" geçen karışık hata `failed`. **Test edilmedi:** `limits::reset_all_clock_offsets` P-state döngüsü (gerçek NVML handle, sahte yok). |
| 4 P1 | `intel_uv_search::tests::an_unreadable_offset_is_not_taken_as_another_writer` + mevcut `a_refused_return_is_reported_not_claimed` | pass | Unreadable → yazma yok, Err (recovery korunur); Different → NotOwner. **Test edilmedi:** `candidate_active` iki plane ayrı sahte, `run()` recovery/aynı boot akışı (MSR enjekte edilemiyor). |
| 5 P1 | `tune::tests::same_preset_values_matches_integer_json_and_string` | pass | 60/"60", Bool true/"1"/1, Choice; farklı değer, eksik/fazla anahtar, geçersiz tür, aralık dışı, bilinmeyen anahtar reddi. **Test edilmedi:** GUI `sameVerificationValues` birim testi ve uçtan uca Save→Approve→Verify→receipt→Apply. |
| 6 P2 | `autotune::tests::active_or_unknown_sched_ext_drops_fair_class_tuning` | pass | 4 hedef × disabled/active/unknown: fair-class anahtar yok, SCX önerilmiyor, `scx::conflict` geçiyor. Recovery, Profile'da "unknown" olarak görülür; bu canlı eşleme test edilmedi. |
| 7 P2 | `scx::tests::loader_receipt_only_from_a_verified_change_to_a_running_scheduler`, `scene_unwind_requires_centurion_ownership_of_loader_scheduler` (9efea57, ayrı iş) | pass | Loader sahipliği 9efea57'de makbuzla eklendi. **Test edilmedi:** `tune-helper apply_with` içindeki restore-before-write sırası (canlı SCX okuyor). |
| 8 P2 | `review_98a6bee_static_test.py` (güncellendi) | pass | Statik: catch-up yalnız debounce yolundan, okunamayan örnek pending'i silmiyor. **Test edilmedi:** sahte saatle davranış senaryoları (CO engeli, AC darbesi, flap breaker). |
| 9 P2 | `cooling::tests::fan_peaks_need_every_baseline_fan_at_reference_speed`; ctest `cooling` (hedef kaybı, sensör değişimi) | pass | 4000/0 taban reddi, 4000/4000 → 4100/0 uyarı (%100 düşüş), NaN/negatif reddi; GUI'de maksimum hedef kaybı ve sensör sayısı değişince kayıt yok. `centurion-cooltest fanmax` ikili yolu doğrudan test edilmedi. |
| 10 P2 | — | test yok | Yalnız derleme. Sahte journalctl senaryoları (exit 1, timeout, >1 MiB) yazılmadı. |
| 11 P2 | — | test yok | `ryzen-co finish` root/unlock gerektiriyor; yalnız derleme. Crash pencereleri incelenmedi. |
| 12 CI | `doc_consistency` | pass | |
| 13 CI | ctest `calibration-report-page`, `console_watch_static_test.py` | pass | Büyük JSON limit testi mevcut test kapsamında. |

## Açık konular
- SCX loader geçişi: 9efea57 Centurion'a ait loader zamanlayıcısı için makbuz ekledi; makbuz yoksa loader fail-closed.
- Legacy Ryzen journal: mod bağı olmadığı için rollback yazması reddedilir (testle doğrulandı); yeniden başlatma gerekir.
- 2, 3, 4, 8, 10, 11 için tam kabul senaryoları enjeksiyon noktası gerektiriyor; bu turda kod yapısı değiştirilmedi.
- Hiçbir madde gerçek donanımda doğrulanmadı.
