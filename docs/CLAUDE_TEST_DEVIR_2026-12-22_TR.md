# Centurion — Claude toplu test devri (22 Aralık 2026)

CAL-K01, CAL-K02, CAL-K07 / CAL-S04, CAL-K10, SC-PREVIEW, PERF-02, CAL-K09, CAL-S05, CAL-A03 ve önceki açık kabuller

22 Aralık 2026 (TRT) · arabcian/centurion · hedef: experimental ve main · önceki kod ucu: `7b16599f04f1a8b0d186e66ac1b2fa40bdabf391` · CAL-K10: `332ca127` · SC-PREVIEW: `d49e45ba` · PERF-02: `9b51ce6b9d7c8704750f31977d5eb3d9a1cc58de` · CAL-K09: `2c1f7af265c100d31931443f6c6fda5ac8eb85db` · CAL-S05: `9345148c3aa91499d67dcc2c462741620ad081b3` · CAL-A03 parent (araya giren 9 commit dahil): `a0ae2dea2984d7890719ab64a1fd8e89d302baa9` · CAL-A03: bu belgeyi kodla birlikte ekleyen commit

## 1. Devralacak Claude modeline

Türkçe yanıt ver; kod ve commit açıklamaları İngilizce. İlk iş uzak uçları ve temiz çalışma ağacını doğrula; dallar ilerlediyse aşağıdaki commit'lerin ancestor olduğunu ve araya giren farkları kontrol et. Başka oturumların değişikliklerini silme veya force-push yapma. Bu rapor test devridir: yeni geliştirme maddesini kullanıcıdan ayrı onay almadan kodlama. Testte bulunan hatayı açıkça bildir, düzeltme gerekiyorsa minimal yaklaşım ve onay iste. CAL-K10, SC-PREVIEW ve PERF-02 ölçüm altyapısı eklendi. PERF-02 ölçüm/kabulü hâlâ açıktır. CAL-K09, CAL-S05 ve CAL-A03 da eklendi; testleri açık. Bu turda kullanıcı testleri Claude'a yeniden atadı.

Kullanıcının CLAUDE.md ilkeleri: varsayımları açıkla, önce sorunu doğrula, minimum kodla çöz, yalnız ilgili çağrı zincirine dokun, başarıyı testle doğrula. İlgisiz ölü kod varsa bildir; silme. Son kullanıcı kararı: tüm bu maddelerin testlerini Claude yürütür; eski ChatGPT test devri tarihsel kayıttır. Yeni kod/değişiklik/push için kullanıcıdan ayrı onay al.

Kaynaklar:
- `docs/KALAN_ISLER_DEVIR_RAPORU_2026-12-22_TR.md` (kapsam ve önceden bilinen sonuçlar)
- `docs/KALAN_ISLER_KARARLARI_2026-12-21_TR.md` (onaylar ve son üç kodlama turu)
- `docs/AUTOTUNE.md`, `CHANGELOG.md`
- Referans temel: `58733eb72812d6b78d0cfde867fc04dc4d2f3f84`.

| Madde | Öncelik | Kullanıcı kararı | Kod commit'i | Gerçek durum |
|---|---|---|---|---|
| CAL-K01 | P2 | 1 — yalnız FAST_SCAN bayrağı | `9195f85a98e3185b2dfe0706ce5a040e25e257f8` | Kodlandı; kabul açık |
| CAL-K02 | P2 | 1 — yaz | `d7342111265644be27ff42095f0a5438559498fb` | Kodlandı; kabul açık |
| CAL-K07 + CAL-S04 | P2 | Yaz; ChatGPT test devri | `7b16599f04f1a8b0d186e66ac1b2fa40bdabf391` | Kodlandı; kabul açık |
| CAL-K10 | P2 | 1 — yaz | `332ca12726284cf992abe46233fa29d8d9de4533` | Kodlandı; kabul açık |
| SC-PREVIEW | P2 | 1 — yaz | `d49e45ba3dceb63c6ec55fff09a08b3292bc04b4` | Kodlandı; kabul açık |
| PERF-02 | P2 | 1 — ölçüm altyapısı | `9b51ce6b9d7c8704750f31977d5eb3d9a1cc58de` | Ölçüm altyapısı kodlandı; ölçüm ve lazy-load kararı açık |
| CAL-K09 | P2 | 1 — yaz | `2c1f7af265c100d31931443f6c6fda5ac8eb85db` | Kodlandı; kabul açık |
| CAL-S05 | P2 | 1 — yaz | `9345148c3aa91499d67dcc2c462741620ad081b3` | Kodlandı; kabul açık |
| CAL-A03 | P2 | Yaz; tüm testler Claude | bu belgeyi CAL-A03 koduyla ekleyen commit | Kodlandı; kabul açık |

Kodlayan modelin yaptığı doğrulamalar: uzak dosyaların blob SHA eşliği, lokal statik diff ve çağrı zinciri kontrolü, commit parent/ilerleme kontrolü. **Cargo, CTest, simülasyon veya gerçek donanım testleri çalıştırılmadı.** Önceki raporların PASS sonuçları bu SHA'ya taşınamaz. Bu devir CAL-A03 koduyla aynı commit'tedir. İlk iş iki uzak dalı doğrula; test edilen gerçek HEAD'i ve her maddenin kod ucunu ayrı kaydet.

## 2. Başlangıç

```bash
git status -sb
git remote -v
git fetch origin
git rev-parse origin/experimental origin/main
git log --oneline 58733eb..origin/experimental
git diff --stat 58733eb..origin/experimental
git diff --check 58733eb..origin/experimental
git merge-base --is-ancestor 7b16599f04f1a8b0d186e66ac1b2fa40bdabf391 origin/experimental
```

Yerel değişiklikleri koru; gerekiyorsa ayrı bir temiz worktree aç. Kullanıcıya test ortamını (distro, Rust, Qt, gerçek cihaz/VM) bildir. Testleri root olarak çalıştırma. Canlı voltaj, fan, firmware, undervolt, güç profili, disk yazma stres testi veya diğer cihaz ayarları için ayrı açık kullanıcı onayı al; sanal test ve gerçek donanım kabulünü ayır.

## 3. Hedefli regresyon komutları

Her komutu ayrı sonuçla raporla. Bir test kalınca sonraki testleri sırf o nedenle atlama; başarısız sonucu sakla. Derleme hatası blokluyorsa nedeni ve koşturulamayanları yaz.

```bash
cargo test --locked -p centurion-helpers --bin centurion-calibrate fast_scan -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate fast_probe_keeps_unmeasured_objectives_missing -- --nocapture
cargo test --locked -p centurion-helpers --lib bench::tests -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate thermal_ -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate confirmation_order_sweep -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate
cargo test --locked -p centurion-helpers --lib
```

Not: bench testlerinde geçerli olmayan kuyruk ölçümünün None dönmesi artık tasarım gereği mümkündür. Smoke testlerde bu nedenle yalnız elde edilen tail'in geçerliliği denetleniyor. Bu değişiklik metrik kapsamının düşmediğini **kanıtlamaz**; aşağıdaki eş-bütçe karşılaştırmasını yapmadan PASS deme.

## 4. CAL-K01 — Opt-in hızlı tarama

Kaynak: `crates/centurion-helpers/src/bin/centurion-calibrate.rs`: `fast_scan_ok`, `full_design_probe`, `Design::exec`, `phase_analysis`, `with_coverage`, `design_phase`, `Clock::fits`, `rows_on`.

| ID | Test | Kabul |
|---|---|---|
| K01-1 | Bayrak kapalı / sensör yok / Load, IO ve DEV | Her aday tam. Önceki davranış ve yazma yolları eşdeğer. |
| K01-2 | Idle + güç sensörü + FAST_SCAN | İlk keşif kısmi olabilir; acquisition belirsizlik adayları her sırada tam. Sıcak/soğuk sırası değişse de kimlik korunur. Kısmi keşif adaylarının periyodik tam ölçüm oranı kaybolmaz. |
| K01-3 | Başlangıç referansı, dönemsel ve son referans, OOM izolasyonu, doz ve doğrulama | Hepsi tam. Kısmi ölçümün ölçülmeyen hedefleri NaN kalır, sıfıra ya da doğrulanmış sonuca dönüşmez. |
| K01-4 | Bütçe sınırı, düşük bütçe, ret/refused, OOM, AC değişimi, iptal, rollback | Tam aday maliyeti hesaba katılır. Yeni ölçüm kapanış referansını engellemez; overrun ve restore sonuçları açık raporlanır. |
| K01-5 | Eşit süre bütçeli eski bayrak / yeni bayrak / varsayılan full | Geliştirme makineleri 7/19/43 ve sabit geliştirme tohumları 201–206; ayrı olarak regret, yanlış eleme, interval coverage, full/partial sayısı, gerçek süre ve enerji ölç. Eşit kalite ve güvenlik kanıtlanmadan bayrağı varsayılan yapma. |

İlk devir raporundaki 0,079 / 0,125 / 0,090 regret değerleri önceki geçici simülasyona aittir. Yeni koda ait sonuç değildir. `calsim` mevcut test harnesi full-only çalışıyorsa geçici, ayrı simülatörde gerçek yeni seçim politikasını yansıt; eski baseline dosyasını değiştirme. Doğrulama adayı asla kısmi olmamalı, hiçbir yeni sert eleme kuralı eklenmedi.

## 5. CAL-K02 — Kuyruk geçerliliği ve etkin örnek sayısı

Kaynak: `bench.rs`: `effective_samples`, `TailPool`, `tail`, `tail_mean`, `windowed_samples`, `frame_us`, `game_loop`, `cache_loop`, `contended`, `burst_job_tail_ms`, IO/fault çağrıları; `centurion-calibrate.rs::cpu_suite/rows_on`.

| ID | Test | Kabul |
|---|---|---|
| K02-1 | 0/1/4/5/19/20 örnek, sabit seri, negatif/NaN/Inf, güçlü bitişik blok bağımlılığı, sabit seed yeterli gürültülü örnek | Ham 20 ve tahmini etkin 10 sınırları korunur; geçersiz/güçlü bağımlı örnek reddedilir. Kabul edilende eski worst-1%-mean, en az 5 algoritması aynı değer. |
| K02-2 | Birden çok alt pencere, boş / tek zayıf pencere, karışık zaman dizileri | Alt pencere 5 ham/2 etkin alt sınırı; önce zaman sırasına göre etkin sayı, sonra sıralama. Bir pencere yetersizken büyük başka pencere onu örtmez. |
| K02-3 | Aynı anda çalışan launcher'lar, yoğun CPU, paralel iş | Eşzamanlı etkin örnekler toplanmaz; en yüksek tek pencere etkin sayısı. Yeterli değilse tail yok. Diğer CPU ölçümleri korunur. |
| K02-4 | Adaptif Wake flag açık/kapalı; 4/6 pencere, 600 ham sınırı, pencere başına 100 ham/10 etkin, değişken tempo | Eksik/bağımlı seride erken başarı yok. 6 pencere tavanı değişmedi. Sabit/çok bağımlı veri geçersiz; uygun ve aynı koşullarda eski istatistik eşliği. |
| K02-5 | CPU/frame/game/cache/memory/IO çalışmaları, yeterli ve yetersiz tail | Eksik tail `Sample` içine eklenmez; geçerli median, throughput, jitter, watts gibi bağımsız mevcut metrikler korunur. Eksik objective NaN, sıfır değil; 80% metric vocabulary gate'in etkisini raporla. |
| K02-6 | Önceki/yeni sürüm, eş süre, farklı CPU/disk, AC/pil, hızlı/yavaş örnek üretimi | Tail kabul oranı, etkin sayı dağılımı, hedef coverage, karar regret'i, CPU maliyeti ve süreyi raporla. Metrik kapsamının gereksiz çöküşü veya kalite düşüşü FAIL/inceleme. |

Sınırlar: bu etkin sayı kısa gecikmeli (maks. 64) pozitif otokorelasyona dayalı sezgidir, bağımsızlık/p99 CI garantisi değildir. 20/10, 5/2 ve 100/10 sınırları kodlayan modelin seçtiği ön kabul değerleridir; fiziksel ölçümle doğrulanmadı. Yeterli örnekte istatistik formülü aynı; geçmiş satırlarda ham seri yok, yeniden doğrulanamaz; benchmark sürümü değişmedi. Önceki kayıtların etkisini ayrı ölç, kullanıcı onayı olmadan tarihçeyi silme veya benchmark version/threshold değiştirme. Adaptif bayrağın eski erken durma yerinden mevcut 6 pencere sınırına daha sık gitmesi ve otokorelasyon CPU maliyeti mümkün; ölçmeden hız kazancı iddia etme.

## 6. CAL-K07 / CAL-S04 — Termal sıra ve istatistiksel kabul

Kaynak: `thermal_block`, `design_phase`, `thermal_order_summary`, `session_quality`, `quality_line`, mevcut `rows_on`, `Runner::conditions`, `cool_gate`, `paired_stats`.

| ID | Test | Kabul |
|---|---|---|
| K07-1 | HEAT_BLOCK_AB kapalı; sıcak/soğuk/boş/tekli adaylar | Varsayılan cool-first. Aynı aday kümesi, seed, referans sıklığı, termal/power kapıları. |
| K07-2 | Bayrak açık; initial 6'lı ve sonraki acquisition bloğu | Aynı alternasyon durumu; karışık blokta cool-first/hot-first; tek durumlu blok sıra tüketmez. Sıra değişikliği aday kimliğini veya K01 tam ölçüm işaretini bozmaz. |
| K07-3 | Refused, OOM isolation, düşük zaman bütçesi, eksik referans, kesilmiş trailing blok, AC/pil | Yeni yazma, ısı veya restore yolu yok. Mevcut cooldown ve restore davranışı korunur. Sıralama planı ölçülmüş olarak yanlış sunulmaz. Fazın bütçe/overrun/restore kaydını karşılaştır. |
| K07-4 | Bracketed mixed segmentte sıcak/soğuk sıra, timestamp ve başlangıç sıcaklığı | Hot-first/cool-first ve ortalama sıra farkı doğru. End time farkı monotonic mevcut değerlerle, start temp farkı yalnız tüm ölçümler mevcutken. Eksik ve geri sıçrayan zaman için null, trailing segment sayılmaz. İleri wall-clock sıçraması mevcut kayıtla kesin saptanamaz; bu alan nedensel kanıt değildir. |
| S04-1 | `thermal_order_bias_acceptance` sabit seed ve karşıt blok çifti | 64 seed, 8 çift, true effect 0,02, drift -0,003/0/+0,003, noise 0,0005. Alternating max abs bias ≤ 0,0005 (floating tolerans 1e-12); sabit sıra drift'te alt sınır 2×abs(drift)-0,0005. 95% paired CI minimum coverage 0,85. Önceden belirlenen koşulu değiştirme. |
| S04-2 | Simülasyonda eş iş yükü, gerçekçi unequal run time, non-linear drift, dengesiz blok, farklı sıcaklık, OOM/eksik veri, farklı oturum offset'i | Sabit seed ve eş bütçede alternating vs cool-first karar hatası ve bias; t/pos/tc/budget gözlemlerinin ayrı etkisi ve LOSO coverage. Sonuç/CI ve örnek sayısını birlikte yaz; belirsizi PASS sayma. |

Mevcut unit test `thermal_order_bias_acceptance` yalnız eş büyüklükte, eksiksiz bloklar ve doğrusal sıra drift'i için prespecified sentetik kabul sağlar; gerçek donanımda farklı probe süreleri ve eksikler bias'ı sıfırlama garantisi vermez. Yeni `thermal_order` alanları mevcut Run kayıtlarından hesaplanan betimleyici farklardır; nedensel termal etki değildir. Model, karar eşikleri, referans, termal ve bütçe mekanizması değiştirilmedi.

## 7. Uzun/ortak test ve bilinen FAIL

```bash
cargo test --locked --workspace
cmake -S gui -B build -DCENTURION_BUILD_TESTS=ON
cmake --build build --parallel 2
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
for t in gui/tests/*_test.py tests/test_*.py; do python3 "$t" || echo "FAIL $t"; done
```

CI sonuçları da kaydedilebilir; aynı SHA'nın gerçek `rust`, `gui`, `deny` durumlarını doğrula.

AT-A3 bu üç turun kapsamı değildir ve önceki gerçek FAIL korunuyor: `seen_independent_holdout` (71: 0,886; hedef ≥0,90), `seen_test_rates` (7: 4/42 yanlış alarm; sınır 0,05) ve `sim_regression` önceki raporda FAIL. Yeni SHA'da ayrı kontrol gerekirse:

```bash
for t in seen_independent_holdout seen_test_rates sim_regression optimism_sim_regression loso_against_loo; do
  cargo test --locked --release -p centurion-helpers --bin centurion-calibrate "calsim::$t" -- --ignored --exact --nocapture || echo "FAIL $t"
done
```

Bu testlerin FAIL olması önceki kanıtı gizleme nedeni değildir. Holdout 71/113/181 ayar seçimi için kullanılmaz; 7/19/43 geliştirme makineleridir. `SEEN_ALPHA`, tohum, tolerans, geçme şartı veya baseline değiştirerek sahte PASS oluşturma. `CENTURION_SIM_BASELINE=write` kullanma.

## 8. Teslim şablonu

Her madde için: test edilen tam SHA, kullanıcı kararı, komut, ortam, gerçek sonuç, ölçüm/karşılaştırma sayısı, sapma ve CI, güvenlik/rollback gözlemi, fiziksel cihaz önkoşulu, kalan risk, PASS/FAIL/NOT RUN/BLOCKED. Kod ve test kabulü ayrı durum. Hem başarılı hem başarısız sonuçlar görünür olsun. Kullanıcı onayı olmadan sonraki geliştirmeyi başlatma.

## 9. CAL-K10 — aday yarışı (NOT RUN)

Kod SHA'sını `git log -1 --format=%H --grep='Add opt-in sequential preset race'` ve dal uçlarıyla doğrula. Aşağıdaki testler yazıldı ancak çalıştırılmadı:

```bash
cargo test --locked -p centurion-helpers --bin centurion-calibrate race_ -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate sequential_verify -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate
cargo test --locked -p centurion-helpers --lib
```

- Statik/derleme: yeni seçenekleri ve mevcut managed Verify snapshot sınırlarını doğrula; yarış CLI'sı sadece 2–4 farklı root preset, aynı değişen anahtarlar, tek hedef, 3–12 tur kabul etmeli. Belirsiz, kopya, yasak ve IO/device değerleri, bilinmeyen hedef, eşzamanlı başka mod reddedilmeli.
- Deterministik: ABBA/BAAB eşleşmesi, dönen/ters aday sırası, 3 turdan önce karar olmaması, sabit aile alpha, eş-tur rakip farkı, eşit/yetersiz/geçersiz farklar, negatif referans, tüm adayların elenmesi, tek adayın pozitiflik şartı. Çoklu karşılaştırmanın null simülasyonunu (2000 sabit seed denemesi; aile yanlış karar ≤0,05) oynatma; bağımlı örnekler, yumuşak fark, sıra etkisi ve gürültü için ayrı simülasyon.
- Eşit risk ve aynı presetlerle sabit tam turlar vs yarış: aynı toplam tavan, ortak gerçek hedef, yanlış eleme, regret, sonuçsuzluk oranı, seçilen aday, tam run sayısı ve süre. İlk turdan türeyen ortak ölçek ve carryover nedeniyle nominal CI'ı kanıt sayma. Tüm adayların aynı anahtarlarını ve ölçüm sözlüğünü koru. Sonuçları ham sayılarla raporla, kazanım iddiasını test olmadan yapma.
- Önce mock/sahte sysfs: reddedilen yazım, STOP, OOM/şüpheli örnek, drop, eksik metrik/hedef, değişen AC/pil/bağlam, değişen baseline, güç geçişi, geri yükleme hatası; hiçbirinde öneri yok. Kalibrasyon hold, journal ve fan restorasyonunu, önceki Verify kayıtlarının ve öğrenme satırlarının değişmediğini ve yarıştan Apply makbuzu çıkmadığını kontrol et. Normal tam/Sequential/managed Verify regresyonları ayrı. Canlı cihazda çalıştırmadan önce açık izin ve güvenli geri dönüş sağla; eski makbuzlar yarış tarafından iptal edilmez.
- Gerçek donanımda sadece izin verilen idle presetleri ve olağan Verify güvenlik sınırlarıyla ölç. CAL-K10 kabulü için gerçek rollback, güç/termal istikrar, süre/örnek karşılaştırması ve karar kalitesi gerekli; henüz NOT RUN.

## 10. SC-PREVIEW — NVIDIA PowerD önizlemesi (NOT RUN)

Kod commit'ini `git log -1 --format=%H --grep='Explain NVIDIA powerd in scene previews'` ile doğrula. Qt6 GUI build ve CTest `scenepolicy` (ör. `ctest --test-dir build -R '^scenepolicy$' --output-on-failure`) ve mevcut scene testlerini çalıştır.

- Sentetik proc fixture: tam `nvidia-powerd` eşleşmesi, olmayan süreç, benzer önek, farklı NVIDIA süreci, PID olmayan dizin, kaybolan süreç. SMT off/on, park CCD indeksleri ve legacy roller, none, boş/geçersiz tip/değer, IRQ/CPU affinity gibi ilgisiz alanlar.
- GUI: düz sahne, parent/layer ve yerel override, Reset/Unchanged, eksik preset, fresh onaylı kopyada canonical/filtrelenmiş değerler ve onay bekleyen yerel istek; Execution plan içindeki Optimizations notu ile Current dependencies satırı aynı koşullu bilgiyi göstermeli. PowerD görünürken, görünmezken/hidepid ve henüz park edilmiş CPU senaryosunda cihazın kesin offline olacağını veya daemon'ın kesin kapalı olduğunu iddia etmemeli. EN/TR metinleri, 1000×620 pencere ve dar boyutlarda okunurluk.
- Salt okunurluk kabulü: preview öncesi/sonrası CPU online seti, SMT, PowerD PID, root preset ve tuning state hash'leri değişmemeli; servis/privileged helper/Apply/preset_save çağrısı olmamalı. Önce mock/izole ortam, canlı test ancak kullanıcı izniyle; bu madde mevcut PowerD stop/resume uygulamasını değiştirmez.

## 11. PERF-02 — Health Center ölçüm altyapısı (NOT RUN)

Kod commit'i: `git log -1 --format=%H --grep='Instrument Health Center startup and visibility'`. Gerçek Qt derleme ve ayrı fixture testleri:

```bash
build_dir=build  # replace with the configured GUI build directory
cmake --build "$build_dir" --target centurion-healthperf-test
ctest --test-dir "$build_dir" -R '^healthperf-(enabled|disabled|no-log)$' --output-on-failure
ctest --test-dir "$build_dir" -R 'health|overviewrefresh|optimizelazy|hometab|scenepolicy' --output-on-failure
```

Önce fixture: kapalı/0 veya log yokken yeni satır/observer/dosya olmaz; açıkken explicit finish ve RAII her biri tek kayıt, bozuk clock farkı -1, Show→Paint yalnız ilk, Hide→Paint yok, Show→Hide→Show yeni visit. Gerçek Qt Health akışında açılışta gizliyken Show gözlenmez; gösterilen sayfada event marker ve parent paint gelirse süre oluşur; sonradan gizleme/tekrar gösterim ayrı visit. Tray'de sampler, kernel notifier/fallback, health level, fan/cooling bağlantıları, back/forward, DBus, backup/restore, Overview refresh ve quit mevcut davranışla aynı kalmalı.

### Canlı ölçüm (kullanıcı izni ve güvenli donanım koşulları şart)

Aynı binary/SHA, Classic ve Experimental ayrı, aynı power profile, AC/pil ayrı, ayarlar/locale/ekran ölçeği eşit; önceden çalışan Centurion örneğini kullanıcı normal tray Quit ile kapatsın. Startup scene'i tetiklememek için `--theme-restart`. Test sırasında ayar değiştirip Apply, stress, fan veya başka hardware işlemi başlatma. Gerekiyorsa bağımsız mevcut test profilinde Home / Health startup seçimi ayarla, test bitince eski ayara dön.

**Tüm sekmeleri gezen `tools/perf-measure.sh` varsayılan akışını, CENTURION_PERF_TABS, CENTURION_PGO_TRAIN veya SCREENSHOT kullanma:** NVIDIA sekmesi mevcut davranış gereği dGPU'yu uyandırabilir. Probe herhangi bir page'i kendi açmaz. Örnek (Health başlangıç sayfası tercihi önceden ve kullanıcı izniyle ayarlanır):

```bash
umask 077
log=$(mktemp /tmp/centurion-health-perf.XXXXXX)
env -u CENTURION_PERF_TABS -u CENTURION_PGO_TRAIN -u CENTURION_SCREENSHOT -u CENTURION_TAB -u CENTURION_PERF_MEM -u CENTURION_PERF_WIDGETS \
  CENTURION_PERF_HEALTH=1 CENTURION_PERF_LOG="$log" \
  /path/to/centurion --theme-restart --window
```

Tray için `--window` kullanma. Probe dosyası yalnız kullanıcıya ait ve benzersiz olmalı; var olan logları silme. Aynı komutu ayrı logla Health flag kapalı olarak eşleştir; global `CENTURION_PERF_LOG` kullanılmaya devam edebilir. `CENTURION_PERF_MEM=1` ilk 30 s global timeline'ı ayrı kontrollü koşuda etkinleştirir; ek overhead oluşturduğu için normal başlangıç karşılaştırmasından ayrı raporla. PSS mevcut global `first_idle/quit` mark'larında; yeni span başına PSS okumaz. Mevcut `exec` satırları helper program adlarını kaydeder, başka rapor içerikleri veya kişisel değerleri bu ölçüme ekleme.

- Her mod ve senaryoda en az 10 bağımsız süreç (mümkünse 20) ve flag açık/kapalı sırasını dengele. Soğuk/sıcak dosya cache koşullarını ayrı kaydet. Home başlangıç, tray-only, Health startup, Home→Health ilk geçiş→Home→Health tekrar; görünür katalog ve diagnostik sayfaları yalnız kullanıcı belirlediyse manuel aç. Startup log'u 30–60 s gözle ve normal Quit. Aynı ekran ve yükte first_idle, mainwindow_ctor_body, health_ctor, health_attach payı, process RSS/PSS ve thread/process CPU'yu medyan/IQR/min-max ile raporla. `health_ctor + health_attach` ana pencere gövdesinde ayrı ölçüm aralıklarıdır; sampler/ui/monitor span'ları health_ctor içinde, katalog ve gezinme span'ları başka span'ların içinde olabilir.
- Başlangıçta ve gözlem sırasında dGPU'nun bilinen PCI adresinin yalnız `/sys/bus/pci/devices/<BDF>/power/runtime_status` dosyasını pasif oku; durum unavailable ise bilinmiyor. `nvidia-smi`, NVML ve otomatik sekme gezme yok. dGPU suspended→active gözlenirse hemen nedeni/lansman zamanını kaydet, test yönünü yeniden değerlendir; gerçek cihaz kanıtı olmadan no-wake PASS verme. D-Bus/tray, görünürlük ve alarm davranışını fixture ve cihazda doğrula.
- TSV sözleşmesi (`-1` bilinmiyor; zamanlar ns, RSS KiB):
  - `health_span  phase  visit  start_realtime  end_realtime  start_monotonic  elapsed_monotonic  thread_cpu_delta  process_cpu_delta  rss_before  rss_after`
  - `health_event  event  visit  realtime  monotonic`
  - Alan ayırıcı TAB, visit=0 eşzamanlı span, >=1 görünürlük olayları. Show→first_parent_paint parent event dispatch aralığıdır, compositor veya tamamlanmış alt widget çizimi değil. Paint yoksa süre yok. Synchronous dispatch span helper'ın uçtan uca süresi değildir; worker ayrı scope'ta, child CPU ölçülmez. Yeni ölçümün process CPU/RSS'si diğer işlerle örtüşebilir; probe overhead ve background noise raporlanmalı.
- Örnek sayıları, gerçek SHA, süre/bellek/CPU ve visibility/alert/no-wake kanıtlarıyla PASS/FAIL/NOT RUN/BLOCKED raporla. Ondan sonra da Health olay toplama/alarmları, sampler ve D-Bus'ı gizliyken koruyacak, salt UI kurulumunu geciktirebilecek tasarımı ve tahmini faydayı öner. Ölçüm yeterli değilse lazy-load kodlama. Yeni refactor için ayrı onay gerekli.

Kalan kod adayları arasında CAL-A04 profili, CAL-M06, CAL-K11 ve P3 işleri var; PERF-02 ölçüm/kabulü açık. Bu devir yeni kod veya push izni değildir.


## 12. CAL-K09 — bütçeli dependency kontrolü (NOT RUN)

Kod SHA: `git log -1 --format=%H --grep='Add bounded calibration dependency checks'`. Varsayılan kapalı, `CENTURION_DEPENDENCY_CHECK=1` yalnız idle sequential design. Yeni testler:

```bash
cargo test --locked -p centurion-helpers --bin centurion-calibrate dependency_ -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate
cargo test --locked -p centurion-helpers --lib
```

- Saf fixture: bilinen singleton etkisi ve iki metrik; tekrarlanan, tersine dönen, kaybolan, eksik/NaN/sıfır değeri (eps kurallarına göre), zayıf ve fast probe, yüksek prior scatter, battery/RAPL metrik ayrımı, sahte context ve çok ayarlı cfg, uygunsuz/refused/unsafe değer, aynı anahtarın tekrar seçilmemesi. Referans kayması hem aynı bracket içinde hem iki bracket arasında; eksik veya yarıda kesilmiş referans/target sonucu incomplete/missing, drift halinde dependency kontrolü durmalı. Eşikler yorumsal, CI değildir.
- Scheduler fixture: flag kapalı/idle dışı eski davranış; cap ve deadline çok dar, reserve korunuyor, coverage yok, aday yok, her ikinci batch, en çok 3 farklı anahtar, settled ve progressive dalı. FAST_SCAN açık/kapalı, HEAT_BLOCK_AB açık/kapalı; kontrol ve referans full. Karar adaylarını değiştirme; kendi hedefini üretme veya ek slot/ref ekleme. Test için gerçek scheduler akışı/mocked Runner veya çağrı izi gerekli; mevcut calsim doğrudan yeni politikayı çalıştırmıyorsa sırf eski calsim PASS'ını K09 kabul etme.
- Aynı sabit seed'ler, aynı başlangıç geçmişi ve eş bütçeli flag-off/on: known synthetic effects, null, değişen referans, drift, bağımlı gürültü, farklı sıcaklık başlangıçları; yanlış reproduced/changed oranı, metrik kapsamı, reference_shift duyarlılığı/yanlış alarm, model regret, run slotları, sysfs yazım/restore sayısı, geçen süre ve deadline overruns. Ölçüm esnasında güç bekleme, STOP, refused, unsafe/brake ve kapanış referansının düşmesi; incomplete tanısı ve mevcut strict/rollback korunmalı. Yeni log sınıflaması Apply/Verify makbuzu veya model filtresi üretmemeli.
- Önce mock/izole; fiziksel cihazda yalnız açık kullanıcı izniyle, mevcut güvenlik ve geri yükleme koşullarıyla. Donanım kanıtı yoksa NOT RUN. Kalibrasyon seed/holdout/baseline, AT-A3 tolerans ve başarısızlık kaydı değiştirilmez. Kabulden önce yeni varsayılan veya çok ayarlı etkileşim çıkarımı yok.


## 13. CAL-S05 — protokol uyumluluğu ve bayrak geri dönüşü (NOT RUN)

Kod SHA: `git log -1 --format=%H --grep='Isolate calibration feature protocols'`. Testler yazıldı, çalıştırılmadı.

```bash
cargo test --locked -p centurion-helpers --lib feature_protocol_ -- --nocapture
cargo test --locked -p centurion-helpers --lib calib::tests
cargo test --locked -p centurion-helpers --bin centurion-calibrate
cargo test --locked -p centurion-helpers --lib
```

- Fixture: standard → adaptive → standard; IO global/scoped/global; idle cold-cache request 22/23 (yalnız mock), load/dev etkilenmemeli. Aynı phase/sess/context/source ama farklı bv; eski satırların aktif modele, power seçimine, ctx coding, coverage veya drift/hint hesaplarına girmemesi; legacy pre-current yalnız standard, bilinmeyen 255/bozuk bv dışarıda. JSON save/load ve normal retention, unsafe listesi, imza yedeği, field source, eski OAT ve yeni tagged OAT fallback. Önceki `bv` etiketi yok ama surviving rows tek protokol ise inference; çelişki/orphan ise karşılaştırma yok. Farklı protokolde Verify model tahmini yok, actual ABBA ve authorization aynı.
- GUI env ile root env farklı: read-only `--show --json` içindeki model protokolü newest valid recorded design olmalı; plan producer flag'ini yansıtmalı. Bayrak kapalı + yeni standard measurement ardından uyumlu eski satırlar yeniden kullanılmalı. Aynı protokol altında feature_flags/fast_runs, incompatible rows, baseline bv ve verify alanlarını JSON'da ve eski GUI okuyucusunda kontrol et. Kayıtlar retention dışında silinmemeli. Fit cache hash, kept screening/hyper scale, mixed state reload ve GP shared flag on/off ayrı izlenmeli.
- A/B/A kabul: her bayrak için ayrı izole signature/cache kopyaları, aynı seed, bağlam, source, benchmark sözlüğü, bütçe, hedef ve test makineleri. Diğer bayraklar sabit/kapalı, flags manifestini sakla. Testler before-on/after-off ile eski güvenlik ve restore kanıtını da içermeli. Mevcut `calsim` baseline dosyasını, AT-A3 holdout, seed, risk/marj ve toleransları değiştirme. Bilinen AT-A3 FAIL ayrı görünür kalmalı. Sentetik baseline'daki mevcut ±0,03 toleransı yalnız zaten kapsanan kalite metriklerinde kullan, yeni metriklere geçme garantisi olarak taşımama.
- Bayrak başına önceden belirlenmiş kabul: GP_SHARED_KERNEL aynı girdilerde exact/prediction equality (fark varsa FAIL); GP_COARSE/FIT_CORESET/FIT_ROW_CAP mevcut holdout eşikleri, regret/coverage/false_seen düşüşü ve süre/bellek; FAST_SCAN K01'in sabit kapsam ve eş-bütçe koşulları; ADAPTIVE_PROBES K02 tail sufficiency ve en fazla 6 pencere; HEAT_BLOCK_AB K07/S04 sabit bias/coverage; DEPENDENCY_CHECK K09 cap/reference/restore; PREFLIGHT/STRICT eski safety gates ve skip/failure açıklığı; ADAPTIVE_BUDGET aynı toplam tavan; RETUNE_ALWAYS aynı veri/kalite ile search sayısı/süre; PAR_MIN_ITEMS aynı sonuç sırası ve değerler. IO_SCOPED_CACHE yalnız mock/izinli test diski, günlük IO write ledger ve global cache etkisi; COLD_CACHE gerçek sistem çapında sync/drop/compact yapabildiği için canlı test ayrı açık izin gerektirir. Accept yalnız yeni regresyon yoksa ve önceden tanımlı bayrak kriterleri gerçekleşirse. Ölçülmeyen flag NOT RUN/ BLOCKED; eski calsim'in politika schedulerlarını çalıştırmadığı yerde ayrı mocked trace gerekir.
- Gerçek cihaz testi açık izinle, tek bayrak, standart→deneysel→standart, aynı kısıtlar ve ayrı güvenli imza/yedek. Normal flag kapalı varsayılanını değiştirme. Yeni tag'i eski binary'ye downgrade ile güvenli kabul etme; daha önce etiketsiz OAT/cold cache verisini geriye dönük kesin uyumlu diye raporlama (legacy standard fallback ayrı). Her bayrağın süre, bellek, yazım/restore sayısı, karar ve ölçüm coverage/regret farklarını ham sayılarla raporla.


## 14. CAL-A03 — yerel duyarlılıkla acquisition elemesi (NOT RUN)

Kod SHA: `git log -1 --format=%H --grep='Screen redundant local calibration candidates'`.

```bash
cargo test --locked -p centurion-helpers --lib local_sensitivity_ -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate local_sensitivity_ -- --nocapture
cargo test --locked -p centurion-helpers --bin centurion-calibrate
cargo test --locked -p centurion-helpers --lib
```

- Flag `CENTURION_LOCAL_SENSITIVITY=1` yalnız idle/load sequential acquisition içindir. Flag kapalıyken aynı seed ile optima, target/pool, RNG durumu, sıra ve seçim eskiyle aynı olmalı; yeni compile/test hatası varsa bildir. Pure fixture: küçük/pozitif/negatif/NaN/sıfır/büyük posterior, düşük bilgi, unmeasured numeric/categorical level; eksik objective veya LOSO <0,8 => eleme yok. Exact same heat/context, bir gerçek key/value farkı. Her objective tek başına değerlendirilmeli, zıt etkiler iptal olmamalı. Bilgi >=0,5, corrected |mean|+3*sd < mevcut MARGIN; eşikleri bu testte ayarlama.
- Pool ve scheduler: mevcut optimum, bütün üretilmiş decision/pair corners ve companion adayları korunmalı; herhangi bir goal'da protected ise hatta hot variant'ta da korunmalı. Yalnız random optional, önceki seçilmiş komşu, yeterli pozitif aday, en fazla 24 check ve 2 skip; aynı want, coverage rezervi, referans, confirmation ve refinement. Fall back: normal seçim; no new exclusions in signature, unsafe sets, options or model. Flag açık ama yeni/az ölçülmüş context, farklı source/bv/kernel/env, reference_shift, dependency stale ya da power_wait ile eleme yok. FAST_SCAN ve HEAT_BLOCK_AB A/B; gerçek Runner güvenlik ve rollback aynı. `local_sensitivity` checks/screened aday sayısı, donanım tasarrufu olarak raporlanmaz.
- Mevcut calsim tek objective/no LOSO kullanan yolu yeni elemenin pozitif dalını çalıştırmayabilir. En az dört objective, birden çok bağımsız session, bilinen null/sinerji/antagonizma ve dar/geniş aralık içeren sabit geliştirme fixture'ı oluştur; aynı seed ve toplam süre/slot altında flag-off/on/off. En az bir doğrulanmış screening örneği, hedef/coverage korunması, context değişiminde yeniden değerlendirme ve düşük veri fallback kanıtı istenir; hiçbir aday elenmiyorsa pozitif dal kabul edilmez. Önceden belirlenmiş mevcut regresyon toleranslarını geçen regret, coverage, false_seen ve eski güvenlik kabulü olmadan default değiştirme. Geliştirme makineleri 7/19/43; holdout 71/113/181'e göre tuning yapma. Ek hesap süresi, run/restore/write sayısı, risk/coverage ve yanlış skip oranını raporla; süre kazancı ölçülmeden hız iddiası yok.
- Fiziksel cihaz testleri için açık kullanıcı izni. Kalıcı kullanıcı ayarı, voltaj/termal/IO limitleri, mevcut rollback ve recovery değişmemeli. Sonuçlar NOT RUN/FAIL/PASS/BLOCKED ve gerçek SHA ile ayrı ayrı kaydedilsin.

## 15. Önceki devirlerden gerçek açık kabuller

Bu belge 22 Aralık'taki kodlanmış tüm maddelerin test planını birleştirir. Daha önceki kodun yeniden yazılması veya eski PASS'in yeni SHA'ya taşınması istenmiyor. `docs/KALAN_ISLER_DEVIR_RAPORU_2026-12-22_TR.md` bölüm 2, 3, 7 ve `docs/KALAN_ISLER_KARARLARI_2026-12-21_TR.md` doğrulanmış başlangıç durumudur. Ayrıca:

- AT-A3: mevcut FAIL korunacak (71 holdout detection 0,886; 7 false alarm 4/42; realistic false_seen 0,095). Bölüm 7'deki beş uzun testi ayrı ayrı çalıştır; eşik, baseline, seed, tolerans, SEEN_ALPHA veya kabul ölçütünü değiştirme. Karar değişikliği için kullanıcıya sor.
- A15-15/19/20: N1–N6, F1–F7, R1–R6 özgün devir senaryoları; kayıp metinleri uydurma, kaynak bulunmadığında BLOCKED. A15-13/14 için gerçek taint, EPERM, btrfs/F2FS ve Legion Health Reader. A15-18/16/21 eski yazılım PASS'i yalnız kaynak SHA'sına ait.
- CAL-S01, CAL-A06, CAL-A08, PERF-01, PERF-03 yazılım kabulü eski SHA'da; gerçek fan/sahne güç geri yükleme, rollback failure, gerçek imzalı rapor, perf startup ve Gentoo emerge ayrı test. Kaynak `docs/PERF_REFACTOR_DEVIR_2026-12-21_TR.md` ve karar dosyası. Donanım izni yoksa NOT RUN/BLOCKED.
- 48H-01–11, AT-C4, AT-E1, SEC-01, FW-01, SC-GAME, 30C/D, UI-REFRESH, AT-C2, LLT-04, RY-05, AT-A1/A2, AT-OPTIMISM, AT-C3/C6: özgün handoff ve kalan işler bölüm 7. Kaynaklar `docs/REVIEW_48H_FIX_HANDOFF_2026-12-20_TR.md`, `docs/EXPERIMENTAL_HANDOFF_2026-12-20_TR.md`, `docs/EXPERIMENTAL_HANDOFF_2026-12-20_TUR2_TR.md`, `docs/DEVIR_RAPORU_2026-12-20_TUR3_TR.md`, `docs/SCENES_TEST_HANDOFF_TR.md`. GPU no-wake, model/nesil, AC/pil, suspend, HDR, scene ownership, recovery gerçek koşullara bağlı.
- NEW-01/FW-ZERO: bağımsız doğrulanmış recovery değeri yoksa firmware recovery yazımı kapalı kalmalı. NEW-02, AT-C5 ve örtüşen CAL-A07 atlandı; yeni onay olmadan kodlama. Açık CAL-A04, CAL-M06, CAL-K11 ve P3 maddeleri bu devirde geliştirilmez.

### Eşzamanlı 22 Aralık güncellemeleri

CAL-S05 sonrasında iki uzak dal da `a0ae2dea2984d7890719ab64a1fd8e89d302baa9` ucuna ilerlemişti (9 yeni commit). Bunlar korunarak CAL-A03 o uca dayandırıldı. `docs/RYZEN_CURVE_DENETIM_DEVIR_2026-12-22_TR.md` içindeki RC-01…24 bulguları ve simüle SMU sonuçlarını oku; gerçek donanım kabulleri açık. Snapshot/streaming writer'da protokol alanının korunmasını, CAL-K09'un `None::<usize>` tip düzeltmesini ve sahne/Curve sıra değişikliklerini yeni HEAD'de hedefli regresyonla yeniden denetle. Bu araya giren commit'lerin önceki test sonuçları yalnız kendi SHA'larında geçerlidir; CAL-A03 için yeniden test çalıştırılmadı.

## 16. Son teslim

Önce ortam, gerçek SHA, temiz worktree, mevcut branch ve test komutlarını kaydet. Hedefli Rust/Qt/Python ve uzun simülasyonların her biri için gerçek sonuç; eski ve yeni FAIL'leri ayır. Derleme engeli varsa bağımsız testleri sürdür. Tam workspace, GUI offscreen ve Python testleri için bölüm 7 + kalan işler bölüm 8 komutlarını uygula; CI sonucunu ayrı raporla. Fiziksel donanıma geçmeden kullanıcıdan açık onay al. Testte tespit edilen hataya minimal çözüm öner, kullanıcı yeni kod onayı verene kadar mevcut kodu değiştirme veya pushlama. Maddeler için kodlandı/test edildi/kabul edildi farklı durumlar; ölçülmemiş kazanım yok. Test raporu ve kalan durum tablosunu güncel SHA ile kullanıcıya teslim et.
