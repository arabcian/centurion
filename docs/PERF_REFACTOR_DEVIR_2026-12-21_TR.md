# Performans refactor'u: devir notu (2026-12-21)

Amaç: `experimental` dalında davranışı değiştirmeden açılış, bellek, CPU ve tepki süresini iyileştirmek ve kodu sadeleştirmek. Ölçümler kullanıcının makinesinde (Ryzen 9 9955HX3D, Qt 6.12, KDE Wayland) bass-bloom ışık modu açıkken alındı.

## Çalışma kuralları (kullanıcının kararları)

- Repo `arabcian/centurion`, dal `experimental`. Sonuçlar PR açılmadan doğrudan `experimental`'a pushlanır.
- Öncelik ölçüme göre belirlenir, ama hiçbir modül atlanmaz. Kullanıcıyla Türkçe yazışılır, maliyete duyarlıdır (kısa ve düşük efor tercih eder).
- Davranış değişmez. Görünür bir fark doğuracak değişiklik için önce kullanıcıya sorulur.
- Kullanıcının makinesinde:
  - sudo kullanılmaz, paket kurulmaz, sistem ayarı değiştirilmez;
  - açık bir Centurion öldürülmez, kullanıcıdan tepsiden kapatması istenir;
  - `~/centurion` klasörüne dokunulmaz;
  - makineden push yapılmaz.

## Yapılanlar (sırayla)

| commit | ne |
|---|---|
| 614787d, dd7dc0c, 5aa00bb | Ölçüm aracı: `gui/src/perfprobe.h` ve `tools/perf-measure.sh` |
| 57552d2 | Optimize sayfalarının satırları sayfa ilk gösterildiğinde kuruluyor |
| 69a776c | Uygulama ikonu renk çifti ve boyut başına bir kez çiziliyor |
| ad52fdb | Hiçbir yerden çağrılmayan üç fonksiyon silindi |
| 2363163, 91bbf15 | Ses efektlerinin kare hesabı ucuzladı, çıktı bayt bayt aynı (golden hash ile doğrulandı) |
| ac54cd6 | `theme::applySheet`: kendi stil sayfası olan üst widget'ların sayfaları, uygulama sayfası değişirken geçici olarak kaldırılıp geri konuyor; böylece her alt ağaç sabit sayıda kez stilleniyor |
| cda8a21 | Gizli Resource Reactive sayfası sensörleri sürekli okutmuyor (ölçülen en büyük boşta CPU kazancı) |
| c366567 | Aynı sayfanın 80 ms'lik önizleme zamanlayıcısı yalnızca sayfa açıkken çalışıyor |
| 6dc3be5 | SMU Telemetry ve Raw PM sayfaları ilk gösterimde kuruluyor (kullanıcı onayladı: döşeme genişlikleri artık gerçek yazı tipiyle ölçülüyor) |

## Ölçümlerden öne çıkanlar

- 4. tur (cda8a21 ile ac54cd6 karşılaştırması): boşta CPU tepside %1,37 → %0,83, pencerede %2,27 → %1,60. 5. saniyedeki RSS tepside 161 → 135 MiB, pencerede 184 → 165 MiB.
- 3. tur: ilk çizim 444 → 394 ms.
- Son turun (5. tur) sonuçları ve ekran efektleri profili kullanıcının makinesinde, `~/centurion-perf-results/round5/summary.md` dosyasında.

## Ölçüm nasıl alınır

- Kullanıcının makinesinde: klon `~/centurion-perf`, sonuçlar `~/centurion-perf-results/roundN/`.
- `tools/perf-measure.sh <binary>` şunları ölçer: açılış, pencere, tepside boşta kalma, sekmelerin gezilmesi ve bellek.
- Önce `~/.config/centurion/gui.ini` yedeklenir, sonunda bayt bayt geri yüklenir. Işık modu değiştirilmez.
- `perf` bu makinede yalnızca `perf record --user-callchains --call-graph dwarf` ile çalışıyor.
- Ortam değişkenleri: `CENTURION_PERF_LOG`, `_TABS`, `_MEM`, `_WIDGETS`.
- Konteynerde: GUI `QT_QPA_PLATFORM=offscreen CENTURION_PGO_TRAIN=0` ile çalışır. Ölçüm callgrind ile, `MainWindow::MainWindow` ve `theme::applySheet` için `--toggle-collect` kullanılarak yapılır. Ekran görüntüsü için `CENTURION_SCREENSHOT` kullanılır.

## Açık maddeler

1. Ekran efektleri (Screen, Screen Edge): 5. turun profiline bakılmalı, darboğaz varsa giderilmeli.
2. Boştaki yükün çoğu hâlâ bass-bloom'un 25 ms'lik karesi (`ReactiveLighting::renderAudio`), sessizken de çalışıyor. Davranış aynı kalacaksa geriye kalan seçenekler:
   - kontrast `hsv()` için `QColor` dönüşümü,
   - lamba başına `hypot` önbelleği.
3. `HealthTab` sayfaları (klog, curves, diagnostics, backup, battery) arka planda iş yapıyor, bu yüzden tembel kurulmaları için iş mantığının arayüzden ayrılması gerekir.
4. `RyzenTab`'in geri kalanı (Curve Optimizer sayfası, ccdCard'lar) açılışta kuruluyor.
5. Önceden var olan sorunlar:
   - 8 Python testi başarısız.
   - Açılışta uyarılar çıkıyor (pkexec destroyed, portal).
   - Rust gamemode testi `/tmp/centurion-<test>-<pid>` dizinleri bırakıyor.

Kural: her değişiklik davranışı değiştirmemeli, ctest (153/153) geçmeli. Görsel değişiklikler sekme ekran görüntüleriyle, ışık değişiklikleri golden hash ile doğrulanmalı.
