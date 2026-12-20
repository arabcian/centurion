# AUDIT-15 — 25 görünüm/rapor dosyasının satır satır denetimi (2026-12-20)

Kapsam: `docs/review/REVIEW_LOG.md` Aşama 15'te yalnız hedefli taranan 25 dosya (gui/src):
charts, evidencereports, componentreports, overviewpage, bootadvisor, vfcurvewidget, reportpreview,
eventinfo, diagnostichistoryview, uinavigator, insights, toolcatalog, distroprofile, diagreport,
simulation, klogview, healthevidence, int64spinbox, deviceinfodialog, autotunereport, sleepadvice,
notifydialog, diagnosticspage, batteryadvice, notifyprefs.

Yöntem: güncel `claude/practical-maxwell-5frx6j` kodu tek tek okundu; şüpheli noktalar karşı kodla
(ör. `crates/centurion-helpers/src/health.rs`) ve `gui/i18n/centurion_tr.ts` ile doğrulandı. Bu belge yalnız
bulguları kaydeder; kod düzeltmesi gerektiren her madde ayrıca Yap/Atla olarak sorulur.

Önem: **O** = orta (yanlış/eksik sonuç ya da kullanıcıya görünen eksik), **D** = düşük (kenar durumu,
kozmetik, performans), **B** = bilgi (tasarım gereği / not).

## 1. Doğrulanmış bulgular

| # | Dosya | Önem | Bulgu |
|---|---|---|---|
| A15-01 | eventinfo.cpp `classifyLine` | O | F2FS kuralı yok. `health.rs` `classify` F2FS bütünlük/checkpoint/G/Ç hatalarını `is_fs_error`'dan **önce** ayrı bir `f2fs`/critical olayı olarak sınıflar; GUI tarafındaki ikiz sınıflayıcı bunu yapmaz ("same as health.rs is_fs_error" yorumu doğru ama F2FS dalı eksik kalmış). `klogpage.cpp:524/680` ve `bootpage.cpp:618` tipsiz satırlarda bu sınıflayıcıyı kullanır: `F2FS-fs (nvme0n1p3): checkpoint failed, I/O error` gibi satırlar GUI'de olay olarak görünmez. `explain()` içinde `f2fs` açıklaması zaten var. |
| A15-02 | bootadvisor.cpp | O (I18N) | Açıklama metinlerinin çoğu (`cmd("…", "why…")`), bölüm başlıkları ("Kernel command line — latency" …), durum metinleri ("✓ active", "not set", "unknown"), ipuçları ("Already in effect", "Include in the generated text below"), "Current command line:", çıktı kutusu başlığı ve kurulum açıklaması `tr()` dışında: TR arayüzde İngilizce kalır (`centurion_tr.ts`'de yoklar). Yalnız `documented(...)` ve birkaç `amd_pstate`/`s2idle` satırı çevrilebilir. |
| A15-03 | vfcurvewidget.cpp `paintBackground` | D (I18N) | Eksen başlıkları "Voltage (mV)", "Frequency (MHz)" ve boş durum metni "No curve loaded — press “Read Current Curve”." `QStringLiteral`; bağlam menüsündeki aynı başlıklar `tr()` ile çevriliyor, çizilenler çevrilmiyor. |
| A15-04 | deviceinfodialog.cpp | D (I18N) | Pencere başlığı "Device Information", kopyala ipucu, "Reading…", rapor satır etiketleri ("Generation", "unknown" …) `tr()` dışında. |
| A15-05 | deviceinfodialog.cpp `load` | D | Reload art arda tıklanırsa yanıtlar sıralanmaz (nesil sayacı yok): eski bir yanıt yenisinin üstüne yazabilir. |
| A15-06 | bootadvisor.cpp `refresh` | D | Her `showEvent`'te çağrılır ve tüm kutuları önerilen varsayılana geri kurar: kullanıcının işaretledikleri sekme değişince kaybolur. |
| A15-07 | insights.cpp | D | "PCIe AER counters" yeteneği yalnız `/sys/bus/pci/devices` var diye "mevcut" sayılır; AER sayaç dosyası (`aer_dev_correctable`) aranmaz → yanıltıcı "available". |
| A15-08 | componentreports.cpp `powerState` | D | `core_throttle_count` her mantıksal CPU için toplanır; SMT kardeşleri aynı çekirdek sayacını paylaştığından "Core limit reached (all cores)" SMT açıkken ~2× sayılır (yalnız bilgi tablosu; seviye etkilenmez). |
| A15-09 | evidencereports.cpp `radioLedger` | D (DEAD) | `QSet<QString> nowTexts` doldurulur ama hiç okunmaz (ölü değişken). |
| A15-10 | overviewpage.cpp `markReviewed` | D | "unclean" kartında `newest` 0/eksikse ayar yazılır ama kart "gözden geçirildi" olmaz (`seen` `newest > 0` ister); kullanıcıya hiçbir şey söylenmez. |
| A15-11 | overviewpage.cpp `refresh` | D | İş parçacığı havuzundaki görev `QPointer` `self`'i GUI dışı iş parçacığında okur; QPointer iş parçacıkları arası güvenli değildir (pratikte sayfa ömrü boyunca yaşar; düşük risk). |
| A15-12 | overviewpage.cpp `cardBody` | D | cooling kartında `t` yoksa tarih 1970-01-01, battery kartında `date` boşsa "measured )" görünür. |
| A15-13 | componentreports.cpp `kernel` | D | İnceleme seviyeli taint bayrakları (S, M, D, L) yalnız bu açılışta hiç olay yoksa (`!n`) bulgu olur; olay varsa ama o bayrağın türü yoksa (ör. M) bulgu düşer, yalnız tabloda kalır. |
| A15-14 | evidencereports.cpp `fsGuard` | D | Tüm birimlerin kendi durumu "not exposed"/Unknown iken de "No file system flag or logged error" Ok bulgusu yazılır (Unknown bulgusu üretilmediği için). |
| A15-15 | eventinfo.cpp `cap`/`classifyLine`/`fsOfMessage`, toolcatalog.cpp `explainTerms` | D (perf) | Her çağrıda `QRegularExpression` derlenir (static değil). |
| A15-16 | healthevidence.cpp | D (perf) | Odak filtresinin her tuş vuruşunda QSettings yazılır. |
| A15-17 | int64spinbox.cpp `validate` | D | min'in altındaki negatif giriş `Intermediate` döner; daha fazla hane yalnız daha da aşağı gider (Invalid olmalı). |
| A15-18 | distroprofile.cpp `field` | D | Değerin içindeki tüm tırnak karakterlerini siler (yalnız çevreleyenleri değil). |
| A15-19 | notifyprefs.cpp | D | Kaydetme `QSettings::status()` denetlemez. |
| A15-20 | uinavigator.cpp | D | Favorilerde artık (silinmiş hedef) temizliği yok (GUI-05); tuning "home"dan kurulan healthTarget sekme değişince sessizce boşa düşebilir. |
| A15-21 | autotunereport.cpp | D (I18N) | `badge()` ve "unseen" İngilizce; çağıran çeviriyor olabilir — Sonnet I18N turunda kontrol. |

## 2. Bilgi / tasarım gereği (bulgu değil)

- diagreport: IPv4 maskesi dört parçalı sürüm numaralarını da maskeler (fazla maskeleme, gizlilik yönünde güvenli). `verdict()`'te Ok > Unknown tasarım gereği.
- notifydialog: sabit 7 = `ALL_CATEGORIES` boyutu (tutarlı).
- charts: CSV metin alanları `'` ön ekiyle formül enjeksiyonuna karşı korunuyor; LineChart dışa aktarımı yalnız sayısal. Range/yakınlaştırma sınırları doğru kenetleniyor.
- reportpreview: sayfa özetleri, nesil sayacı, ±3 bayt UTF-8 sınırı, alan düzenleme sonrası yeniden inceleme zorunluluğu tutarlı; bulgu yok.
- bootadvisor `hybrid`: herhangi bir AMD ekran denetleyicisi (APU iGPU dahil) — sg_display/PSR önerileri zaten AMD iGPU'ya yönelik; yalnız yorum dar.
- bootadvisor Boot Service Inspector: salt okuma; boot-guard.json QFile ile (O_NOFOLLOW'suz) okunur ama yalnız gösterim ve 16 KiB sınırlı.

## 3. Kod düzeltmesi önerilen maddeler (ayrı Yap/Atla)

A15-01 (F2FS sınıflama + test), A15-02/03/04 (tr() sarmalama; çeviriler Sonnet devrine), A15-05 (nesil sayacı),
A15-06 (seçimleri koruma), A15-07 (AER dosya denetimi), A15-08 (SMT tekilleştirme), A15-09 (ölü değişken).
Diğerleri kayıt amaçlı; istenirse ayrıca ele alınır.
