# NVIDIA Curve denetimi: test sonuçları (26 Aralık 2026)

Devir: `NVCURVE_AUDIT_CLAUDE_HANDOFF_TR.md` ve `NVCURVE_AUDIT_ROUND2_CLAUDE_TR.md`.
Taban: experimental `0fafa56` (PR #58, #59, #60 dahil). Donanım: yok. Gerçek GPU'ya hiçbir şey yazılmadı.
PR #58 sonrası kırmızı olan Rust testi ve clippy, PR #60 ile experimental'de düzeltildi.

## Çalıştırılanlar

- `cargo test --workspace --locked` ve `cargo clippy --workspace --all-targets --locked -- -D warnings`
- Uzun simülasyon: `cargo test --release -p nvcurve --lib any_driver -- --ignored`
- Qt: CI ayarlarıyla (Qt 6.4) derleme, tüm `ctest` ve CI'daki Python testleri. Daha yeni Qt ile derlenmedi.
- Bu çalışmayla eklenen testler: `crates/nvcurve/src/audit_tests.rs`, root helper `reserved_and_mismatched_profile_names`.
- Yeni kurallara uyarlanan fixture'lar: `gpucurve_test.cpp`, `uvplan_test.cpp`, `sceneengine_test.cpp`,
  `review_98a6bee_static_test.py`. `gpucurve_test.cpp` içindeki GUI Keep/Revert akışı testi kaldırıldı:
  yeni tasarım `/run/nvcurve-gui` altındaki root makbuzunu istiyor, test bunu sağlayamıyor. **Bu akış artık GUI testinde yok.**

## Bulgular (düzeltilmedi, koddan okundu)

1. **Test kanıtı çoğu kullanıcıda hiç sayılmıyor (NV-35).** `uvevidence.cpp` `mem_lock` boşsa kanıtı atıyor.
   Bu açılıştan beri VRAM kilidi yazılmadıysa (Reset All dahil) kayıt boştur; rozet ve planlayıcı GPU testlerini görmez.
2. **Aynı eğri geçmişte bölünüyor (NV-34).** Günlük parmak izi artık okunan frekansları da içeriyor
   (`ocjournal.rs`); bunlar sıcaklıkla değişir, aynı profil her uygulamada yeni satır olabilir.
   Ayrıca 8 KiB sınırına yakın; aşılırsa değerler günlüğe hiç yazılmaz.
   *1 ve 2 sonradan kodda düzeltildi: hiç yazılmamış VRAM kilidi "kilit yok" sayılır (başarısız yazım hâlâ bilinmiyor),
   parmak izi okunan frekansları içermez, sınır 16 KiB. Gerçek GPU'da denenmedi. Eski kayıtlar değişmez.*
3. **Eski indeksli açılış profili sessizce uygulanmıyor (NV-40).** Autoload hata verir ama GUI hâlâ ★ gösterir.
4. **NVIDIA sayfasında ölçümler (NV-25/26).** `runtime_status` olmayan masaüstünde veya iki NVIDIA kartta
   ölçüm hiç gösterilmez. Kart %0 kullanımdaysa ölçümler 10 saniyede bir yenilenir, Blackwell sıcaklık akışı durur.
   *İkinci kısım aynı gün düzeltildi: sayfa açıkken boştaki kart da normal aralıkla okunur; sürücü, sayfadan çıkınca veya
   pencere küçültülünce bırakılır.*
5. **Açılıştan sonra ilk Trial reddedilir.** Core cap kaydı yoksa önce Reset Curve istenir (bilinçli kural).
6. **Eski profiller test rozeti almaz.** `gpu_uuid` olmayan profil için yeniden kaydetmek gerekir.

## NV ID tablosu

PASS yalnızca adı yazılı test geçtiyse verildi; sahte sürücüdür, donanım kanıtı değildir.

| ID | Sonuç | Kanıt veya neden |
|---|---|---|
| 01 | NOT RUN | P0. Worker öldürme ve logout denenmedi |
| 02 | PASS | `sim_tests` taramaları (cap sırası) |
| 03 | PASS | `audit_tests::nv03_*` |
| 04 | BLOCKED | pkexec ve gerçek yetki süresi gerekiyor |
| 05 | PASS | `gpucurve`: başarısız yazımdan sonra Read olmadan ikinci Apply yok |
| 06 | NOT RUN | P0. PR #60'ın simülasyon testleri geçiyor; devirdeki tüm durumlar tek tek denetlenmedi |
| 07 | NOT RUN | |
| 08 | PASS | `sim_tests` (yazımdan sonra hata) |
| 09 | PASS | `audit_tests::nv09_*` (backend; GUI/CLI kaydetme denenmedi) |
| 10 | PASS | `audit_tests::nv10_*` |
| 11 | PASS | `audit_tests::nv11_*` (yalnız VRAM offset yolu) |
| 12 | PASS | `audit_tests::nv12_*`; sahne Reset'i VRAM offset'i de geri alıyor |
| 13 | NOT RUN | P0 |
| 14 | NOT RUN | |
| 15 | NOT RUN | |
| 16 | NOT RUN | |
| 17 | NOT RUN | |
| 18 | NOT RUN | |
| 19 | NOT RUN | |
| 20 | NOT RUN | |
| 21 | NOT RUN | |
| 22 | NOT RUN | |
| 23 | PASS | `audit_tests::nv23_*` (backend) |
| 24 | NOT RUN | |
| 25 | PASS | `gpucurve`: uyuyan karta sorgu yok. Bulgu 4 |
| 26 | NOT RUN | Gerçek hibrit cihaz gerekiyor |
| 27 | NOT RUN | |
| 28 | NOT RUN | Gerçek Blackwell gerekiyor |
| 29 | NOT RUN | |
| 30 | NOT RUN | |
| 31 | NOT RUN | |
| 32 | NOT RUN | |
| 33 | PASS | `gpucurve` rozet metinleri |
| 34 | PASS | `uvplan`, `ocjournal::tests::a_warmer_card_is_the_same_curve` (düzeltmeden sonra) |
| 35 | PASS | `uvplan`, `audit_tests::nv35_*` (düzeltmeden sonra) |
| 36 | PASS | `uvplan` |
| 37 | PASS | `uvplan`, `gpucurve`: zayıf geçiş karar vermiyor |
| 38 | NOT RUN | |
| 39 | NOT RUN | P0. Sahiplik koşulu yalnız statik testte |
| 40 | PASS | `audit_tests::nv40_nv46_*`. Bulgu 3 |
| 41 | NOT RUN | |
| 42 | NOT RUN | |
| 43 | PASS | `reserved_and_mismatched_profile_names` |
| 44 | PASS | aynı test |
| 45 | NOT RUN | Uyuyan GPU ertelemesi denenmedi |
| 46 | PASS | `audit_tests::nv40_nv46_*` (root olarak) |

Fiziksel deneme yapılmadı. P0 maddeleri (01, 06, 13, 39) doğrulanmış sayılmamalı.
