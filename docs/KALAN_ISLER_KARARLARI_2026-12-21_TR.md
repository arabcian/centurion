# Kalan işler: kararlar ve sonuçlar (21 Aralık 2026)

Temel: `7cef9b2` (`main` = `experimental`). Kabul testleri bulut konteynerinde çalıştı; gerçek cihaz yok.

## AT-A3 — Bağımsız makinede güçlü etki tespiti

- Karar: **Yaz**, ardından **tut ve FAIL olarak kaydet**.
- Durum: **kodlandı, kabul FAIL**.
- Neden: geliştirme makinelerindeki (7/19/43) 24 kaçışın yaklaşık yarısında, güçlü etkinin olduğu kontrastta veri
  yetersizdi (bilgi payı < 0,25). Sıralı ölçümler yalnız hedef kararlarındaki şüpheye göre seçiliyordu.
- Değişiklik: her sıralı grubun beşte ikisi `model::design()` ile en az ölçülmüş ayar ve değerlere gidiyor
  (`with_coverage`, `centurion-calibrate.rs`). Toplam ölçüm sayısı, `SEEN_ALPHA`, eşikler, tohumlar, toleranslar ve
  `sim-baseline.json` değişmedi.

| Test | Önce | Sonra |
| --- | --- | --- |
| `seen_independent_holdout` | FAIL (71, 181) | **FAIL** (71) |
| `seen_test_rates` | geçti | **FAIL**: makine 7'de yanlış alarm 4/42 = 0,095 (sınır 0,05). Test burada durdu, 19 ve 43 koşulmadı. |
| `sim_regression` | geçti | **FAIL**: realistic `false_seen` 0,095 (baseline 0); gaming regret 0,074 (baseline 0,110; iyileşme, test iki yönlü) |
| `optimism_sim_regression` | geçti | geçti |
| `loso_against_loo` | geçti | geçti (oturum sapması 0,10'da LOSO kapsaması 0,72 → 0,71) |

| Bağımsız makine | Tespit önce → sonra (hedef ≥ 0,90) | Gerçekçi yanlış alarm | Saf gürültü yanlış alarm |
| --- | --- | --- | --- |
| 71 | 0,859 → 0,886 | 0,028 | 0,016 |
| 113 | 0,925 → 0,955 | 0,023 | 0,000 |
| 181 | 0,859 → 0,905 | 0,031 | 0,010 |

Ek ölçüm, testlerin parçası değil: geliştirme makinelerinde makine başına 8 yeni tohum (101–104, 201–204), geçici kopyada
aynı yöntem. Tespit 0,86 → 0,93, yanlış alarm 8/320 → 5/320, ortalama regret 0,075 → 0,079. Bu, makine 7'deki 4/42'nin
küçük örneklem etkisi olduğunu düşündürüyor ama sabit testlerin FAIL sonucunu değiştirmiyor.

Kalan: üç kırmızı test ve gerçek donanımda kalibrasyon kabulü.

Ayrı bulgu: `doc_consistency::constants_match_doc` temel SHA `7cef9b2`'de de FAIL (`SEEN_HYST 0.3 not in AUTOTUNE.md`).
Bu işten kaynaklanmıyor, düzeltilmedi.

## A15-18 — os-release Qt/Rust satır sonu

- Karar: **Yaz**.
- Durum: **PASS**.
- Değişiklik: `osReleaseField()` (Qt) CR'yi artık yalnız LF'den önce siliyor, Rust `str::lines()` gibi. Rust kodu
  değişmedi; iki tarafa da dosya sonunda CR testi eklendi.
- Sonuç: tohum 18, 20.000 girdi, dört alan: 43 fark → **0 fark**. `ctest -R '^eventinfo$'` ve Rust `distro` testleri geçti.

## A15-16 — Rapor filtresinin kaydı (Health > This Boot)

- Karar: **Yaz**.
- Durum: **PASS** (offscreen).
- Değişiklik: filtre her tuşta uygulanıyor; `health/evidenceFocus` son tuştan 400 ms sonra bir kez yazılıyor. Değer aynıysa
  ve sayfa açılırken yazılmıyor. Kapanışta bekleyen değer yazılıyor. Yazma hatasında durum satırında uyarı çıkıyor; sonraki
  değişiklik veya kapanış yeniden deniyor. AER örneğinin kaydı aynı.
- Sonuç: yeni `healthevidence` testi geçti. Aynı test eski sayfa koduyla beş kontrolde kırılıyor.

## A15-21 — Autotune raporu etiketleri

- Karar: **Yaz**.
- Durum: **PASS** (metin düzeyinde); açık pencerenin ekran görüntüsüyle görsel kontrolü yapılmadı.
- Değişiklik: rozetler, "unseen", "not set", "was", hedef ve ağırlık adları, tablo başlıkları ve pencerenin sabit İngilizce
  satırları çeviriye alındı. JSON anahtarları, değerler, helper metinleri ve bilinmeyen kaynak adları aynen kalıyor. Ayrıntı
  paneli puan satırını artık çevrilen "Scores" metninden değil, hücredeki veri işaretinden tanıyor.
- Sonuç: `autotunereport` ve `insights` testleri, `translation_tr_test.py` ve `lrelease` geçti. `lupdate` ile değişen üç
  dosyada çevirisi eksik metin kalmadı.

## CAL-S01 — Kalibrasyon kesintisinde geri yükleme

- Karar: **Yaz**.
- Durum: **yazılım PASS, donanım açık**.
- Değişiklik (`centurion-calibrate.rs`): SIGHUP ve SIGQUIT de Ctrl-C gibi düzgün durduruyor, `nohup` korunuyor. Panikte
  süreç kapanmadan diskteki journal'lardan ayarlar, fan ve sahne gücü geri yükleniyor. Doğrulanamayan kısmın journal'ı
  kalıyor; `--restore` aynı işlevi kullanıyor.
- Yöntem: konteynerde, geçici kopyada gerçek `Journal` koduyla `vm.swappiness` 60 → 77 yazılıp süreç kesildi. Bu düzenek
  depoya eklenmedi.

| Kesinti | Önce | Sonra |
| --- | --- | --- |
| SIGINT, SIGTERM | 60 | 60 |
| SIGHUP | 77, journal var | 60, journal yok |
| SIGQUIT | 77, journal var | 60, journal yok |
| Kopuk çıktı borusu (panik) | 77, journal var | 60, journal yok |
| Terminal kapandı | denenmedi | 60, journal yok |
| İş parçacığında panik | denenmedi | 60, journal yok |
| SIGKILL (yakalanamaz) | 77, `--restore` ile 60 | aynı |

- Testler: calibrate 68 geçti (yeni sinyal testi dahil). Yazma, geri okuma ve journal silme hatalarını önceden var olan
  `recovery_preserves_the_whole_batch_until_verified_and_unlinked` kapsıyor.
- Kalan: fan kilidi ve sahne gücünün panikte geri yüklenmesi gerçek Legion'da denenmedi.

## CAL-A06 — Riskli Autotune preset'inde onay, doğrulama ve geri dönüş

- Karar: **Yaz (A + B)**.
- Durum: **yazılım PASS, donanım açık**.
- Zaten vardı: "Apply checked" yolunda risk uyarısı ve ABBA kanıtı; helper kanıtı kendisi de denetliyor.
- A (`tune-helper.rs`): kanıtla yapılan uygulama, preset değiştirmenin snapshot + rollback yolunu kullanıyor. Yazma veya
  geri okuma hatasında önceki değerlere dönülüyor; GUI sonucu bildiriyor.
- B (`optimizetab.cpp`): "Apply preset" ve tepsi aynı kapıdan geçiyor. Ayar listesi henüz yüklenmemişse de soruyor. Başka
  ayar etkinken kanıt geçersiz olduğundan hata yerine aynı soru çıkıyor. Sahne, oyun, açılış ve drift yolu değişmedi.

Gerçek helper, sahte DMI/adaptör/kanıt kaydıyla (başlangıç swappiness 60, page-cluster 3; istenen 10 ve 0):

| Durum | Önce | Sonra |
| --- | --- | --- |
| Sorunsuz | 10 / 0, ok | 10 / 0, ok |
| page-cluster başka süreçce geri yazılıyor | 10 / 3, **ok=true** | 60 / 3, ok=false, rolled_back |
| page-cluster yazılamıyor | 10 / 3, ok=false | 60 / 3, ok=false, rolled_back |
| Elle uygulama (kanıtsız) | değişmedi | değişmedi |

- GUI kapısı gerçek `OptimizeTab` ile, pkexec taklidiyle denendi: iptalde ve "Verify now" sonrası vazgeçmede istek gitmiyor;
  kanıt varken `require_verified` gidiyor.
- Testler: ctest 156 geçti (son küçük GUI düzeltmesinden sonra ilgili 11 test yeniden geçti), tune-helper 27 geçti,
  Python statik testlerinde önceden var olan aynı 8 hata.
- Kalan: gerçek Legion'da ABBA + uygulama denenmedi. Rollback'in kendisinin başarısız olduğu durum denenmedi. "Apply
  without verification" ile uygulamada otomatik rollback yok; Restore originals kullanılır.

## PERF-01 — Optimize ve Scenes ilk açılışı

- Karar: **Yaz** (yalnız Scenes). Optimize için değişiklik önerilmedi.
- Durum: **yazılım PASS, kullanıcı makinesinde ölçüm bekliyor**.
- Ölçüm: konteyner, offscreen Qt 6.4, -O3, LTO yok, 8 sahne, sürüm başına 15 taze süreç, dönüşümlü. Tıklamadan çizime:

| Sekme | Önce p50 / p95 (ms) | Sonra p50 / p95 (ms) |
| --- | --- | --- |
| Scenes, ilk açılış | 113 / 150 | 75 / 95 |
| Optimize, ilk açılış | 124 / 157 | 121 / 168 (kod aynı, ölçüm gürültüsü) |

- Ayrım (callgrind): Scenes kurucusunda sahne ve liste mantığı en çok yaklaşık %3; %80'den fazlası hazır parçaların yeni
  ebeveyne bağlanırken yeniden stillenmesi. Optimize'da ayar verisinin işlenmesi ~7 ms; gerisi satırların kurulumu, stili,
  yerleşimi ve çizimi. Satırlar 57552d2 ile bilerek ilk gösterime ertelenmişti.
- Değişiklik (`scenestab.cpp`): önce sayfa çerçevesi kuruluyor, parçalar onun içinde oluşturuluyor.
- Eşlik: iki arayüz modunda ekran görüntüsü piksel piksel aynı, Tab sırası aynı. İlk açılıştaki RSS artışı aynı (~7 MiB).
- Testler: ctest 156 geçti. Python statik testlerinde önceki 8 hataya ek olarak `tests/test_lpm_collect.py` kalıyor; neden bu
  değişiklik değil, bc79c6a / 3bf747c (25fedd2'de geçiyor, 008f17a'da kalıyor).
- Kalan: gerçek ekran, Qt 6.12 ve LTO ile ölçüm yapılmadı (`tools/perf-measure.sh`).

## PERF-03 — Tarihsel statik ve CSV başarısızlıklarını gerçek regresyondan ayırma

- Karar: **Yaz + CI'a ekle**.
- Durum: **yazılım PASS**. Uygulama kodu değişmedi.

| Test | Sınıf | Neden |
| --- | --- | --- |
| `gentoo_manifest` | **gerçek hata** | `centurion-9999.ebuild` 10974 bayt, Manifest 10918 diyordu; `--update` ile yenilendi |
| `advanced_17`, `test_session_audit` | eskimiş test | `saveJson(path, all)` → `saveJson(notesPath(), all)` |
| `gui_completion` | eskimiş test | imza sürümü denetimi `calibrationcoverage::supportedSignature` içinde |
| `health_ui` | eskimiş test (2) | gün okuması arka planda; iki sütun eşiği 760 |
| `review_2026_12` | eskimiş test | `decide` girdisine `gpuAsleep` eklenmiş |
| `six_features` | eskimiş test | çizelge `insights::showIncident` ile açılıyor |
| `health_catalog_redesign` | eskimiş test (4) | arama metni, belirti menüsü, favori listesi; favori yokken bölüm gösterilmiyor |
| `test_lpm_collect` | eskimiş test (2) | bc79c6a: `privacy.txt` eklendi, gizleme Python `scrub()` işlevine taşındı |
| CSV diyaloğu (`appearance-layout`) | sorun yok | 48/48 geçti: 24'ü 4, 24'ü 12 eşzamanlı süreçle (4 çekirdek) |

- `scrub()` şu biçimleri gizlemiyor: `sn : …` (nvme-cli) ve `Device Serial Number …` (ayrıntılı lspci; yalnız bir kısmı
  gizleniyor). Betik bu çıktıları artık toplamıyor; test, toplanmaya başlarsa kalacak biçimde yazıldı.
- Testler: 82 Python testinin tümü geçti. Düzeltilen kontroller, kod geçici olarak bozularak denendi: 15 bozmanın 14'ü yakalandı.
  Yakalanmayan (`interface_status` içinden `wwid`/`subsysnqn` satırının çıkarılması) etkisiz: izin listesi yine reddediyor.
- Dokuz test CI'daki `gui` işine eklendi.
- Kalan: gerçek Gentoo'da `emerge` denenmedi.
- Ek (kullanıcı onayıyla): `doc_consistency::constants_match_doc` de eskimiş testti; aradığı cümle `AUTOTUNE.md`'deki
  "up to 0.3 below the entry threshold" ile eşitlendi. Değer ve belge değişmedi. CI'daki `rust` işini durduran test buydu.

## CAL-A08 — Eylem başına risk, destek, geri okuma ve geri dönüş

- Karar: **Yaz**.
- Durum: **yazılım PASS**.
- Önceden kapalı olan: desteklenmeyen ayar uygulanamıyordu (`collectValues`, yardımcı program `not available`), uygulama
  onayı riskli ayarları sayıyordu, İşlem Günlüğü geri okuma sonucunu ayar başına ayırıyordu.
- Değişiklik (`showAutotuneReport`, yardımcı program değişmedi):
  - `caution`, çakışma veya kararlılık cezası (< -0,05; `application_advice` ile aynı eşik) olan satırda ⚠.
  - "live unverified" yerine ayrı durum: kullanılamıyor, eski, önbellekten, okunamıyor.
  - Seçilen satırın ayrıntısında Risk, Destek, Canlı değer, Geri dönüş.
  - Önerilmeyen ayarın nedeni, ör. `safety audit: …`.
- Doğrulama: gerçek rapor penceresi ekransız açıldı; sekiz satırda riskli, cezalı, kullanılamayan, okunamayan, önbellekli, zaten
  etkin, sahipli ve normal ayar denendi; eski geri okuma ayrıca, İngilizce ve Türkçe. Kalıcı test eklenmedi.
- Kalan: gerçek kalibrasyon verisi olan makinede raporun gözle kontrolü.

## CAL-K01 — Hızlı eleme, belirsizde tam ölçüm

- Karar: **yazma onayı verilmedi**; kullanıcı kalan bütün maddeleri başka modele devretti.
- Durum: **incelendi, kodlanmadı**. Simülasyonda iki aşamalı akış bugünkü bayraktan iyi, varsayılan tam ölçümden iyi değil.
- Ölçüm tablosu, seçenekler ve kalan maddelerin tümü: `KALAN_ISLER_DEVIR_RAPORU_2026-12-22_TR.md`.

### CAL-K01 — 22 Aralık 2026 uygulama kararı

- Kullanıcı kararı: **1 — Yaz**, yalnız mevcut `CENTURION_FAST_SCAN` bayrağı kapsamında.
- Durum: **kodlandı; derleme, simülasyon ve gerçek donanım kabulü açık**. Temel: `58733eb`.
- Mevcut acquisition seçimindeki belirsiz adaylar termal sıralamadan sonra kimlikleriyle tanınır ve tam ölçülür. Keşif/coverage adayları önceki periyodik tam ölçüm politikasını korur; eksik hedefler NaN kalır. Referans, OOM izolasyonu, dose refinement ve confirmation tamdır. Bayrak kapalıyken davranış aynıdır. Dokümantasyon Idle ile sınırlandırıldı.
- Güvenlik: mevcut `may_start` / `Clock::fits`, termal kapılar, güç kaynağı, OOM ve rollback yolları korunuyor; yeni sistem yazımı veya eşik yok. Süre sınırı için tam ölçüm maliyeti kullanılır. Statik diff incelemesi; testler çalıştırılmadı.
- Claude: `cargo test --locked -p centurion-helpers --bin centurion-calibrate fast_scan` ve `cargo test --locked -p centurion-helpers --bin centurion-calibrate fast_probe_keeps_unmeasured_objectives_missing`; ardından tüm calibrate unit testleri. Eşit süre bütçesinde (geliştirme makineleri ve sabit tohumlarla) eski bayrak / yeni bayrak / varsayılan full karşılaştırması: regret, coverage, yanlış eleme, gerçek süre ve enerji, full/partial sayıları. Termal sıra, düşük bütçe, sensör yokluğu, AC/pil geçişi ve OOM/rollback regresyonu; gerçek Legion kabulü ayrı. Holdout/AT-A3 eşiklerine veya baseline'a dokunma. Kanıt olmadan kalite veya süre kazanımı iddia etme.

## CAL-K02 — Kuyruk gecikmesi için ölçüm yeterliliği (22 Aralık 2026)

- Kullanıcı kararı: **1 — Yaz**. Temel: `9195f85`. Durum: **kodlandı; Claude derleme/simülasyon ve donanım kabulü açık**.
- Kuyruk metriği için en az 20 ham / 10 tahmini etkin örnek; her ayrı alt pencere için 5 ham / 2 etkin örnek. Zaman sırası bozulmadan önce pozitif otokorelasyon (en çok 64 gecikme) ile etkin sayı indirgenir; negatif korelasyon sayı artırmaz. Sabit/geçersiz/yetersiz örnekler kuyruk üretmez. Eşzamanlı launcher gruplarının etkin sayıları toplanmaz. Adaptif wake-up erken kararında her pencere için 100 ham/10 etkin örnek ve mevcut CI/600 ham/4 pencere koşulu birlikte aranır.
- Geçerli örneklerde eski expected-shortfall hesabı değişmez; median, güç, throughput gibi mevcut diğer geçerli veriler korunur; eksik kuyruk `Sample` içine eklenmez. Mevcut ölçüm süreleri ve en fazla 6 adaptif pencere sınırı korunur. Yeni sistem yazımı, donanım yükü veya retry eklenmedi.
- Sınır: etkin örnek sayısı kısa gecikmeli bağımlılık için bir eleme sezgisidir, bağımsızlık veya p99 güven aralığı garantisi değildir. Eşikler ölçülmemiştir. Geçmiş kayıtlarda ham sıralı örnek yok; bunları geriye dönük doğrulamadık, mevcut benchmark sürümünü/istatistik formülünü değiştirmedik. Gerçek donanımdaki eksik metrik oranı ve kalite kontrol edilmeli.
- Claude: `cargo test --locked -p centurion-helpers --lib bench::tests` ve `cargo test --locked -p centurion-helpers --bin centurion-calibrate`; sabit, kısa, burst bağımlı, geçersiz, yeterli örnek setleri; termal/CPU/disk farklı yükleri, kısa ve uzun pencere, adaptif açık/kapalı, median korunması, eksik hedefin sıfır olmaması. Gerçek donanımda önceki/yeni sürümün eş bütçeli örnek sayısı, metrik coverage, regret ve ölçüm maliyetini karşılaştır. Yeni eşikleri holdout'a göre ayarlama; gerçek kabul olmadan PASS verme. Statik diff kontrolü dışında test çalıştırılmadı.

## CAL-K07 + CAL-S04 — Termal blok sırası ve önceden belirlenmiş kabul (22 Aralık 2026)

- Kullanıcı kararı: **Yaz**, test devrini Claude yerine **ChatGPT modeline** yap. Temel: `d734211`. Durum: **kodlandı; derleme, simülasyon, donanım kabulü açık**.
- Mevcut `CENTURION_HEAT_BLOCK_AB` bayrağı açıkken ilk space-filling ve sonraki uncertainty-driven aşamalar aynı mixed-block alternasyon durumunu kullanıyor. Tek sıcaklık durumuna sahip blok sırayı tüketmiyor. Kapalıyken cool-first varsayılanı korunuyor. Mevcut `ctx.heat`, `tc`, `t`, `pos`, `budget`, sıcaklık/power kapıları, `Clock::fits`, OOM ve referans sıklığı değişmedi.
- Mevcut `Run` kayıtlarından iki referansla çevrili gözlenmiş mixed segmentlerin sıra, bitiş zamanı, başlangıç sıcaklığı farkı raporlanıyor; eksik/geçersiz zaman veya sensör verisi ayrı kapsam, sıfır değil. Eksik örnek ve eşit olmayan bloklar nedeniyle bu değerler nedensel etki veya tam planın kanıtı değildir.
- CAL-S04: 64 sabit seed, 8 karşıt blok çifti, bilinen termal etki 0,02, ±0,003/0 doğrusal sıra drift'i, sınırlı gürültü; bias ≤0,0005 ve mevcut 95% paired CI için coverage ≥0,85 önceden belirlenmiştir. Koşulmadı, eşikler değiştirilmedi. Kapsam: eş workload ve tam bloklar; gerçek LOSO, düzensiz süre, eksik örnek, sıcaklık/power davranışı ayrı kabul gerektirir.
- ChatGPT test devri: `cargo test --locked -p centurion-helpers --bin centurion-calibrate thermal_ -- --nocapture`, ayrıca tam calibrate ve helpers unit testleri, sabit eş-bütçeli termal simülasyon ve gerçek donanım. K01/K02 ile birlikte toplu devir belgesindeki güvenlik ve kabul maddelerini takip et; AT-A3 testleri ve baseline değiştirilmez.

## CAL-K10 — Sıralı ABBA aday yarışı (22 Aralık 2026)

- Kullanıcı kararı: **1 — Yaz**; test devri **ChatGPT**. Temel: `cf04c96`. Durum: **kodlandı; derleme, simülasyon, fiziksel cihaz kabulü açık** (bu belgeyi değiştiren kod commit'i).
- İsteğe bağlı CLI: `--verify-race "A,B,C" --goal gaming --rounds 8`. 2–4 onaylı farklı preset, aynı değişen tunable anahtarları, tek açık hedef, yalnız idle full suite, 3–12 tur (varsayılan 6). Normal Verify ve yönetilen GUI seçenekleri değişmedi. IO/device/load yarışa dahil değil.
- Her canlı adayın aynı turdaki bağımsız ABBA/BAAB bloğu, ortak ilk-tur ölçeği, dönen/terslenen aday sırası. Minimum üç tam tur. Referansa göre negatif veya pozitif bir rakibin eş-turlu farkına göre geride kalan aday elenir. Bonferroni düzeltmesi başlangıçtaki tüm aday-referans ve aday çiftleri × tüm olası look sayısı üzerinden sabittir. Belirsizlikte eleme yok. Ölçüm izin verilen en fazla 4 × aday × tur çalıştırma ile sınırlıdır.
- Mevcut Verify anahtar/erişim kontrolleri, root preset deposu, Runner, journal, kalibrasyon hold ve teardown tekrar kullanılır. Eksik/refused/OOM örnek, metrik/hedef kapsamı kaybı, güç/bağlam/baseline değişimi, interrupt veya restore hatasında öneri yok. Yarış sonucu Apply makbuzu, öğrenme satırı veya otomatik uygulama üretmez; eski makbuzları da iptal etmez. Seçilen aday için ayrı Verify gerekir.
- Sınırlama: ilk tur ölçeği ölçüme dayalı; t aralıklarının nominal kapsaması bağımsız bloklar varsayar. Termal carryover ve gerçek donanım gürültüsü ayrıca ölçülmeli. Henüz süre/kalite/güvenlik kabulü yok; eş bütçeli karşılaştırma ve gerçek cihaz testi ChatGPT'ye devredildi.

## SC-PREVIEW — NVIDIA PowerD sahne önizlemesi (22 Aralık 2026)

- Kullanıcı kararı: **1 — Yaz**, test devri **ChatGPT**. Temel: `332ca12`. Durum: **kodlandı; derleme, GUI ve fiziksel cihaz kabulü açık** (bu belgeyi değiştiren kod commit'i).
- Çözümlenmiş sahnenin Optimizations profilinde `cpu.smt=off` veya CCD/P/E-core park isteği (CCD indeksleri ve eski rol isimleri) varsa mevcut Execution plan notuna ve Current dependencies sekmesine aynı koşullu PowerD bilgisi eklenir. On/none, Reset/Unchanged, eksik preset ve ilgisiz anahtarlar uyarı üretmez. Onaylı root kaydı güncelse gerçek onaylı değerler, değilse düzenleyicide istenen değerler okunur.
- Sadece görünür `/proc/<pid>/comm` dosyalarındaki tam `nvidia-powerd` eşleşmesi aranır. Bulunmaması servisin kesinlikle kapalı olduğu anlamına gelmez; metin bunu açıkça belirtir. CPU offline planı, cihaz desteği, game ownership, onay ve yürütme anındaki süreç durumu farklı olabilir; bilgi kesin işlem vaadi değildir.
- Yeni servis çağrısı, sysfs yazımı, onay, preset kaydı veya Apply yolu yok. Mevcut helper guard, CPU offline'dan önce durdurma ve orijinal duruma dönüşte başlatma mantığı değiştirilmedi. TR çeviri ve sentetik proc fixture içeren `scenepolicy` testleri eklendi; çalıştırılmadı.

## PERF-02 — Health Center açılış/görünürlük ölçüm altyapısı (22 Aralık 2026)

- Kullanıcı kararı: **1 — ölçüm altyapısını yaz, testi ChatGPT'ye devret**. Temel: `d49e45b`. Durum: **ölçüm altyapısı kodlandı; derleme, ölçüm, cihaz kabulü açık** (bu belgeyi değiştiren commit). Lazy-load refactor yapılmadı.
- Mevcut `gui/src/perfprobe.h` ve `CENTURION_PERF_LOG` genişletildi. Ek Health kayıtları yalnız `CENTURION_PERF_HEALTH=1` ve açılabilir log dosyası birlikte olduğunda oluşur. Kapalı durumda yeni dosya okuma/yazma, event filter, timer veya clock/RSS örneklemesi yok.
- Ana pencere constructor gövdesi, HealthTab constructor, sampler/arayüz/monitor kurulum parçaları, üç Optimizations sayfasının bağlandığı bölüm, Health sayfa/araç gezinmesi, görünür katalog rebuild, kernel taraması ve yanıtı, overview dispatch/discovery/yanıtı, sampler tick/worker ölçülür. Monotonik wall, thread/process CPU süreleri ve process RSS önce/sonra kaydedilir; mevcut global startup/PSS/exec/mem satırları değişmedi. İç içe span'lar toplanmaz; thread CPU aynı çağrı/işçiye ait, process CPU eşzamanlı işleri de içerir, RSS farkı özgül Health tahsisi değildir.
- Pasif show/hide/ilk parent Paint dispatch gözlemleyicisi, görünmeden oluşturulma ile ilk görünümü ayırır; hide-before-paint için süre üretmez. Bu paint noktası tüm alt widget'ların veya compositor'un çizimi tamamladığı anlamına gelmez. Yeni timer, tab walk, hardware probe, privileged helper, dGPU sorgusu veya yaşam döngüsü değişikliği yok. Var olan uygulama arka plan faaliyetleri aynen sürer; ölçüm onlardaki olası dGPU uyanmalarını önlediğini iddia etmez.
- Sentetik enabled/disabled/no-log CTest case'leri yazıldı, çalıştırılmadı. Eş koşullarda tekrarlı Home başlangıç, tray, Health başlangıç, ilk/ikinci Health görünümü ve arka plan maliyetini ölç. dGPU runtime durumunu pasif izle; otomatik tüm sekme gezme ve NVIDIA araçları yok. Ölçüm sonuçları olmadan tasarruf/yeni lazy-load kabulü iddia etme. UI ile sampler/monitor servislerinin ayrılabilirliği için sonraki kod kararı ayrı kullanıcı onayı.


## CAL-K09 — Bütçeli bağımlılık kontrol ölçümü (22 Aralık 2026)

- Kullanıcı kararı: **1 — Yaz**; test devri **ChatGPT**. Temel: `9b51ce6`. Durum: **kodlandı; derleme, simülasyon ve fiziksel cihaz kabulü açık** (bu belgeyi değiştiren commit).
- `CENTURION_DEPENDENCY_CHECK=1` ile yalnız idle tasarımın her ikinci sequential batch'inde mevcut coverage kotasından bir aday yerine önceki tam, temiz ve referansla çevrili cool singleton tekrar ölçülebilir; faz başına en çok üç farklı anahtar. Çok metrikte güçlü etki önce; yalnız halen izinli değer, mevcut unsafe/refused dışı. Karar odaklı adaylar, ölçüm kotası, mevcut referans sıklığı, confirmation/refinement rezervi ve Runner kapıları korunur; tüm kalan batch ve rezerv için tam ölçüm maliyeti sığmalı. Varsayılan kapalı.
- Mevcut iki referans arası/turlar arası log sapması kontrol edilir; eşiği aşan sapmada `reference_shift` kaydı ve fazın sonraki dependency kontrolleri durur. Eksik/geçersiz ölçüm sıfır sayılmaz. Eşik: üç kat max(metrik gürültü tabanı, önceki referans log scatter); güven aralığı değildir.
- Quality JSON `dependency_control`: config, önceki/yeni run indeksleri, metrik bazlı raw log kontrast ve reproduced/changed/missing; yetersiz ölçüm incomplete, referans kayması ayrı. Singleton–metrik ilişkisi tanısaldır; çok ayarlı etkileşim/nedensellik, eski model satırlarının geçersizliği veya otomatik Apply iddiası yok. Normal satır işleme, tarihsel baseline ve strict mekanizması değişmedi. Ek slot yok; gerçek sistem yazımı/süre ve kalite etkisi ölçülmedi.
- Test devri ortak belgede; Rust testleri eklendi ama çalıştırılmadı. Flag açık/kapalı eş-bütçeli simülasyon, gerçek kayma, eksik veri ve rollback doğrulaması gerekli.


## CAL-S05 — Bayrak bazında güvenli geri dönüş ve imza uyumluluğu (22 Aralık 2026)

- Kullanıcı kararı: **1 — Yaz**; test devri **ChatGPT**. Temel: `2c1f7af`. Durum: **kodlandı; derleme, A/B simülasyon ve fiziksel cihaz kabulü açık**.
- Mevcut idle/load adaptive (6/7) ve IO global/scoped (7/8) protokolleri artık aynı designed fit'e giremez. Idle cold-cache isteği 22/23 olarak ayrıca ayrılır (yazım başarısının kanıtı değil). Eski benchmark satırları yalnız standard sette eski düşük ağırlığı korur, bilinmeyen gelecek sürümler dışarıda kalır; raw kayıtlar mevcut retention dışında silinmez. Field kaynak kuralları ve unsafe/restore/IO ledger korunur.
- Model tüketicisi GUI env'sine değil en yeni bilinen tasarım protokolüne bakar. Flag kapatıp standart protokolle yeni ölçüm oluşturulduğunda uyumlu standart geçmiş yeniden kullanılır. Hint, progressive coverage, referans scatter/shift ve power kaynak seçimi farklı protokolleri karıştırmaz; Verify farklı protokolü model tahminiyle kıyaslamaz. Cache anahtarı protokol ve shared-kernel bayrağıyla ayrılır. Legacy baseline/quality tag'i yalnız tek anlamlı surviving session rows varsa çıkarılır; diğerleri karşılaştırma dışı.
- Eski etiketsiz OAT sadece mevcut standard fallback olarak tutulur; geçmiş etiketsiz adaptive/cold-cache OAT'nin kesin kökeni bilinemiyor. Yeni OAT kaydı `bv` taşır. Yeni protokolleri eski binary'nin anlayacağı garanti edilmez; rollback bu sürümde flag kapatma + yeni ölçümdür, binary downgrade değil. Normal retention kayıtları sürebilir; geri dönüş için ham imza yedeğini tut.
- Kalite JSON ve salt okunur rapor flag isteklerini, bv, fast run sayısı ve aktif/uyumsuz designed satır sayısını gösterir. Bayrakları otomatik açma, geçmişi silme, yetki veya donanım yazımında yeni yol yok. Tüm bayrakların eş koşullu kabulü henüz NOT RUN.


## CAL-A03 — Yerel duyarlılıkla ölçüm adayı eleme (22 Aralık 2026)

- Kullanıcı kararı: **Yaz, eldeki her şeyi experimental/main'e pushla, toplu test devrini Claude'a yap.** Temel: `9345148`. Durum: **kodlandı; derleme, simülasyon, gerçek cihaz kabulü açık**. Önceki ChatGPT devirlerinin alıcısı bu turda Claude olarak değiştirildi.
- `CENTURION_LOCAL_SENSITIVITY=1` yalnız idle/load sequential acquisition'da; default off. Random pool'daki aday yalnız aynı bağlam/heat state'de bir gerçek anahtar açısından farklı, bu batch'te daha önce seçilmiş komşuyla kıyaslanır. Optima, target-derived (pair corners ve companion dahil) adaylar doğrudan elemeden korunur. Kalan pozitif aday sayısı batch'i doldurabilmeli; en fazla 24 kontrol, 2 skip.
- Aynı bağlam/source/bv/kernel/env'de en az 16 tam, temiz row; power wait, baseline shift ve bilinen dependency stale durumda normal acquisition. Her objective fit en az 16 obs, LOSO cover >=0,8; exact bilinen değer, finite ve pozitif prior/post var, bilgi >=0,5. Evidence-corrected |etki| + 3 SD mevcut MARGIN altında olmalı. Eksik fit, geniş interval, extrapolation, bağlam/ısı değişimi, belirsiz kontrast eleme üretmez. Heuristik, simultane CI veya gerçek etkisizlik ispatı değil.
- Eleme yalnız batch içinde yeniden hesaplanır; persistent blacklist, otomatik Apply, model/prune/risk/margin/SEEN_ALPHA/holdout, coverage, confirmation veya journal yazım yolları değişmez. Quality JSON local_sensitivity kontrol/skip sayısı; gerçekleşen run/yazım/süre tasarrufu değildir. Yeni Rust testleri yazıldı, çalıştırılmadı. Claude devri bütün önceki maddeleri kapsar; CAL-A04 ve sonraki maddeler ayrıca onaylanmadan yazılmayacak.
