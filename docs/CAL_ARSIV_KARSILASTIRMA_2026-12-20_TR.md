# CAL-* arşiv satırları ve Bölüm 4 paketleri — güncel kodla karşılaştırma (2026-12-20)

Tanımlar: `docs/AUTOTUNE_CALIBRATION_IMPLEMENTATION.md` ("Deferred from original plan"). Karşılaştırma `claude/practical-maxwell-5frx6j` dalındaki kodla, kod okuma ve hedefli aramayla yapıldı; çalıştırma, ölçüm veya donanım denemesi yoktur. Satır numaraları aksi belirtilmedikçe `crates/centurion-helpers/src/bin/centurion-calibrate.rs` içindir.

Durum: **KISMİ** = planın bir parçasına karşılık gelen kod var, tamamı yok; **YOK** = karşılık bulunmadı ("kanıt bulunmadı" = arama sınırlı, yokluk kesin değil). Hiçbir satır kabul edilmiş sayılmaz.

## CAL-*

| ID | Plan maddesi | Durum | Kanıt |
|---|---|---|---|
| CAL-K01 | İki kademeli ölçüm, eksik objective farkındalığı | KISMİ | Hızlı ölçüm (fast probe) ve tam ölçüm kademeleri var; eksik objective NaN kalıp GP gözleminden düşülüyor (`centurion-calibrate.rs:970`, `:1017`, test `fast_probe_keeps_unmeasured_objectives_missing`). Planın iki kademeli bütçe/karar akışının tamamı ayrıca doğrulanmadı. |
| CAL-K02 | Güven aralığıyla erken duruş, tail örnek asgarisi | KISMİ | Oturum, karar ve etkileşim belirsizliği oturunca erken duruyor (`centurion-calibrate.rs:40`); `--verify --sequential` karar verilince duruyor. Tail metrikleri için ayrı asgari örnek kuralı kodda bulunmadı. |
| CAL-K07 | Tam time-block causal model | KISMİ | Yalnız deneysel `CENTURION_HEAT_BLOCK_AB` sıcak/soğuk blok değişimi var (`:1504`, `:1681`); zaman bloklu nedensel model yok. |
| CAL-K09 | Tam metric-effect topology, periyodik tam kontrol probları | KISMİ | Oturumun referans (kontrol) koşuları var ve ölçümler onlara oranlanıyor (`:43`, `--strict`). Metrik-etki topolojisi ve periyodik tam kontrol probu bulunmadı. |
| CAL-K10 | Sequential racing confirmation | KISMİ | ABBA doğrulama ve `--verify --sequential` (karar verilince durma) var (`:16–17`); çok adaylı yarış (racing) doğrulaması bulunmadı. |
| CAL-K11 | Batarya örnekleme scheduler değişiklikleri | YOK (kanıt bulunmadı) | Bataryayı kendi aralığında okuma var (`:27`); planlanan scheduler değişikliğine ait kod bulunmadı. |
| CAL-M04 | Objective'ler arası değişmez kernel paylaşımı | YOK (kanıt bulunmadı) | `model.rs` içinde objective'ler arası paylaşılan kernel matrisi bulunmadı. |
| CAL-M05 | Kalıcı Cholesky factor cache | YOK | Cholesky her fit'te yerinde hesaplanıyor (`model.rs:577–579`); diske/kalıcı önbellek yok. |
| CAL-M06 | Artımlı/periyodik LOSO | KISMİ | LOSO her tam fit'te hesaplanıyor (`model.rs:996`, `fn loso` `:1009`) ve raporlanıyor; artımlı veya periyodik çalıştırma yok. |
| CAL-M07 | Kalıcı thread pool | YOK | Paralel bölümler çağrı başına `std::thread::scope` ile kuruluyor (`centurion-calibrate.rs:643`, `:2228`); kalıcı havuz yok. |
| CAL-M09 | Rank-k Cholesky update | YOK | Yalnız ayrı rank-one nuisance kovaryansı var (`model.rs:913`); faktörün rank-k güncellemesi yok. |
| CAL-M10 | RAM-aware faz zamanlaması | YOK (kanıt bulunmadı) | `MemAvailable` yalnız balast frenlerinde kullanılıyor (`:61`, `:361`, `:383`); faz sırası RAM'e göre planlanmıyor. |
| CAL-A03 | Lokal duyarlılık budaması | KISMİ | Aday seçiminde risk/marj budaması var (`model.rs:1851 prune`, `:1866 prune_optimism`); lokal duyarlılıkla budama değil. |
| CAL-A04 | Tahmin memoization | KISMİ | Model Memo altyapısı var (`model.rs:445`, `memo: Arc<Memo>`); özgün performans kabulü yok (arşiv notuyla aynı). |
| CAL-A06 | Yüksek riskli Confirm-before-Apply + ABBA + rollback | KISMİ | Kalibrasyonda tahmini en iyinin doğrulama ölçümü, GUI'de "Verify saved preset…" (`optimizetab.cpp:661`) ve journal/restore var; yüksek riskli uygulamayı ABBA'ya ve rollback'e bağlayan GUI akışı bulunmadı. |
| CAL-A07 | Saha verisi GUI doğrulaması | KISMİ | `--field` frame-time içe aktarımı var (`:19`); GUI'de saha verisiyle doğrulama akışı bulunmadı. |
| CAL-A08 | Eylem düzeyinde risk UI | KISMİ | Boot uygulamasında riskli ayarlar için uyarı var (`optimizetab.cpp:3291–3295`); eylem başına açık risk göstergesi yok. |
| CAL-S01 | Geniş hata enjeksiyonu | KISMİ | Hasar/kesinti/zaman aşımı birim testleri var (bu oturumda WK-IO ile 11 okuma alt durumu eklendi); sistematik hata enjeksiyonu çatısı yok. |
| CAL-S04 | Doğrulanmış rastgele bloklama | KISMİ | Dengeli rastgele tasarım ve ABBA var; ısı blokları ve hızlı/tam koşu değişimi var (`:1666`, `:4128`). Rastgele bloklamanın istatistiksel doğrulaması bulunmadı. |
| CAL-S05 | Deneysel rollout tek tek, fallback/quality kabulü | KISMİ | Bayraklar tek tek açılıp kapatılabiliyor (belgedeki durum "Partial"); her bayrak için kalite kabulü yok. sim_regression/seen_test_rates bu daldaki 0ad3191 sonrası başarısız (devir raporuna bakın). |

Sayım: KISMİ 14, YOK 6.

## Bölüm 4 paketleri

Bölüm 4'teki paketler (A01…X09) kendi başına özellik değil; `docs/EXPERIMENTAL_HANDOFF_2026-12-20_TR.md` bölüm 5'teki GUI kimliklerinin gruplarıdır (her GUI satırının ikinci sütunu). Bir paketin kabulü kimliklerinin bireysel kabulüne bağlıdır; durumları `docs/GUI-BOLUM5-TARAMA_2026-12-20_TR.md` tablosundan izlenir.

| Paket | Sınıf | Paketteki GUI kimlikleri | Bölüm 5 taramasındakiler |
|---|---|---|---|
| A01 | KARIŞIK | GUI-23, GUI-26, GUI-29 | GUI-23, GUI-26, GUI-29 |
| A02 | KARIŞIK | — | — |
| A03 | KARIŞIK | GUI-219, GUI-229 | GUI-229 |
| A04 | YAZILIM | GUI-216, GUI-232 | GUI-216, GUI-232 |
| A05 | YAZILIM | GUI-11, GUI-222, GUI-224, GUI-225, GUI-226 | GUI-11, GUI-222, GUI-224, GUI-225, GUI-226 |
| A06 | KARIŞIK | GUI-228 | GUI-228 |
| A07 | KARIŞIK | GUI-217 | GUI-217 |
| A08 | KARIŞIK | GUI-235 | GUI-235 |
| A09 | YAZILIM | GUI-01, GUI-02, GUI-139 | GUI-01, GUI-02, GUI-139 |
| B02 | YAZILIM | GUI-59 | GUI-59 |
| B03 | KARIŞIK | GUI-61, GUI-62, GUI-63, GUI-66, GUI-68, GUI-71 | GUI-61, GUI-63, GUI-66, GUI-68, GUI-71 |
| B05 | YAZILIM | — | — |
| B06 | KARIŞIK | — | — |
| B08 | KARIŞIK | GUI-102 | GUI-102 |
| B09 | KARIŞIK | GUI-113, GUI-117, GUI-122 | GUI-117, GUI-122 |
| B10 | KARIŞIK | — | — |
| B11 | KARIŞIK | GUI-112, GUI-114, GUI-115, GUI-119, GUI-120, GUI-121, GUI-123, GUI-125, GUI-127 | GUI-112, GUI-114, GUI-115, GUI-119, GUI-120, GUI-121, GUI-123, GUI-125, GUI-127 |
| C01 | KARIŞIK | GUI-128, GUI-131, GUI-134, GUI-136, GUI-137, GUI-151 | GUI-128, GUI-131, GUI-134, GUI-136, GUI-137, GUI-151 |
| C02 | KARIŞIK | GUI-133 | — |
| C03 | YAZILIM | GUI-142, GUI-143 | GUI-142, GUI-143 |
| C04 | KARIŞIK | GUI-153 | — |
| C05 | KARIŞIK | GUI-152 | — |
| C06 | KARIŞIK | — | — |
| C07 | KARIŞIK | — | — |
| C08 | KARIŞIK | — | — |
| C09 | YAZILIM | GUI-146, GUI-147 | GUI-146, GUI-147 |
| C10 | KARIŞIK | GUI-170, GUI-171 | GUI-170, GUI-171 |
| C11 | YAZILIM | — | — |
| C12 | YAZILIM | — | — |
| C13 | YAZILIM | — | — |
| D01 | YAZILIM | GUI-190, GUI-191, GUI-192, GUI-195, GUI-198 | GUI-190, GUI-192, GUI-195 |
| D02 | KARIŞIK | — | — |
| D03 | YAZILIM | GUI-209, GUI-210, GUI-211, GUI-213 | GUI-209, GUI-210, GUI-211, GUI-213 |
| D05 | KARIŞIK | — | — |
| X01 | KARIŞIK | GUI-04, GUI-05, GUI-14 | GUI-04, GUI-05, GUI-14 |
| X02 | YAZILIM | GUI-06, GUI-187, GUI-231 | GUI-06, GUI-187 |
| X03 | KARIŞIK | GUI-22 | GUI-22 |
| X05 | KARIŞIK | GUI-101, GUI-109 | GUI-101, GUI-109 |
| X06 | KARIŞIK | GUI-138, GUI-150, GUI-221 | GUI-138, GUI-150, GUI-221 |
| X07 | KARIŞIK | GUI-172 | GUI-172 |
| X08 | KARIŞIK | GUI-177, GUI-186 | GUI-177, GUI-186 |
| X09 | KARIŞIK | — | — |
