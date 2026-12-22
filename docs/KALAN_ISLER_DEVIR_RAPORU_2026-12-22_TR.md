# Centurion — Kalan işler devir raporu

22 Aralık 2026 · arabcian/centurion · güncel uzak uç: `a4c61e07a9d755cea142553c942483605b9e98d9` (`main` = `experimental`)

Görev: `experimental` dalında bu rapordaki açık maddeleri kullanıcıdan **tek tek onay alarak** kodla.

## 1. Devralacak modele talimat

Türkçe yanıt ver; kod, commit ve kod yorumu İngilizce. Önce gerçek repository'nin temiz olduğunu, origin URL'sini ve
`git fetch origin` sonrası uzak `experimental` ve `main` SHA'larını doğrula. Dal ilerlemişse bu raporun SHA'sıyla karşılaştır;
araya giren commit'leri yok sayma. Aynı depoda başka oturumlar da çalışıyor.

Yeni bir iş yazmadan önce kodu ve çağrı zincirini incele, maddenin gerçekten açık olduğunu doğrula, sorunu ve önerilen
çözümü kullanıcıya açıkla. Her madde için ayrı **1 — Yaz / 2 — Atla** onayı al. Atlanan maddeye dokunma, kararı kaydet.
Kodlanmış ama kabulü eksik maddeyi yeni geliştirme diye tekrar yazma.

Kod olabildiğince sade, kısa, verimli ve mevcut altyapıyı kullanan biçimde olmalı. İşlevsellik, hata yönetimi, güvenlik ve
geri dönüşten ödün verme. Gereksiz cache, bağımlılık, framework, yardımcı katman ve telemetri ekleme. İlgisiz ölü kodu
silme, bildir.

Testleri Claude çalıştırır. Çalıştırılmamış testi geçti sayma. Yaklaşık üç onaylı kod maddesinden sonra toplu devir raporu
çıkar. Donanım doğrulaması yoksa kabul açık kalır. Ölçülmemiş performans kazancını tamamlandı sayma.

Push: kullanıcı istediğinde kapsamı aynen uygula, başka modelin commit'ini koru, force-push yapma. `main` ve `experimental`
fast-forward ile eşit tutulur; fast-forward mümkün değilse dur ve sor. Bu rapor tek başına yeni kod veya push onayı değildir.

Depo kuralları:

- Sürüm 0.9.x kalır; CHANGELOG kaydı 0.9.0 altına eklenir.
- Yeni görünen her GUI metni `gui/i18n/centurion_tr.ts` içinde Türkçe çeviri ister.
- Arayüzde önce simetri; pencere yaklaşık 1844x852.
- Her karar ve sonuç `docs/KALAN_ISLER_KARARLARI_2026-12-21_TR.md` dosyasına eklenir.

## 2. Güncel dal ve commit durumu

Önceki turun bütün commit'leri `main` ve `experimental` içinde. Son aktarımın (`70e5bdb`) üzerine başka oturumlardan 19 commit
geldi: Testing sayfası, NVIDIA Curve Optimizer ve Intel undervolt düzeltmeleri. Bu raporun maddelerine dokunmuyorlar.

| Madde | Commit | Durum | Kalan |
|---|---|---|---|
| AT-A3 | `2c5e0e7` | Kodlandı, **kabul FAIL** | Bölüm 3 |
| A15-18 / A15-16, A15-21 | `debe78d` / `ba0f2dc` | Yazılım PASS | — |
| CAL-S01 | `8f0ced4` | Yazılım PASS, donanım açık | Panikte fan kilidi ve sahne gücünün geri yüklenmesi, gerçek Legion |
| CAL-A06 | `25fedd2` | Yazılım PASS, donanım açık | Gerçek ABBA + uygulama; rollback'in kendisinin başarısız olması |
| PERF-01 | `4ee05ff` | Yazılım PASS (Scenes ilk açılış p50 113 → 75 ms, konteyner) | Kullanıcı makinesinde `tools/perf-measure.sh` |
| PERF-03 | `3b7b9a6`, `e51be83` | Yazılım PASS | Gerçek Gentoo'da `emerge` |
| CAL-A08 | `70e5bdb` | Yazılım PASS | Gerçek kalibrasyon verisiyle raporun gözle kontrolü |

Ayrıntı, ölçüm tabloları ve yöntem: `docs/KALAN_ISLER_KARARLARI_2026-12-21_TR.md`. Bu maddeler tekrar kodlanmayacak.

`a4c61e0` üzerinde bu rapor için çalıştırılan testler (bulut konteyneri, gerçek cihaz yok):

| Test | Sonuç |
|---|---|
| GUI ctest (offscreen) | 158/158 geçti |
| Python (`gui/tests/*_test.py`, `tests/test_*.py`) | 80 dosyanın tümü geçti |
| `centurion-helpers --lib` | 776 geçti, 0 kaldı, 4 ignored |
| `centurion-calibrate` | 68 geçti, 0 kaldı, 9 ignored |
| CI | `rust` ve `deny` geçti; `gui` rapor yazılırken sürüyordu |

Çalıştırılmayan: diğer Rust paketleri yerelde (CI `rust` işinde geçti) ve uzun simülasyonlar (bölüm 3).

## 3. Kanıtlanmış açık hata

### AT-A3 — Bağımsız makinede güçlü etki tespiti · P1 · kod var, kabul FAIL

Kullanıcı kararı: değişikliği **tut, FAIL olarak kaydet**. Yeni düzeltme için ayrı onay gerekir.

Kaynaklar: `autotune.rs` (`assess_seen`, `SEEN_ALPHA`), `model.rs` (`seen_contrast`), `centurion-calibrate.rs`
(`with_coverage`), `calsim.rs` (`seen_independent_holdout`, `seen_test_rates`).

| Test | Sonuç (`2c5e0e7`; bu rapor için tekrar koşulmadı) |
|---|---|
| `seen_independent_holdout` | **FAIL**: makine 71 tespit 0,886 (hedef ≥ 0,90); 113 = 0,955 ve 181 = 0,905 geçti |
| `seen_test_rates` | **FAIL**: makine 7 yanlış alarm 4/42 = 0,095 (sınır 0,05); test burada durdu, 19 ve 43 koşulmadı |
| `sim_regression` | **FAIL**: realistic `false_seen` 0,095 (baseline 0); gaming regret 0,110 → 0,074 (iyileşme, test iki yönlü) |
| `optimism_sim_regression`, `loso_against_loo` | geçti; oturum sapması 0,10'da LOSO kapsaması 0,71 |

Bilinen: 24 kaçışın yaklaşık yarısında güçlü etkinin olduğu kontrastta veri yetersizdi. 8 yeni tohumla yapılan ek ölçümde
yanlış alarm 5/320 idi; 4/42 küçük örneklem etkisi olabilir, ama FAIL sonucunu değiştirmez.

Kurallar: `SEEN_ALPHA`, eşik, tohum, tolerans, baseline veya geçme şartı değiştirerek sahte PASS üretme. Holdout 71/113/181
üzerinde ayar seçme; geliştirme makineleri 7/19/43. `CENTURION_SIM_BASELINE=write` kullanma. Yanlış alarm testinin örneklem
büyüklüğü sorgulanacaksa bunu kabul ölçütü değişikliği olarak kullanıcıya sor.

```bash
cargo test --locked --release -p centurion-helpers --bin centurion-calibrate "calsim::seen_independent_holdout" -- --ignored --exact --nocapture
```

Aynı komutu `seen_test_rates`, `sim_regression`, `optimism_sim_regression` ve `loso_against_loo` için de çalıştır; biri
kalırsa diğerlerini atlama.

## 4. Sıradaki madde: CAL-K01 — incelendi, kodlanmadı

**CAL-K01 · P2 · onay verilmedi, kullanıcı devretti.** Kapsam: hızlı probe üzerine iki aşama: düşük maliyetli eleme,
belirsizlerde tam probe; ölçüm bütçesini ve eksik veriyi koru. Kabul: aynı kalite, süre/enerji, bütçe sınırı; belirsizler
yanlış elenmez.

Kodda bugün:

- `CENTURION_FAST_SCAN` varsayılan olarak kapalı ve yalnız Idle fazında çalışıyor (`fast_scan_ok`). `docs/AUTOTUNE.md` ise
  "idle/load" diyor; **belge yanlış**.
- Hangi koşunun tam olacağını belirsizlik seçmiyor: `Design::exec` her üçüncü tasarım koşusunu ve bütün referansları tam ölçüyor.
- Eksik hedefler NaN kalıyor (`fast_probe_keeps_unmeasured_objectives_missing`), süre her koşudan önce denetleniyor
  (`Design::may_start`). Bu iki şart zaten sağlanıyor.
- Hızlı koşu tahmini süreyle yalnız yaklaşık %17 kısa (`est_secs`: 8,7 / 10,5 s) ama dört hedeften sadece gücü öğretiyor.

Simülasyon: `calsim`'in geçici kopyası, eşit süre bütçesi, tohum 201–206 (holdout makineleri kullanılmadı). Regret, dört hedefin
ortalaması, düşük iyi; ± eşleştirilmiş farkın standart hatası.

| Politika | Gerçekçi, 3 makine, n = 18 | Varsayılana fark | Klasik (yalnız gecikme), n = 6 |
|---|---|---|---|
| Hep tam ölçüm (varsayılan) | 0,079 | — | 0,057 |
| Bugünkü bayrak | 0,125 | +0,046 ± 0,008 | 0,116 |
| K01: elemenin üçte ikisi hızlı, belirsizde tam | 0,090 | +0,011 ± 0,008 | 0,114 |
| Elemenin tamamı hızlı, belirsizde tam | 0,103 | +0,024 ± 0,007 | 0,274 |
| Dört hedefi de %60 sürede ölçen varsayımsal kısa koşu | 0,075–0,076 | −0,003 ± 0,009 / −0,002 ± 0,006 | 0,057–0,062 |

Sonuç: iki aşamalı akış bugünkü bayraktan iyi, varsayılandan iyi değil. "Aynı kalite" şartı varsayılan olmasını desteklemiyor.
Son satırın süre ve gürültü değerleri varsayımdır, ölçüm değildir. Enerji ve gerçek donanım ölçülmedi. Geçici kopya depoya
eklenmedi.

Kullanıcıya sunulacak seçenekler:

1. **Yaz, yalnız bayrak (önerilen):** bayrak açıkken belirsizliğe göre seçilen koşular hep tam; belge düzeltilir. Varsayılan aynı.
2. **Bayrağı kaldır:** varsayılandan kötü ölçüldüğü için kod ve belgeden silinir.
3. **Atla.**

## 5. Calibration ve Autotune — bekleyen geliştirme kararları

"Kodda bugün" sütunu `a4c61e0` üzerinde kod okumasıdır; ölçüm değildir. Kısaltma: `cal` = `bin/centurion-calibrate.rs`.
Her madde için çağrı zinciri yine de incelenmeli.

| Madde | Öncelik | Kapsam ve minimal yaklaşım | Kodda bugün | Kabul |
|---|---|---|---|---|
| CAL-K02 | P2 | Kuyruk yüzdelikleri için asgari etkin örnek sayısı; bağımlı örnekleri bağımsız sayma. | `CENTURION_ADAPTIVE_PROBES` (kapalı) uyanma probe'unda ≥ 4 pencere ve ≥ 600 örnek istiyor. Genel `bench::tail()` için alt sınır yok: 5'ten az örnekte hepsinin ortalamasını döndürüyor. Yalnız karışık okuma ≥ 20 örnek arıyor. | Kısa/gürültülü çalışmada erken başarı yok; örnek sayısı/coverage. |
| CAL-K07 | P2 | Zaman blokları, termal bağlam ve sıra etkisini ayır; mevcut blok randomizasyonunu kullan. | `CENTURION_HEAT_BLOCK_AB` (kapalı) sıcak/soğuk sırasını gruplar arasında değiştiriyor (`thermal_block`). Model zaman, konum, sıcaklık ve güç bütçesini zaten bağlam olarak alıyor. | Sabit seed, drift, eş yükle A/B; order bias ve LOSO kapsaması. |
| CAL-K09 | P2 | Ölçüm/ayar bağımlılıkları için bütçeli periyodik kontrol probe'u. | Space-filling'de her 6 koşuda bir referans (`ref_due`), sonra her grupta; geçmişe göre kayma `baseline_shift` ile bildiriliyor. Metrik–ayar bağımlılık haritası yok. | Bilinen bağlaşım, stale baseline, yazım sayısı ve süre. |
| CAL-K10 | P2 | Sıralı aday yarışını mevcut ABBA/Verify ile birleştir; karar kalitesi ve güvenlik korunmalı. | `--verify --sequential` tek preset'i 3. bloktan sonra Bonferroni ile erken durdurabiliyor (`SEQ_MIN`, `seq_decided`). Birden çok adayı yarıştıran akış yok. | Aynı risk/kapsamda örnek sayısı ve geri dönüş. |
| CAL-S04 | P2 | Mevcut randomize bloklar için önceden belirlenmiş istatistiksel kabul; veriyi görüp eşiği oynatma. | Dengeli tasarım ve ABBA var; sıra etkisini ölçen kabul testi bulunmadı. K07 ile birlikte ele al. | Sabit simülasyon, sıra etkisi ve bias raporu. |
| CAL-S05 | P2 | Özellik bayrağı bazında güvenli geri dönüş; önceki ölçüm imzaları uyumlu veya açıkça geçersiz. | Bayraklar tek tek kapatılabiliyor; ölçümü değiştirenler ayrı benchmark sürümü alıyor. Bayrak başına kalite kabulü yok. K01 tablosu `FAST_SCAN` için ilk örnek. | Açık/kapalı eş karşılaştırma, karar ve regresyon. |
| CAL-A03 | P2 | Yerel duyarlılıkla aday eleme, güven aralığı geniş adayları tut, bağlam değişince eski eleme geçersiz. | `prune` ve `prune_optimism` (`model.rs`) risk/marjla eliyor; yerel duyarlılıkla eleme yok. | Regret, bağlam değişimi, yetersiz veri geri dönüşü. |
| CAL-A04 | P2 | Önce profil çıkar; kanıt yoksa kod yazma. | `Memo` tam anahtarlı, parça başına 256 KiB sınırlı (fit başına 4 MiB). İsabet oranı ölçülmedi. | Cold/warm hit-rate, RSS, gecikme, invalidation ve tahmin eşliği. |
| CAL-M06 | P2 | Mevcut LOSO için artımlı/periyodik hesap fizibilitesi; bağımsız oturum ayrımlarını koru. | `loso()` tam fit'te hesaplanıyor, en yeni `LOSO_SESSIONS` oturumla sınırlı; `refit` saklı değeri kullanıyor. Önce süre payını ölç. | Tam fit referansıyla kalite ve süre; yüksek oturum ofsetinde coverage. |
| CAL-K11 | P2 | AC/pil ve eksik telemetriye uyumlu örnekleme sıklığı; gözlenmeyeni sıfır sayma. | `battery_cadence` pilin güncelleme periyodunu ölçüyor, `idle_w_battery` örneklemeyi ona göre ayarlıyor. Büyük bölümü var olabilir; açık kalan gerçek pil kabulü. | Enerji, örnekleme boşluğu, süre sınırı ve gerçek pil. |
| CAL-M04 | P3 | Amaçlar arasında değişmez kernel verisini kontrollü paylaş; mevcut Arc/fit sahipliğini incele. | **Kod var, kapalı:** `CENTURION_GP_SHARED_KERNEL`, tek kayıtlı, testli (`kernel_cache_*`). "Karşılık yok" diyen eski arşiv tablosu güncel değil. İş, ölçüm ve varsayılan kararı. | Numerik eşlik, bellek, eşzamanlılık. |
| CAL-M05 | P3 | Cholesky faktörü cache için doğruluğu kanıtlanmış anahtar, invalidation, bozuk kayıt halinde tam fit. | Kalıcı faktör cache'i yok; hiperparametreyle `refit` var. | Cold/warm, bozuk kayıt, tolerans ve RSS. |
| CAL-M07 | P3 | Sınırlı kalıcı işçi havuzu; tek mevcut worker mekanizmasını kullan, oversubscription önle. | `par.rs` çağrı başına `thread::scope` kuruyor, iç içe çağrıyı satır içi çalıştırıyor; `CENTURION_PAR_MIN_ITEMS` eşiği var. Önce kurulum maliyetini ölç. | İptal, kapanış, worker sınırı, deterministik çıktı. |
| CAL-M09 | P3 | Rank-k Cholesky update yalnız sayısal stabilse; residual ve başarısızlıkta tam fit fallback. | Karşılığı bulunmadı. | Ill-conditioned veri, residual, tam fit eşliği ve süre. |
| CAL-M10 | P3 | Bellek bütçesine göre faz planlama, daha az bellekten deterministik ve güvenli fallback. | Balast boyutu `MemAvailable`'a göre seçiliyor, 1 GiB altında başlamıyor, bellek azalınca duruyor. Faz sırası belleğe göre planlanmıyor. | Düşük bellek, büyük tahsis, kalite ve süre eşliği. |

M04, M05, M07, M09 ve A04 hız odaklıdır: önce profil, sonra kod kararı.

## 6. Performans, arşiv ve koşullu kapsam

| Madde | Öncelik | Sonraki karar | Kodda bugün / blokaj |
|---|---|---|---|
| PERF-02 | P2 | HealthTab lazy load: görünürlük yaşam döngüsünü ayırma fizibilitesi. Kabul: kör dGPU uyandırması yok; görünürlük ve Qt/Health senaryoları. | `HealthTab` açılışta kuruluyor (`mainwindow.cpp`), alt sayfaların bir bölümü `LazyWidget`. `mainwindow` kurulur kurulmaz ona sayfa ve fan denetimi bağlıyor. Önce açılış payını ölç. |
| GUI-ARCH | P2 | Arşivdeki kayıp GUI kimliklerini özgün kabul ve çağrı zinciriyle eşleştir. | `docs/GUI-BOLUM5-TARAMA_2026-12-20_TR.md` ve `docs/GUI-TUR43-*.tsv`. Somut kanıtı olmayan maddeyi kodlama. |
| FIX-ARCH | Kaynak bekliyor | FIX-01–21'in özgün metinlerini kullanıcıdan iste. | Depoda yalnız numaralar ve toplu atıf bulundu; `EXPERIMENTAL_HANDOFF_2026-12-20_TR.md` bölüm 6 da metinlerin eksik olduğunu yazıyor. Metin uydurma. |
| SC-PREVIEW | P2 | Sahne önizlemesine NVIDIA powerd çakışması için salt-okunur bilgi satırı. Kabul: çıktı doğru, cihaza yazım yok. | Sahne önizleme kodunda (`scenes.cpp`, `scenestab.cpp`) powerd satırı yok. Helper, CPU'lar kapatılmadan önce powerd'yi zaten durduruyor (`tune.rs`, `powerd_pause`). |
| HW-ARCH | P0/P1 | Gerçek cihaz kabulü; yeni özellik olarak kodlama. | GPU no-wake, model/nesil, AC/pil, suspend, GameMode, HDR, scene sahipliği ve recovery. |
| PKG / RY-07/08 / HC-LIMIT | P3 | Ayrı kullanıcı kararı. | Açık destek matrisi ve kapsam gerekir. |

## 7. Kod var, kabul açık — tekrar kodlama

Aşağıdakiler gerçek cihaz veya oturum istiyor; bu turda cihaz yoktu.

| Paket | Gerekli kabul |
|---|---|
| CAL-S01, CAL-A06, CAL-A08, PERF-01, PERF-03 | Bölüm 2'deki "Kalan" sütunu |
| A15-13 / A15-14 | Taint'li gerçek çekirdek; Legion GUI + health-reader, btrfs/F2FS, gerçek EPERM |
| A15-15 / A15-19 / A15-20 | Kendi test devirlerindeki kabul senaryoları (N1–N6, F1–F7, R1–R6) bu turda ayrıca koşulmadı; yalnız mevcut test takımı çalıştı |
| NEW-01 / FW-ZERO | Aynı ayarın bağımsız geri dönüş değeri doğrulanmadan recovery yazımı kapalı; tasarım ayrı onay |
| 48H-01–11, AT-C4, AT-E1 | Fan, NVML, Intel MSR, sched_ext, AC, journald, bootguard |
| SEC-01 / FW-01 | Firmware yönlendirme/yazma reddi ve kullanıcı onayı |
| SC-GAME / 30C/D / UI-REFRESH | Plasma ve HiDPI; scene sahipliği |
| AT-C2 / LLT-04 / RY-05 / AT-A1 / AT-A2 / AT-OPTIMISM / AT-C3 / AT-C6 | Gerçek imza, DMI, CO readback, telemetri |

Atlananlar: **NEW-02** ve **AT-C5**. AT-C5 ile örtüşen **CAL-A07**, kullanıcı yeniden açmadıkça sunulmayacak.

## 8. Takip sırası ve teslim

Öneri: CAL-K01 kararı → CAL-K02 → CAL-K07 + CAL-S04 (aynı kod) → CAL-K10 → SC-PREVIEW → PERF-02 ölçümü → diğer P2 → P3.
AT-A3 için yeni bir fikir varsa öne alınabilir. Kullanıcı sırayı değiştirebilir; her madde ayrı onaya bağlı.

Test komutları:

```bash
cargo test --locked --workspace
```

```bash
cmake -S gui -B build -DCENTURION_BUILD_TESTS=ON && cmake --build build --parallel 2 && QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

```bash
for t in gui/tests/*_test.py tests/test_*.py; do python3 "$t" || echo "FAIL $t"; done
```

CI `rust` işinde clippy var ve yerelden daha yeni bir Rust kullanabilir; push sonrası CI sonucuna da bak.

Her teslimde doldur: madde, kullanıcı kararı, durum (kodlandı/atlandı/ölçüm bekliyor/FAIL/PASS), gerçek commit SHA, hata ve
güvenlik kontrolü, komut ve gerçek sonuç, cihaz ihtiyacı, kalan risk. Başarısız testi gizleme; eski PASS'i yeni SHA'ya taşıma.

Sınır: bu rapor kalan işlerin güncel kodla karşılaştırılmasıdır, bütün deponun denetimi değildir.
