# Centurion Overview — 2. tur ve Claude QA devri
Tarih: 26 Aralık 2026. Dal: experimental. Taban f54afb948b32d6e542ce938819637816df8d63cb, önceki yerel paket 0d2cbea0c45ff373993bb0b12f3cc38613b7235d. İkinci yerel HEAD için git log -1 kullan. Uzak dala push yok. Derleme, test, simülasyon ve donanım doğrulaması yapılmadı; git diff --check haricinde doğrulama Claude'a bırakıldı. İlk rapor: OVERVIEW_FIX_DEVIR_2026-12-26_TR.md.

## İkinci turun kapsamı ve açık kalanlar
| ID | Kod durumu | Değişiklik / kalan |
|---|---|---|
| OV-10 | Kısmi | Sparkline BOOTTIME timestamp, fixed duration, prune, acquisition dedup, gap segmentleri, sabit geometri. TemperatureLog da suspend içeren saat kullanıyor. Ana uzun grafik hâlâ sweep zamanı kullanıyor: per-series capture/dedup tamamlanmalı; mevcut eski sample-count testlerini timestamp testlerine çevir. |
| OV-11 | Kısmi | Her okuma turunda CCD sıcaklığı ve policy detail reset. TccdN ile policy CCDn ayrı row; varsayılan N-1 eşlemesi kaldırıldı. Typed sensor/domain identity, park/hotplug ve UI'nın daha kompakt hale getirilmesi açık. |
| OV-12 | Kısmi | 10 sn pasif PCI rediscovery, path değişiminde EC invalidation, mevcut kartta off/unknown; topology tahmini olarak etiketleniyor. Dinamik Graphics kartı oluşturma, aynı BDF incarnation, AMD ve çoklu GPU topology açık. |
| OV-13 | Kısmi | Fans/Storage/Power/PackagePower/Battery/iGPU spark verisi sayısal metric/values; 0 RPM ve 0 W görünür, rail değişiminde gap. Legacy text-only getter, numeric headline, stable power rail selection ve tam identity/locale hâlâ açık. Power tile toplam sistem tüketimi değildir. |
| OV-14 | Uygulandı / QA | Görünür modeless Monitoring bağımsız timer demand'i; Home gizliyken sensor-only sweep, ortak livePhase/context, minimize/close sonrası timer bırakma, return/expose restart. Chart visibility yarışları, dialog lifetime/rebuild, duplicate sweep ve pause etkinliği test edilmeli. |
| OV-15 | Kısmi | Rust helper her sample'a capture BOOTTIME ve suspend offset ekler; Qt yaş/awake period ve active stream pointer doğrular, exit/fail/stop anında cache temizler, login1 suspend/resume, retry backoff; background silent auth. Eski helper ile yeni GUI bilinmeyen gösterir: birlikte deploy zorunlu. Stalled process watchdog, desteklenmeyen/denied/transient ayrı kesin sınıflandırma ve extras-only retry, kısa suspend toleransı açık. |
| OV-18 | Kısmi | TopBar More menüsü: önce pasif nav key'ler, gerekirse aktif key dahil gizlenir; erişilebilir isim, checked/enabled ve click semantiği korunur. Sağ/sol grup tek başına sığmazsa ikinci seviye overflow gerekli olabilir; 480 px ve büyük font gerçek ölçüm bekliyor. |
| OV-19 | Kısmi | Sabit model watt tablosu kaldırıldı, helper min/max/value/mode kullanılıyor; pending flag, generation ve başarısız reload unknown. Hızlı Fn+Q çok sayıda read tetikleyebilir; tüm levels için tek dedup snapshot, explicit capability retry ve model verified watt tablosu açık. |
| OV-21 | Kısmi | Tray read-only fan state cached, TTL/generation/suspend invalidation. Cooling ve safety fan readback için doğrudan doğrulama korunuyor, GUI-thread guard/device reads worker dönüşümü açık. Tray gizliyken cache eski ise Unknown; cache yenilemeye yönelik asenkron tekil talep sonraki iş. |
| OV-22 | Kısmi | Resize içinde global 16 tur LayoutRequest dispatch kaldırıldı. Qt deferred layout kullanılıyor. Reflow/paint ölçüm, hysteresis, TileGrid churn ve TopBar refit churn açık. |
| OV-24 | Uygulandı / QA | Kamera stream demand (Home veya notify), ilk baseline bildirimi yok, process exit/stop reset, tek login1 kaydı, suspend/restore, 30 sn silent retry. Kamera event üretmeyen cihaz Unknown kalır. Gerçek Wayland polkit ve DND ilişkisiz regresyon testleri gerekli. |

İlk pakette uygulanan OV-01/02/05/06/07/16/20 aynen test bekliyor. İlk pakette kısmi OV-03/04/08/09/17/23 için kalan işler hâlâ açık. OV-03 bağımsız watchdog/SIGTERM güvenliği ve OV-21 guard I/O worker öncelikli; firmware safety policy kullanıcı onayı olmadan değiştirilmesin. OV-04 stable device incarnation, OV-08 capability retry, OV-09 AC/profile provenance, OV-17 DPI geometri ve OV-23 pending record/backup policy tamamlanmadı. Toplam dokunulan 24/24; kod uygulaması 9, kısmi 15; hiçbirinin testi PASS değil.

## Claude için birleşik test sırası
1. Önce upstream SHA ve yerel commit zinciri kontrol et; patch'leri yalnız taban aynıysa sırayla uygula. AGENTS.md/CLAUDE.md mevcutsa oku. Bu checkout'ta bulunmadı. İlk devir notundaki A1–D2 senaryolarını dahil et.
2. QT build ve Rust helper build'i yap; Qt offscreen fixture kullan. CMake hedef adlarını ctest -N ve CMakeLists üzerinden kontrol et. Rust cargo test -p centurion-helpers (workspace package adını Cargo.toml'dan doğrula), mock sysfs/helper ile. Gerçek fan hedefi, firmware/MUX/BIOS yazımı veya stres testi başlatma. Helper timestamp protokolünün eski nesil GUI ile uyumu (ek alanlar), yeni GUI + eski helper Unknown.
3. Mevcut testleri silme. hometab_test.cpp'de eski per-push sample sayısı ve hidden Sparkline beklentilerini yeni sözleşmeye göre güncelle: fake BOOTTIME, monotonic acquisition zamanı, repeated sample dedup. Tests yalnız Claude'a bırakıldı.
4. Aşağıdaki regresyonları ekle, mevcut kanıtları tekrar kullan; her test için SHA/komut/exit/evidence yaz.

| Test | Kabul kriteri |
|---|---|
| C1 OV-10 | t=0,2,60,62 s; 2→0.5→10 s refresh; repeated acquisition; invalid/gap/clock suspend; sabit 120 sn, segmentler birleştirilmez, caption doğru, old dot yok, layout atlas değişmez. Test timestamp 0 geçerli Sparkline için, EC producer timestamp 0 kabul edilmez. |
| C2 OV-11 | Tccd1/Tccd3 noncontiguous, kayıp Tccd, policy domain missing; eski satır değerleri — olur. Intel hottest core ayrı. Match kanıtı yoksa Tccd/policy domain birleştirilmez. |
| C3 OV-12 | PCI absent→restored, active→suspended→removed; NVIDIAsmi/NVML çağrısı yok. Yeni BDF ile cache silinir. Aynı BDF ve card creation henüz açık, regresyon raporla. |
| C4 OV-13 | 0 RPM/0 W, sparse fan4, battery negative signed, multiple rail reorder, locale tr_TR. Chart source identity değişirse gap. Package watts okunamazsa parse fallback yok. |
| C5 OV-14 | Monitoring aç, Health'e geç, 3 örnek sonrası güncel; device/firmware toggles polling yapılmaz. Minimize/restore, close/reopen, Home'a dön, aynı anda bir sweep. Window unexpose/Wayland, app quit, theme. |
| C6 OV-15 | Mock helper fresh timestamp, expired/future/absent, malformed JSON, error, EOF, FailedToStart, permission deny, delayed old process callback, suspend/resume. Stale temp/extras yok, no background password prompt, retry bounded. Qt+Rust birlikte. |
| C7 OV-18 | 480/640/840/1024 px, 6/8/10 nav key, long translations, DPI 125/150, disabled CO Search, keyboard tab focus, menu action maps original page; no overlap; insufficient side widths report. |
| C8 OV-19 | mode absent, invalid value, failed get, reverse responses, profile change while writing, lock/unlock, stale generation; pending disabled until current get; no fabricated W. |
| C9 OV-21 | Tray menu target stale → Unknown, no sysfs read in cached fanInfo; direct Cooling readback stays authoritative. Test latency with 500ms/5s fake I/O, guard remains priority. |
| C10 OV-22 | 100 resize, breakpoint +/-1, theme change, mixed text, CPU/GPU absent; count LayoutRequest/paint and event-loop p95/p99 before/after. No global event draining; visual correctness at 2048x1280 logical. |
| C11 OV-24 | baseline Unknown→known no alert, actual change once, duplicate ignored, hidden notify off stops stream, notify on retains only permitted demand, close/destruction/EOF/retry/resume, no DND setting changes. |

Do not claim production readiness before compilation and mock regression. Real device validation separate, only maintainer approval. Main and experimental untouched remotely.
