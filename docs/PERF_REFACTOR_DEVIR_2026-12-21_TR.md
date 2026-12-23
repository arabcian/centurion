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
| 589827c | Ekran efektleri renk başına tek HSV dönüşümü yapıyor (Screen Edge karesi 63 → 31 µs, Screen 83 → 79 µs; golden hash aynı) |
| 4e7d85f | Portal hatası giderildi: açılışta (PIN girilemeden) iki bağlantıda `Register("centurion")`, cevaptan sonra (en çok 2 sn) dumpable kapanıyor (kullanıcı bu seçeneği seçti) |
| 81bb29b | Pencere küçültülmüşken Home okumaları ve ışık önizlemesinin renk çözümü duruyor; geri açılınca hemen güncelleniyor (`gui/src/onscreen.h`) |
| 92de0d8 | Ryzen Curve: CCD kartları Curve Optimizer sayfası ilk gösterildiğinde (ya da bir profil/sahne alanlara dokunduğunda) kuruluyor; arama için her slotun gizli bir çapası var. Konteynerde pencere kurulumu 1,10 → 0,77 milyar komut, 10 ekran görüntüsü piksel piksel aynı |

## Ölçümlerden öne çıkanlar

- 4. tur (cda8a21 ile ac54cd6 karşılaştırması): boşta CPU tepside %1,37 → %0,83, pencerede %2,27 → %1,60. 5. saniyedeki RSS tepside 161 → 135 MiB, pencerede 184 → 165 MiB.
- 3. tur: ilk çizim 444 → 394 ms.
- Son turun (5. tur) sonuçları ve ekran efektleri profili kullanıcının makinesinde, `~/centurion-perf-results/round5/summary.md` dosyasında.

## Son tur (5. tur): 6dc3be5 ile 614787d karşılaştırması

Medyan değerler. Her sürüm 3'er kez, dönüşümlü koşuldu. Bass-bloom açık, makine prizde ve low-power profilinde.

| ölçü | eski | yeni |
|---|---|---|
| ilk çizim, ms | 421 | 326 (-%23) |
| açılış, milyon döngü | 2708 | 1417 (-%48) |
| boşta CPU, pencere / tepsi | %2,33 / %1,43 | %1,43 / %0,73 |
| bellek 30. sn, pencere / tepsi, MiB | 267 / 249 | 153 / 135 |
| ana iş parçacığının uyanma sayısı (saniyede), pencere / tepsi | 94,7 / 91,6 | 82,7 / 78,3 |

Sekmeler (ilk ziyaret):
- 39 sekmenin toplamı 626 → 575 ms.
- Home 143 → 53 ms.
- Optimize 29 → 71 ms, Scenes 60 → 72 ms: bunlara bakılmalı.

Testler 153/152 geçti. Kalan `appearance-layout` (dışa aktarma penceresi, `days-visible.csv`) ac54cd6'da da kalıyor, yani yeni koddan gelmiyor gibi görünüyor; nedeni araştırılmadı.

## HATA: ekran efektleri ve genel kısayollar KDE Wayland'da çalışmıyor

**4e7d85f ile düzeltildi; kullanıcının makinesinde doğrulanmadı.** Aşağısı o günkü tespittir.

- Neden: `gui/src/main.cpp` içinde `prctl(PR_SET_DUMPABLE, 0)` çağrılıyor (ab6e6c4). Bu yüzden xdg-desktop-portal süreci tanıyamıyor ve isteği "Portal operation not allowed" hatasıyla reddediyor.
- Doğrulama: bu satır olmadan ekran efektleri çalıştı.
- Satır PIN'i bellek okumasına karşı koruyor, o yüzden düz silmek çözüm değil. Seçenekler:
  - dumpable'ı yalnızca PIN'in bellekte durduğu sürede kapatmak;
  - portal oturumunu dumpable kapatılmadan önce açmak;
  - PIN'i ayrı bir süreçte tutmak.
- Ekran efektleri profili (test kopyası, 30 sn):
  - Centurion %1,7-2,5 CPU kullanıyor.
  - Payların %40-51'i `lighting::screenFrame`'de (en çok QColor dönüşümleri), %16-27'si `QImage::scaled`'da.
  - Pencere küçültülmüşken de `QLabel::heightForWidth` (%8) ve `HomeTab::refreshLive` (%6) çalışıyor; bunlar da incelenmeli.
- Ham veriler kullanıcının makinesinde, `~/centurion-perf-results/round5/` klasöründe (`summary.md`, `screenprof.txt`).

## Ölçüm nasıl alınır

- Kullanıcının makinesinde: klon `~/centurion-perf`, sonuçlar `~/centurion-perf-results/roundN/`.
- `tools/perf-measure.sh <binary>` şunları ölçer: açılış, pencere, tepside boşta kalma, sekmelerin gezilmesi ve bellek.
- Önce `~/.config/centurion/gui.ini` yedeklenir, sonunda bayt bayt geri yüklenir. Işık modu değiştirilmez.
- `perf` bu makinede yalnızca `perf record --user-callchains --call-graph dwarf` ile çalışıyor.
- Ortam değişkenleri: `CENTURION_PERF_LOG`, `_TABS`, `_MEM`, `_WIDGETS`.
- Konteynerde: GUI `QT_QPA_PLATFORM=offscreen CENTURION_PGO_TRAIN=0` ile çalışır. Ölçüm callgrind ile, `MainWindow::MainWindow` ve `theme::applySheet` için `--toggle-collect` kullanılarak yapılır. Ekran görüntüsü için `CENTURION_SCREENSHOT` kullanılır.

## Açık maddeler

1. ~~Ekran efektleri~~: 589827c ve 81bb29b ile yapıldı. Kalan büyük pay `QImage::scaled` (PipeWire karesinin küçültülmesi); çıktıyı değiştirmeden ucuzlatılamaz. Kullanıcının makinesinde yeniden ölçülmeli.
2. Bass-bloom: konteynerde ölçüldü. Sessizken 120 lamba için kare ~10 µs, `contrast()` dönüşümü ~4 µs, `hypot` ~0,6 µs. Kazanç en çok ~%0,02 CPU; Qt sürümleri arasında bayt bayt aynı çıktıyı garanti etmek zor olduğu için yapılmadı.
3. `HealthTab` sayfalarının tembel kurulumu: iş mantığının arayüzden ayrılmasını gerektiriyor (büyük refactor), kullanıcı onayı bekleniyor.
4. ~~`RyzenTab`~~: 92de0d8 ile yapıldı (CCD kartları). Sayfanın geri kalanı (profil kutusu, tüm çekirdek ve izleme kutuları) hâlâ açılışta kuruluyor; bunlar küçük ve diğer sekmelerden de kullanılıyor.
5. Önceden var olan sorunlar:
   - Python testleri: konteynerde 69 testten 6'sı başarısız (advanced_17, gui_completion, health_catalog_redesign, health_ui, review_2026_12, six_features). Hepsi kaynakta artık olmayan dizgileri arayan eski statik testler; değişiklik öncesi `experimental`'da da başarısızlar.
   - Portal uyarısı 4e7d85f ile gitmeli; "pkexec destroyed" uyarısı konteynerde üretilemedi.
   - Rust gamemode testi konteynerde (20/20 geçti) `/tmp` altında dizin bırakmadı; kullanıcının makinesinde tekrar bakılmalı.
6. Kullanıcının makinesinde doğrulanacak: KDE Wayland'da ekran efektleri ve genel kısayollar (4e7d85f), küçültülmüş pencerede CPU (81bb29b).

Kural: her değişiklik davranışı değiştirmemeli, ctest (153/153) geçmeli. Görsel değişiklikler sekme ekran görüntüleriyle, ışık değişiklikleri golden hash ile doğrulanmalı.
