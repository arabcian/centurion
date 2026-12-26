# NVIDIA Curve — denetim düzeltmeleri ve Claude test devri

26 Aralık 2026. Taban: experimental `f54afb948b32d6e542ce938819637816df8d63cb`. Önceki denetim `28b0b03`. Bu paket **derlenmedi ve test edilmedi**. Donanımda hiçbir ayar yazılmadı. Testlerin tamamı Claude'a devredilir. Önce uzak dalı ve varsa CLAUDE.md/AGENTS.md dosyalarını kontrol et; güncel değişiklikleri ezme.

## Durum haritası

Kod = bu pakette değişiklik var; uçtan uca doğrulanmadı. Kısmi = kalan tasarım/uyumluluk işi var. Açık = bu pakette uygulanmadı. Taban = daha yeni tabanda zaten ele alınmış, regresyon testi gerekli.

| ID | Durum | Açıklama / kabul ölçütü |
|---|---|---|
| NV-01 | Açık, P0 | GUI'den bağımsız root trial watchdog, deadline/Keep/Revert kalıcılığı; uygulama crash/kill veya logout olsa da doğru rollback. Mevcut root receipt watchdog değildir. Ryzen managed trial tasarımından yararlan. Merge öncesi çözülmeli. |
| NV-02 | Taban | Önceki/yeni cap geçişi min(old,new), CT yazımı ve son cap sırası. Daha yeni tabanda mevcut, rollback ile birlikte doğrula. |
| NV-03 | Kod | Standalone cap raise/remove tuned core'da reddedilir; yalnız bilinen mevcut cap'e göre aşağı yönlü değişim. Bilinmeyen cap ve CT coverage durumunu doğrula. |
| NV-04 | Kod | Yeni değer yazımı kilit bekledikten sonra yetkiyi tekrar denetler. Onaylı named/scene replay istisnası değişmedi. |
| NV-05 | Kod | Başarısız/sonucu belirsiz yazımda readback geçerliliğini kaldır; yeniden Read gerekli. Tüm yazımlar gerçek helper exit'i bekler. |
| NV-06 | Kısmi, P0 | Trial scope yalnız istenen VRAM offset/lock/power'a dokunur; önceki güç W cinsinden geri konur. Eski VRAM lock/offset ve core baseline birebir restore edilmiyor; trial stock reset semantiği var. Bağımsız watchdog ile birlikte çöz. |
| NV-07 | Kısmi | Cap kayıtları readback değildir; belirsiz cap ile tuned curve reddedilir. Dış araç ve kayıt invalidation riski sürer. |
| NV-08 | Taban | Rollback cap bayrağı yeni tabanda yazmadan önce işaretlenmiş; fail-after-write regresyonu. |
| NV-09 | Açık, P1 | Named profile UUID ve V/F point layout persist/reject/migration; sadece GPU adı yetmez. |
| NV-10 | Kod | Karışık NVAPI/NVML reset/cap/lock/PowerMizer işlemlerinde doğrulanmış tek fiziksel GPU şartı. Emergency reset erişilebilirliğini ve çoklu GPU reddini test et. |
| NV-11 | Kod | Fallback yalnız unsupported hatası; permission/invalid/timeout ikinci yazıma dönüşmemeli. |
| NV-12 | Kod | Manual Reset Curve core domain ile sınırlı, VRAM CT/I/O korunur. Reset All farklıdır. |
| NV-13 | Kısmi | Timeout/unknown write arayüzü geçersizleştirir; helper SIGALRM sonrası fiziksel atomik rollback hâlâ çözülmedi. |
| NV-14 | Açık | W vs mW hassasiyet kaybı; hardware readback ile tam mW rollback. |
| NV-15 | Açık | VRAM range fallback için gerçek yetenek yoksa güvenli reddetme. |
| NV-16 | Açık | Retry valid/partial/error ayrımı, GPU uyanma ve bekleme budget. |
| NV-17 | Kod | Geçersiz profil seçimi önceki seçime geri dönüyor. |
| NV-18 | Kod | Eksik memory offset readback Apply/Validate'i engeller. |
| NV-19 | Kısmi | Harici cap değişimi/clear algılanır; kayıp veya harici kayıt hakkında kesin readback yok. |
| NV-20 | Açık | kHz->MHz kayıpsız round-trip, profil delta quantization. |
| NV-21 | Kod | Başarısız Read eski curve'ü geçerli olarak bırakmaz. |
| NV-22 | Kısmi | Stale sıcaklıklar/eksik sample N/A; bütün stream timestamp ve UUID alanları henüz doğrulanmıyor. |
| NV-23 | Kod | Profilde clamp yerine aralık/relation reddi; kalan delta key ve donanım limitlerini de test et. |
| NV-24 | Kısmi | Busy/fake helper callback scheduled failure (exactly once); tüm dış callback edge case'leri test et. |
| NV-25 | Kod | Pasif sysfs awake gate; ilk açılış uyuyan dGPU'yu zorla kaldırmamalı. |
| NV-26 | Kısmi | Idle session kapatılır ve backoff; sürdürülebilir runtime suspend için gerçek hibrit test. |
| NV-27 | Kısmi | NVML unavailable backoff; global init failure retry ayrıca incele. |
| NV-28 | Kod | Blackwell in-process sıcaklık yolu yerine root stream; donanım lock/stream yarış testi. |
| NV-29 | Kısmi | Yazım öncesi stats/stream/live kapanır; eski async thread bitişini ve duplicate live session yarışını test et. |
| NV-30 | Kısmi | Idle backoff; query sayıları ve per-metric cache henüz optimize edilmedi. |
| NV-31 | Açık | GUI thread dosya I/O ve büyük profil listeleme async. |
| NV-32 | Açık | Wedge durumunda worker timeout/cancellation garantisi. |
| NV-33 | Kod | Stability badge 'pass evidence' olarak etiketlenir; exact profile claim değil. |
| NV-34 | Açık | Evidence GPU UUID/PCI, driver, VBIOS, layout identity. |
| NV-35 | Açık | Memory and power evidence diff. |
| NV-36 | Açık | Low-range point coverage, tüm eğri karşılaştırma. |
| NV-37 | Açık | Short vs long stability test evidence. |
| NV-38 | Açık | Eski baseline'ın bugünkü V/F eğrisine aktarılması. |
| NV-39 | Kısmi, P0 | Root receipt request id ve live fingerprint ile stale trial reset reddi. Başka helper write receipt'i invalid eder; CLI/dış yazım ve aynı state fingerprint, Keep receipt iptali, crash/deadline eksik. Scope doğrulaması ve root watchdog gerekli. |
| NV-40 | Kod | Yeni ve eski index tabanlı autoload yazımları reddedilir; eski ayar için UUID ile yeniden seçim gerekir. |
| NV-41 | Kısmi | Default ref delete'den önce temizlenir; silme başarısızsa profil mevcut ama default kaldırılmış olabilir. Tam transaction yok. |
| NV-42 | Kısmi | Save/load/apply ortak yapı kontrolü, duplicate numeric key, pair/scope. Root validator hâlâ ayrı; tüm alanların unified strict range/schema migrasyonu açık. |
| NV-43 | Kod | _live GUI save/delete/default için reserved; CLI named path davranışını ayrıca incele. |
| NV-44 | Kod | Root save name zorunlu ve filename ile eşleşmeli. |
| NV-45 | Açık | Scenes suspended dGPU: skip yerine uygun deferred replay politikası (wake yok). |
| NV-46 | Kod | Config var ama doğrulanmış GPU eşleşmesi yoksa autoload nonzero. |

## Claude — test sırası

1. Güncel SHA ve yukarıdaki taban/diff'i kontrol et. Tam checkout üzerinden Rust ve Qt build. Önce mevcut sim/fixture testleri, yeni tabandaki NVIDIA QA dokümanları. CI/lint ve tüm mevcut testlerin gerçek sonuçlarını kaydet; fixture değişikliklerinin semantik kontrolü koruduğundan emin ol.
2. Root helper fake driver: auth window expire while hardware lock blocked, single vs two GPU (NVAPI/NVML reorder), unsupported vs permission error; cap transition old/new/unknown, failed after write and rollback; reset core with nonzero VRAM CT, Reset All separate. Hiçbir GPU çağrısı geçersiz input sonrası gerçekleşmemeli. Malformed profile, null fields, duplicate numeric keys, min/max, cap+comp >4000, missing name/filename mismatch, _live, old idx migration.
3. Trial fake driver: A then B, A timer late; external writer; failed reset or missing receipt; timer late after timeout; scope omitted mem offset/lock/power preserved; prior power restore; helper receipt unavailable; profile CT layout mismatch; ensure no success if only partial result. Add root managed watchdog/recovery first before physical tests. Trial rollback must be independent from UI and retain prior meaningful state, not blind stock reset. Receipt cannot authorize stale state.
4. Qt fixture: rejected profile keeps old selection and draft, memory readback missing disables Apply/Validate, stale readback, cap clear/raise/clamp, callback once when busy/fake, selection and draft coherence. UI tests may need updated evidence badge text and explicit memory readback fixtures, not weaker assertions. Check Blackwell stream lifecycle, close/reopen, worker late completion, absent sysfs runtime_status desktop compatibility and no unexpected polkit prompts.
5. Physical tests only on explicit authorized hardware: Legion hybrid with dGPU naturally suspended (no nvidia-smi to probe; sysfs runtime_status), open tab, switch away, resume, compare idle suspend time and query counts. GPU awake initial read latency, profile/lock/Reset and trial with conservative supported settings; recovery after application termination only when watchdog is implemented. No aggressive overclock. Record exact UUID/driver/firmware (redact sensitive serials), state, timestamps, commands, readback and errors.
6. Report each NV ID with PASS/FAIL/BLOCKED/NOT RUN plus SHA, test IDs and evidence. Do not indicate PASS from static diff alone. Do not merge until P0 items and regression failures resolved; main untouched.

Known implementation limits: watchdog incomplete; previous independent GPU modifications cannot be proven from a lock receipt; standalone cap guard is intentionally conservative; legacy idx autoload intentionally requires re-selection; profile/boot defaults operation is not fully transactional; no build or tests performed in this turn.
