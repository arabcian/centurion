# Centurion: kalan işler, toplu devir tablosu

22 Aralık 2026 · arabcian/centurion · bütün dallar birleşik; kod denetimi `da5af3a` üzerinde, sonradan Testing T01–T05 (`317fcba`) ve ilgili düzeltmeler eklendi

Bu tablo dağınık devir belgelerindeki **hâlâ açık** işleri tek yerde toplar. Ayrıntı, "Kaynak" sütunundaki belgededir;
çelişki olursa bu tablo daha yenidir.

**Kanıt sütunu:** *kod* = `da5af3a` üzerinde koda bakılarak doğrulandı · *test* = bu turda çalıştırıldı ·
*belge* = yalnız kaynak belgeden alındı, yeniden doğrulanmadı.

## 1. Durum

- `claude/sweet-fermi-div3tf` ve `claude/zen-goldberg-we54dj` (bu oturum) birleştirildi. Diğer bütün `claude/*` dallarının
  commit'leri bu kodun içinde; bu iki dalın son değişiklikleri de 22 Aralık'taki senkronizasyon birleştirmesinde korundu.
- Bu oturumun kodu (`ced61b7`): açılış değeri kalibrasyon referansından farklı olan ayarlar artık ortak modele giriyor;
  karar marjı 0,03 → 0,02, küçük etki cezası 0,10 → 0,05.
- Hiçbir yeni iş gerçek Legion üzerinde denenmedi. Aşağıdaki en büyük borç budur.

| Kontrol (`da5af3a`, bulut) | Sonuç |
|---|---|
| `cargo test --release --workspace --locked` | 1203 geçti, 0 kaldı |
| `cargo clippy … -D warnings` | Temiz |
| Python testleri (`gui/tests/*_test.py`, `tests/test_*.py`) | 81 geçti, 0 kaldı |
| Uzun simülasyonlar | `loso_against_loo` geçti; üç test **kaldı**, sayılar bu oturumdan önceki kodla aynı (bölüm 3, A-1) |
| GUI derlemesi ve CTest | CI `gui` işi geçti; yerelde koşulmadı (Qt 6 yok). `317fcba` için o commit'in ve birleştirmenin CI sonucuna bakın |

## 2. Önce kullanıcı kararı isteyenler

| No | Karar | Neden önemli | Öneri |
|---|---|---|---|
| Q-1 | Çekirdek 7.4 üzerinde yeni kalibrasyon (sıcak Load dahil) | Eski satırlar 7.2/7.3'ten; çekirdek, yaş ve protokol indirimiyle çok az ağırlık taşıyor | Önce yeni preseti `--verify` ile ölç. Beklenen yarar yaş değil ölçüm kalitesi ve sıcak Load kapsamı; aynı presetlerin tek çözümü değil |
| Q-2 | Sabit kuralların ölçüme açılması | Gaming'de 60 satırın 43'ü ağırlıklarla hiç değişmiyor | Q-1'in sonucunu gördükten sonra karar ver |
| Q-3 | `sim-baseline.json` yenilensin mi | A-1'deki `false_seen` artışı AT-A3 değişikliğiyle (`2c5e0e7`) geldi; yenilemek açık hatayı gizler | Önce A-1 |
| Q-4 | `HealthTab` sayfalarının ilk açılışta kurulması | Büyük refactor; kazancı ölçülmedi | Önce `CENTURION_PERF_HEALTH=1` ile ölç |
| Q-5 | ZenSMU A–E kod kararları (`memory_spd.rs`) | Boş CS0'da tRFC1/2 yanlış; diğerleri yalnız gösterim | C'yi yaz, gerisini donanım sonucuna bırak |
| Q-6 | Testing planı (`Centurion-Advanced-Testing-Plan-1e00bd7.md`) | **Kapandı.** Kullanıcı dosyayı verdi; ölçütler karşılaştırıldı, boşluklar kodlandı (`TESTING_KALAN…` bölüm 3.1) | Yok; donanım denemesi bekliyor |

## 3. Kod işleri

### Autotune ve kalibrasyon

**Ayrıntılı ve daha güncel rapor: `AUTOTUNE_KALAN_ISLER_DEVIR_2026-12-22_TR.md`.** Çelişkide o geçerlidir.
**Bu tablodaki AT ve A maddelerinin çoğu yazıldı; güncel durum o raporun "Kapanış durumu" bölümündedir.** Kod işi olarak
yalnız A-1 (AT-A3) açık; A-3 ve A8 donanım sonucunu bekliyor.
AT numaraları kullanıcının "Deep Autotune incelemesi" raporundandır (depoda yok).

| No | Öncelik | Eksik | Nereden başlanır | Kanıt |
|---|---|---|---|---|
| A-1 | P1 | AT-A3: güçlü etkiyi tespit ve yanlış alarm testleri kalıyor. `seen_independent_holdout`: makine 71 tespit 0,886 (hedef 0,90). `seen_test_rates`: makine 7 yanlış alarm 0,095 (sınır 0,05). `sim_regression`: `false_seen` 0,095 (baseline 0); gaming kaybı 0,110 → 0,074 (iyileşme) | `assess_seen`, `seen_contrast`; eşik, tohum veya baseline değiştirerek geçirme | test |
| AT-01 | P0 | Tahmin, plan denetlenmeden önce hesaplanıyor; sistemde olmayan ayar tahmini şişirebiliyor | `autotune.rs`: `predict` ile `assemble` sırası | kod |
| AT-02 | P0 | Tahmin `thp` ve `vm.dirty` gruplarını görmüyor: yalnız aynı adlı anahtarları alıyor. (Açılış değerine göre fark kısmı `ced61b7` ile yapıldı) | `calibrated_cfg` | kod |
| AT-03 | P0 | "Farklı kaydet" ile kaydedilen presette hedef ve ağırlık bilgisi kalmıyor | `OptimizeTab::saveAs`: `autotune` alanı yazılmıyor | kod |
| AT-04 | P0 | Doğrulama, listedeki yasak ayarı canlı değerle aynı olsa da "atlandı" sayıyor; tam onay engelleniyor | `verification_cfg`: `NOT_IN_VERIFY`, `tune::current` denetiminden önce | kod |
| AT-05 | P0 | İstenen, uyarlanan ve fiilen kullanılan ağırlık ayrı kaydedilmiyor | `autotune.rs` bütçe düzeltmesi, `abverify.rs` | belge |
| AT-06 | P1 | Boşta ve yük fazının güveni tek sayıya (en küçüğe) iniyor; zayıf hedef güçlüyü bastırıyor | `calib.rs` `get`: `a.n.min(b.n)` | kod |
| AT-07 | P1 | THP gerekçesi, puanlanan adaydan değil kural tahmininden yazılıyor | `autotune.rs`: `r.pick("thp")` sonrası `thp_fx` | kod |
| AT-08 | P1 | Büyük bölümü `ced61b7` ile yapıldı. Kalan: açılış kaydı temiz değilken de "before TLP/Centurion" yazıyor | `autotune.rs` `Boot default` metni, `defaults.rs` | kod |
| AT-09, AT-10 | P1 | Kararlılık cezası, ham etki ve eleme nedeni ayrı kaydedilmiyor; ölçüm seçimi kural gibi korunabiliyor | `joint_pass`, `stability.rs` | belge |
| AT-11 … AT-13 | P1 | Satır indirimlerinin nedeni, hedef başına oturum dışı doğruluk, hedefli kalibrasyon | `calib.rs`, `centurion-calibrate.rs` | belge |
| AT-14 | P1 | Raporda önerilen, değişen, doldurulan satır sayıları ayrı değil | `optimizetab.cpp` rapor penceresi | belge |
| AT-15, AT-16 | P2 | Deep açıklaması, marjın GUI'de gösterilmesi, eleme izinin dışa aktarımı | `optimizetab.cpp` | belge |
| A-2 | P1 | Deney planlayan `analyse` hâlâ eski eşikleri (0,03 / 0,10) kullanıyor; kararla aynı değil | `centurion-calibrate.rs` `analyse` | kod |
| A-3 | P2 | Yeni eşiklerle 10 oturumda karar değişimi 10 → 16 (ortalama kayıp 0,187 → 0,129) | `INCUMBENT`; donanım sonucundan sonra | test (birleştirmeden önce) |
| A-4 | P3 | `docs/AUTOTUNE.md` zorunlu boşta koşu için %10, sıcak disk için %30 diyor; kod ikisini de atıyor | Belge ve iki stderr metni | kod |
| A-5 | P3 | `autotune-seen.json` oku-değiştir-yaz: aynı anda iki hedef birbirinin kaydını ezebilir | `autotune.rs` `seen_path` | belge |
| A-6 | P2 | CAL-A04, CAL-M06, CAL-K11 ve P3: CAL-M04, M05, M07, M09, M10 | Hız odaklı: önce profil çıkar | belge |
| A-7 | P2 | C5: oyunlarda MangoHud ile A/B kare süresi; A8: koşu içi ölçüm sırası | `ROADMAP-AUTOTUNE-KALAN.md` | belge |

### Diğer sayfalar

| No | Öncelik | Eksik | Kaynak | Kanıt |
|---|---|---|---|---|
| L-1 | P2 | T-04: renk farkı hedefi (en az 2 kat) tutmadı; efektler şekille ayrışıyor. Ölçüt kaldırılsın mı kullanıcıya sor | `LIGHTING_KALAN_ISLER…` | belge |
| L-2 | P2 | K-3: ekran yakalama 1080p'de 20 ms, 1600p'de 32 ms (sanal ekran). Gerçek X11'de ölç, gerekirse ayrı iş parçacığı | aynı | belge |
| L-3 | P2 | `CENTURION_SCREEN_CAPTURE` yolu Qt 6.8 ister; bulutta (6.4) hiç derlenmedi | aynı | belge |
| Z-1 | P2 | ZenSMU: tPHYWRD, tSTAG genişliği, tRFC1/2 yalnız CS0, power-down etiketi, yenileme modu | `ZENSMU_KALAN_ISLER…` bölüm 3 | belge |
| T-1 | P3 | Testing: tutarsızlık eşiği, SMART okumasının uykuyu engellemesi, koşuların saklanmaması, cTGP ve sürücü limitinin ayrı çizgi olmaması | `TESTING_KALAN…` bölüm 4 | belge |
| P-1 | P2 | Kararlı Arch paketi eski `2.0.0` sürümüne ve commit'ine bağlı, `epoch` yok. Yenilenirken `epoch=1` gerekir | `packaging/arch/centurion/PKGBUILD` | kod |
| G-1 | P2 | GUI-ARCH: arşivdeki eski GUI maddelerini kodla eşleştir. FIX-01–21'in özgün metni yok, kullanıcıdan iste | `KALAN_ISLER_DEVIR_RAPORU…` bölüm 6 | belge |

## 4. Kod var, ölçüm veya simülasyon kabulü yok

Birim testleri CI'da çalışıyor; kabul ölçütleri koşulmadı. Bayrakların hepsi varsayılan olarak kapalı.

| Madde | Bayrak veya komut | Gerekli kabul |
|---|---|---|
| CAL-K01 | `CENTURION_FAST_SCAN` | Eşit sürede eski bayrak / yeni / tam ölçüm karşılaştırması |
| CAL-K02 | her zaman açık | Eksik kuyruk ölçümü oranı ve karar kalitesi |
| CAL-K07, CAL-S04 | `CENTURION_HEAT_BLOCK_AB` | Eşit bütçeli termal simülasyon |
| CAL-K09 | `CENTURION_DEPENDENCY_CHECK` | Açık/kapalı simülasyon, gerçek kayma |
| CAL-K10 | `--verify-race` | Süre, karar kalitesi, geri alma. GUI'de karşılığı yok |
| CAL-S05 | bayrakların tümü | Aç → kapat → aç, eski geçmiş korunmalı |
| CAL-A03 | `CENTURION_LOCAL_SENSITIVITY` | Kayıp ve yanlış eleme simülasyonu |
| SC-PREVIEW, PERF-02 | — | Gerçek ekran ve açılış ölçümü |

Ayrıntılı test adımları: `CLAUDE_TEST_DEVIR_2026-12-22_TR.md`.

## 5. Yalnız kullanıcının Legion'ında yapılabilecekler

CPU yükü, güç sınırı ve `cpu_uncap` denemeleri kullanıcının açık izniyle yapılır.

| Sıra | İş | Adımlar |
|---|---|---|
| 1 | **Güvenlik:** Testing gözlemi uyuyan dGPU'yu uyandırıyor mu. Uyandırıyorsa önce bunu düzelt | `TESTING_KALAN…` bölüm 7 |
| 2 | Yeni Autotune presetini `centurion-calibrate --verify` ile açılış durumuna karşı ölç | `AUTOTUNE.md` |
| 3 | Q-1 kalibrasyonu | `AUTOTUNE.md` |
| 4 | Sahneler K-06, 10 adım; 5 ve 6 WMI ile limit yazan Legion ister | `SCENES_KALAN…` bölüm 2 |
| 5 | Ryzen Curve kabulü: canlı −5 iken all-core −3 kaydet, uygula, −3 oku; ayrıca RC-16 … RC-24 | `RYZEN_CURVE…` bölüm 6 ve ek |
| 6 | ZenSMU, 12 adım | `ZENSMU_KALAN…` bölüm 2 |
| 7 | Testing, T04 ve T06 … T20 | `TESTING_KALAN…` bölüm 7 |
| 8 | Aydınlatma D-1 … D-6 | `LIGHTING_KALAN…` bölüm 2 |
| 9 | Kalibrasyon güvenliği: CAL-S01 (panikte fan kilidi), CAL-A06 (geri alma), sched_ext (E1), telemetri (A1, A2), Calibration sekmesi (C2–C4, C6) | `KALAN_ISLER_DEVIR_RAPORU…` bölüm 2, 7 |
| 10 | Performans: `tools/perf-measure.sh`, ekran efektleri; Gentoo'da `emerge` | `PERF_REFACTOR…` |

## 6. Kapanmış, yeniden açmayın

- PERF'te kalan 6 eski Python testi PERF-03 ile düzeltildi ve CI'da.
- `--verify` hata verince biten blokların kaybolması: kodda düzeltilmiş (`verify_main`, `ended`).
- SC-PREVIEW ve CAL-K01, K02, K07, K09, K10, S04, S05, A03: genel rapor "kodlanmadı" diyor, sonradan kodlandı (bölüm 4).
- RC-01 … RC-24, K-01 … K-05, K-07, K-08, E-01 … E-19 ve Testing T01 … T20 kodlandı. NEW-02, AT-C5 ve CAL-A07 kullanıcı kararıyla atlandı.

## 7. Devralan modele kurallar

- Yanıt Türkçe; kod, yorum ve commit İngilizce. Yeni arayüz metni `gui/i18n/centurion_tr.ts` çevirisi ister.
- Önce `git fetch origin`. `main` ve `experimental` aynı commit'te, yalnız fast-forward; olmuyorsa dur ve sor.
- Bu tablo kod veya push onayı değildir: her madde için kullanıcıdan **Yaz / Atla** al.
- Simülatörde 71/113/181 ayar seçmek için kullanılmaz; baseline kullanıcı onayı olmadan yazılmaz.
- Donanımda denenmemiş işe "tamamlandı" deme. Biten satırı bu tablodan sil, sonucu kaynak belgesine yaz.
