# Overview düzeltmeleri — Claude QA ve kalan iş devri
**Tarih:** 26 Aralık 2026. Başlangıç HEAD: `f54afb948b32d6e542ce938819637816df8d63cb` (experimental, fast-forward ile alındı). Önceki denetim: Centurion-Overview-Devir-5401333-TR.md (24 bulgu). Yeni HEAD için `git log -1` kullan. Bu paket yerelde hazırlandı; uzak dala gönderilmedi.

## Kod durumu
Bu tur **ilk paket**, çalışma zamanı doğrulaması yapılmadı. Derleme/testler Claude'a bırakıldı. Sadece git diff --check yapıldı. Buradaki "uygulandı" ifadesi kod değişikliği demektir; PASS değildir.

| ID | Durum | Yapılan / kalan |
|---|---|---|
| OV-01 | Uygulandı, QA bekliyor | CPU ve aktif/unknown dGPU gerekli; suspended/PCI absent ayrı. GPU sıcaklığı için pasif runtime_status; taze firmware hedefi varsa var olan 90°C eşiği yalnız aşağı çekilir. Yeni PCI cihazının pasif keşfi guard içinde; EC sensörü incarnation/askı yaşı henüz tam çözülmedi. |
| OV-02 | Uygulandı, QA bekliyor | Fan recovery queue önceliği, eski manuel talepleri atma, readback olmadan success yok, guard korunur, manuel yazma bloke, en çok 3 silent write denemesi; kullanıcı Retry Auto ile tekrar isteyebilir. CoolingPage restore sırası all-Auto readback ardından önceki pozitif hedefler. |
| OV-03 | Kısmi | Normal GUI quit guarded/manual veya unverified durumu varsa recovery isteyip çıkışı erteler; sonraki quit gerekir. SIGTERM/sistem kapanışı/kill, sürekli watchdog ve dış uygulama müdahalesi ayrıca tasarlanıp test edilmeli. |
| OV-04 | Kısmi | Fan target/input -1 unknown, toggle optional/tristate, 0 ile karışma önlendi; tray unknown. Önceki düşük hedef unknown/mixed-auto ile silinmez. Stable identity ve tüm cihaz snapshot kalite/TTL dönüşümü devam ediyor. |
| OV-05 | Uygulandı, QA bekliyor | Max unknown=0; Home ve tray hayali maksimum kullanmaz; RPM heuristic yalnız possible. Full Speed flag sınırlı doğrulanmış değerlerden, WMAE recheck monotonic + generation. Model bazlı limit tekrar keşfi daha sonra. |
| OV-06 | Uygulandı, QA bekliyor | MUX ilk açılış Unknown, Intel/AMD tahmini kaldırıldı; geçerli enum yoksa disabled/Unknown; generation ile eski cevap reddi, yazıdan sonra readback beklenir; transient failure sonraki show'da retry. Firmware helper'ın active_is_dgpu topoloji kestirimi OV-12 içinde kaldı. |
| OV-07 | Uygulandı, QA bekliyor | Final profile readback otorite, bilinmiyorsa seçimi/medalı kaldır, profileChanged yalnız doğrulanan değerle; Watcher değişiminde fw limits invalidate. |
| OV-08 | Kısmi | Helper zaten getter ile doğruluyor; gerçek on alanı yalnız geçerliyse gösterilir, fail unknown. Görünür ve silent access varsa 30 sn WMAE refresh, stale generation reddi. İlk capability keşfi reddedilirse tekrar oluşturma ve sessiz olmayan modda explicit refresh arayüzü sonraki iş. |
| OV-09 | Kısmi | "Limiting now" yanlış kesin teşhis kaldırıldı, yalnız karşılaştırılan hedefler; PL1/temperature proximity throttle değil. Profile generation invalidation; AC değişimi, her limit için provenance ve gerçek throttle flag ayrıca. |
| OV-10 | Açık | Timestamp'li Sparkline, gap, dedup, numeric history. |
| OV-11 | Açık | CCD stable identity ve stale yan satır temizliği. |
| OV-12 | Kısmi | Guard'da pasif PCI rediscovery var; Graphics kartı dinamik keşif/AMD iGPU vs dGPU/MUX topology açık. |
| OV-13 | Açık | NumericMetric tabanlı power/fan grafikleri, sıfır değerleri, rail kimliği. |
| OV-14 | Açık | Modeless Monitoring subscription. |
| OV-15 | Açık | EC stream generation, boottime, resume, recovery. |
| OV-16 | Uygulandı, QA bekliyor | Health level -1 property'de de saklanır; theme eski durumu geri getirmez. |
| OV-17 | Kısmi | RPM genişliği sabit 5 hane placeholder ile ölçülür; status tek satır; geometri/DPI ve tema runtime testleri açık. |
| OV-18 | Açık | TopBar overflow. |
| OV-19 | Açık | Firmware levels watt model kaynağı, reload/pending. |
| OV-20 | Uygulandı, QA bekliyor | status timer önceki timeout'u iptal eder ve tooltip'i temizler. Önceki rapordaki "dev yoksa status layout'a konmuyor" alt iddiası yeniden okumada yanlış: mevcut kod `if (!dev) root->addWidget(status_);` kullanıyor. Parent ve tek satır davranışı korunup iyileştirildi. |
| OV-21 | Açık | Senkron EC/sysfs okumalarını worker'a taşı; guard recovery readback hâlâ senkron. |
| OV-22 | Açık | Layout profiling, coalescing. |
| OV-23 | Kısmi | MUX backup → write → readback operasyon sahipliği ve CO Search conflict, helper note gösterimi. Backup fail-open politikası değişmedi; kayıt hatasında kalıcı pending unknown modelinin kapsamı açık. |
| OV-24 | Açık | Camera stream yaşam döngüsü. |

Değişen kaynak: gui/src/hometab.cpp/.h, mainwindow.cpp, tray.cpp, coolingpage.cpp/.h. Rust helper izinleri ve firmware write implementasyonu değişmedi.

## Claude test protokolü
1. Yerel çalışma kopyası ve patch base SHA'sını doğrula. `git status --short`, `git log -1`. Geçerli AGENTS.md/CLAUDE.md'yi oku (bu checkout'ta bulunmadı).
2. Qt build ve mevcut testleri kullan, fake sysfs/mock helper. **Gerçek fan hedefi, BIOS/MUX veya firmware'e yazma; sıcaklık stres testi otomatik başlatma.** Mevcut testleri silme; değişen sözleşmeleri güncelle.
3. Örnek tek derleme:
   ```sh
   cmake -S gui -B build-overview-qa -G Ninja -DCENTURION_BUILD_TESTS=ON
   cmake --build build-overview-qa --target centurion centurion-hometab-test centurion-telemetryservice-test
   QT_QPA_PLATFORM=offscreen ctest --test-dir build-overview-qa -N
   QT_QPA_PLATFORM=offscreen ctest --test-dir build-overview-qa --output-on-failure -R '^(hometab|homedashboard|livetiles|sensorbatch|sensorlifetime|batterylive|quickpanel|dgpulifetime|systeminfo|overviewrefresh|telemetryservice)$'
   ```
   Cooling test hedeflerini ctest -N ile belirle; tray ve cooling geometry/state de kapsanmalı. ASan/UBSan ayrı build, destekleniyorsa.
4. Yeni mock senaryoları:

| Test | Kapsam ve kabul |
|---|---|
| A1 | CPU geçerli + active GPU okunamıyor, GPU geçerli + CPU okunamıyor, suspended, off, yeni PCI GPU, fw target düşük. Gerekli sensörlerden biri sürekli yoksa 5 poll'da recovery; stale EC güvenilir sayılmasın. |
| A2 | Low hedef + Auto talebi pending: guard açık. İlk fan başarı/ikinci fail, auth deny, readback -1 veya 0 olmayan değer, recovery sırasında eski max/manual queue. Tüm hedefler 0 ve erişilebilir Full Speed off doğrulanmadan success yok. En fazla üç silent write; manuel retry; UI/Tray hata gösterir. |
| A3 | Fan hedefi EIO/-1, gerçek 0, max yok, 1/2/4 sparse fan. Unknown toggle tristate, Auto/Off değil; max/manuel kapalı; tray hayali 6000/9999 yok. Hedeflerden biri 0 ama diğer manual ise önceki low guard korunur. |
| A4 | Full Speed normal auto yüksek RPM, gerçek flag 0/2 veya 0/1, invalid attr, WMAE read race ve retry. Heuristic kesin Full Speed değil. Gerçek EC flag olmadan başarı metni sınırlı. |
| A5 | Cooling fanMax: başlangıç -1 target -> abort, max refused, restore low/manual sequence all-Auto doğrulanmadan pozitif hedef yok, key set değişmişse abort, recovery fail -> restore false. |
| A6 | Normal quit guarded hedef ve pending recovery: user cancel kalır; onay -> Auto ve exit deferred; başarı sonrası ikinci quit. SIGTERM henüz kapsam dışı; gerçek fan persistence doğrulaması donanım ayrı. |
| B1 | MUX unsupported, read denied, invalid enum, prior successful response then fail, out-of-order, active/next farklı ve reboot pending, force dialog denied, backup pending + CO Search, helper pending-record note. Unknown seçili değil, callback gen korumalı, işlem readback bitene dek meşgul. |
| B2 | Profile helper success ama son readback farklı veya unknown, Fn+Q yarışması, profile selection/medal & signal aynı sonuç. Watcher fwLimits cache reset, eski worker sonucu reddedilir. |
| B3 | WMAE toggle helper fail / missing on / effective mismatch / external flip, stale poll callback, user lock ve başka sayfa. Unknown korunur, gizliyken/izin sessiz değilken yeni periyodik helper çalışmaz. |
| B4 | Limiter CPU valid + GPU veya PL1 yok, kısa burst >=95%, profile değişimi, no samples: yalnız ölçülen hedefler ve proximity, throttle diagnosis değil. |
| D1 | Health 2→-1→theme, 0→-1→theme; health chip görünmez kalır. |
| D2 | Max/Auto/Retry action stacks, 0/999/1000/10000/— RPM, uzun status, timeout=0 eski timer. 2560×1600@125%, 1280×720, 100/125/150% DPI; sensör kartları stabil; status tooltip tam metin. |

Test sonuçlarını SHA, komut, exit code, evidence, runtime/donanım durumu ile kaydet. P1'ler mock test olmadan production-ready sayılmasın. QWidget/QProcess asenkron lifecycle, normal ve tray quit, safe mode, Cooling Page fan kontrolü regresyonlarını önceliklendir. Kalan maddeler için ilk denetim raporuna dön; aynı problemi tekrar yazma.

## Bilinçli sınırlamalar
- Guard ve bazı device readback'ler GUI thread'inde kalıyor. Worker dönüşümü OV-21'de.
- Fan guard firmware termal korumasının yerine geçmez. Uygulama SIGKILL/SIGTERM sırasında bağımsız donanım koruması veya daemon kanıtlanmadı.
- Silent WMAE polling 30 saniyede; platformdaki gerçek EC/polkit yükünü ve yetki politikasını ölç.
- Yerel commit/PATCH, remote push yok. Claude kendi checkout'unda patch'i yalnız taban ve kullanıcı değişikliklerini kontrol ederek uygulasın. Testler geçmeden merge/push yapma.
