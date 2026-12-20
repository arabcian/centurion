# Centurion experimental — 48 saatlik inceleme düzeltmeleri / Claude test devri
20 Aralık 2026. Taban: aea314f239a9a61157311c804c1937cc28e3b63b.
Kaynak: Centurion-experimental-48saat-inceleme-aea314f(1).md (13 bulgu).
Bu değişiklikler kod incelemesiyle hazırlandı. Kullanıcı talebiyle derleme, lint, birim/regresyon, CI sonuçlarının değerlendirilmesi ve donanım testleri Claude'a bırakıldı. Hiçbir testin geçtiği veya gerçek cihazda doğrulandığı iddia edilmiyor.

| No | Kod değişikliği | Claude kabul senaryosu |
|---|---|---|
| 1 P1 | CoolingPage fanRun kimliği; iptal, yeniden başlatma, geç gelen status/RPM ve verdict cevapları ayrıldı. | 450 ms gecikmeli status, iptal, yeni test; eski callback'in maksimum fan talebi ve UI etkisi 0. |
| 2 P1 | Ryzen rollback her yazma öncesinde ve doğrulamada kayıtlı moda, mod anahtar politikasına ve ilişkili limitlere bakar; belirsizlikte journal tutulur. | Performance PPT 75→70, live 72, Custom; sıfır yazma, recovery. Zaman aşımı, manuel revert, kısmi grup; doğru modda başarılı rollback. Eski mod bilgisi olmayan trial fail-closed. |
| 3 P1 | NVML reset P-state ve alan bazlı read/write/readback hatalarını toplar; yalnız bütün okumalar gerçekten desteklenmiyorsa özel unsupported sonucu. | P2 core unsupported + P0 memory mismatch 400 MHz → başarısız; yalnız desteklenmeyen, tüm zero, legacy read EIO, enumeration failure, mixed başarı. |
| 4 P1 | Intel UV ownership: Different/Unreadable ayrımı; aday ve good recovery ile korunur; yeniden çalıştırmada aynı boot ve sahiplik kanıtı şart. | MSR EIO, mailbox status, dış yazar, failed write, iyi değer zaten etkin, recovery'de dış yazar, yeni boot ve fresh start. İki plane'i ayrı sahtele. |
| 5 P1 | Rust same_preset_values, GUI Verify ve receipt eşleştirmesi: tamsayı JSON ile onaylı string eşdeğer; root planı ve mevcut korumalar değişmedi. | 60 ve "60" Save→Approve→Verify→receipt→Apply; 61, silinen/fazla anahtar, invalid tür, son negatif receipt, değişen cihaz/plan reddi. Bool ve Choice çeşitleri. |
| 6 P2 | LIVE_KEYS sched.ext; aktif veya recovery/unknown durumda fair-class öneriler elenir. | Dört hedef × disabled/active/unknown/recovery; SCX otomatik önerilmemeli, plan conflict denetiminden geçmeli. |
| 7 P2 | Scene replace için yalnız doğrulanmış doğrudan Centurion-owned scheduler ve kayıtlı disabled baseline özel geçişi; restore tamamlanmadan fair write yok. | A=owned SCX, B=EEVDF; restore before write; dış sahip, active original, recovery, game session, restore error/mismatch reddi. Loader sahipliği tamamlandı: Centurion'un doğrulanmış loader geçişi `/run/centurion/scx-loader-owned.json` makbuzu yazar (spec, loader unique bus adı, enable_seq); unwind yalnız üçü de güncel gözlemle eşleşirse açılır. Dış başlatma, mod/scheduler değişimi (seq ilerler), loader yeniden başlatma (yeni bus adı) fail-closed. Testler: `scx::tests::scene_unwind_requires_centurion_ownership_of_loader_scheduler`, `scx::tests::loader_receipt_only_from_a_verified_change_to_a_running_scheduler`. Gerçek scx_loader ile donanım testi yapılmadı. |
| 8 P2 | Source catch-up normal debounce; unreadable örnek pending'i silmez, flap sayımı korunur. | Sahte saat: CO engeli kalkınca unknown, AC kısa darbesi, 4 s battery, 2 s AC, manual pick, paused, busy/orphan, flap breaker. |
| 9 P2 | Her baseline fan en az MIN_FAN_RPM; sensör kimliği ve sayısı sabit; azami hedef kaybı geçersiz; geçerli referansta 0 rpm gerçek düşüş. | 4000/0 → baseline reddi; 4000/4000 sonrası 4100/0 → uyarı; eksik/değişen sensor veya max hedef kaybında store yok. |
| 10 P2 | HC21 journal komut sonucu ve kesilme bilgisi metinden ayrı tutulur; başarısız/eksik okuma Unknown. | Sahte journalctl: başarılı boş, exit 1, timeout, >1 MiB, OOM kaydı; kernel ve earlyoom fallback bağımsız. |
| 11 P2 | Onay talebi trial'ın verified hedeflerine bağlı ve sadece bootguard/trial kapanışı başarılı olduktan sonra yayınlanıyor; eski onay korunur. Commit edilmiş Keep sonrası approval yazma hatası ayrı GUI uyarısı. | Mode change, expiry, bootguard failure, clear failure, approval I/O failure. Son senaryoda session kept, yeni grant yok; daha önceki grant korunmalı. Crash pencerelerini incele. |
| 12 CI | AUTOTUNE.md α=.03; 2.17/3.11; B1 tarihsel .05 olarak işaretli. | doc_consistency. |
| 13 CI | CalibrationReportPage QProcess consolelog::watch ve standalone test link dependency. | Console static, calibration report Qt; büyük JSON limit ve tam parse, capped log. |

## Claude talimatı
Önce git fetch ve experimental HEAD doğrula; bu dosyayı içeren commit'ten sonra gelen değişiklikleri koru. Her bulgu için regresyon testlerini ekle ve çalıştır. Kodun derlendiğini varsayma; varsa build/Clippy/Qt hatalarını düzelt. Gerçek donanım testi için önce kullanıcı onayı, güvenli kurulum ve geri dönüş yolu; sahte donanım testlerinde root veya canlı SMU/MSR/EC/NVML/SCX işlemi yapma.

```bash
cargo test --locked -p centurion-helpers -p nvcurve --no-fail-fast
cargo clippy --locked -p centurion-helpers -p nvcurve --all-targets -- -D warnings
python3 gui/tests/console_watch_static_test.py
python3 gui/tests/translation_tr_test.py
cmake -S gui -B build-review -G Ninja -DCENTURION_BUILD_TESTS=ON -DCENTURION_LTO=OFF
cmake --build build-review --parallel 4
QT_QPA_PLATFORM=offscreen ctest --test-dir build-review --output-on-failure
```

Raporla: her madde için test adı, pass/fail/skip, commit, fixture ve gerçek donanım durumu. SCX loader geçişi, legacy Ryzen journal (mod bağı olmadığı için rollback yazması reddedilir) ve ortamdaki donanım sınırlarını açıkça belirt. Başarısız doğrulamayı tamamlandı sayma.
