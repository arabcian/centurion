# Centurion Autotune: kalan işler ve devir raporu

22 Aralık 2026 · arabcian/centurion · incelenen kod: `7321230` (Rust tarafı `da5af3a` ile aynı)

Kapsam yalnız Autotune ve onu besleyen kalibrasyon. Raporu devralan modelin önceki konuşmaları görmediği varsayılır.
Diğer sayfalar: `KALAN_ISLER_DEVIR_TABLOSU_2026-12-22_TR.md`.

- **AT-01 … AT-16** kullanıcının "Deep Autotune incelemesi" raporundan gelir. O rapor depoda yok; gereken kısmı buraya alındı.
- **CAL-…** ve **AT-A3** `KALAN_ISLER_DEVIR_RAPORU_2026-12-22_TR.md` maddeleridir.
- Satır numaraları `7321230` içindir. Kısaltmalar: `at` = `crates/centurion-helpers/src/autotune.rs`, `calib` = aynı dizinde
  `calib.rs`, `cal` = aynı dizinde `bin/centurion-calibrate.rs`, `opt` = `gui/src/optimizetab.cpp`.

## 0. Kapanış durumu (aynı gün, sonraki oturum)

Kullanıcı bütün kod maddelerinin yazılmasını onayladı. Aşağıdaki bölümler devir anındaki hâldir; güncel durum bu tablodur.
**Hiçbiri gerçek Legion'da denenmedi.**

| Madde | Durum |
|---|---|
| AT-01, 02, 05, 06, 07, 08, 09, 10, 14, 16, A-5 | Kodlandı, birim testli |
| AT-03, 04, 11, 12, 13, 15, A-4 | Kodlandı, birim testli. Rapor penceresindeki akışlar gerçek pencerede elle denenmedi |
| A-2 | Ölçüldü, **alınmadı** (aşağıda). Arama 0,03 / 0,10 ile kaldı (`SEARCH_AT`) |
| AT-A3 | **Model 9 ile ölçüt geçti (0,905), iki simülasyon testi kalıyor** (aşağıda, 24 Aralık). Öncesi: ölçüt kullanıcı onayıyla yeniden yazıldı: geliştirme makineleri geçti, bağımsız makineler tespitte **kaldı** (0,877; hedef 0,90). Aşağıda "AT-A3 incelemesi" |
| A-3 | Bekliyor: gerçek cihaz sonucu gerekli |
| CAL-A04, M04, M05, M06, M07, M09 | Profil çıkarıldı, kazanç yok, kod yazılmadı (aşağıda) |
| CAL-M10, K11 | Kod yazılmadı. M10: bellek bütçesi balast için zaten uygulanıyor, faz sırasını değiştirmek için ölçülmüş bir gerekçe yok. K11: örnekleme pilin güncelleme süresine zaten uyuyor; gerçek pil kabulü açık |
| C5 | Kodlandı (MangoHud otomatik kayıt, oyun başına A/B özeti). Gerçek oyunda denenmedi |
| A8 | Donanım ölçümü gerekli |
| Bölüm 5 | Simülasyonla sınanabilenler koşuldu (aşağıda). Bütün bayraklar kapalı kaldı |
| K-1, K-2, K-3 | K-1, K-2: kullanıcı kararı. K-3: baseline kullanıcı onayıyla 12 tohumla yenilendi |

**AT-08 nedeni.** TLP'nin udev kuralı (`85-tlp.rules`), güç kaynağı sürücüleri açılışta kaydolurken `tlp auto` çalıştırıyor. Bu,
bütün servislerden önce olduğu için servis sırası kaydı temizlemez. TLP 1.6.1 paketinden okundu, kullanıcının makinesinde
doğrulanmadı. Artık neden kaydediliyor ve yalnız TLP'nin yönettiği ayarlar şüpheli sayılıyor.

**A-2 ölçümü** (`search_thresholds`, eşit bütçe, makine başına 3 tohum; eski arama → karar eşiğiyle arama):

| Makine | Saf gürültüde değişiklik | Küçük etkide kazanç | Gerçekçi senaryoda kazanç |
|---|---|---|---|
| 19 | 0 → 0 | 0,329 → 0,236 | 3,881 → 4,162 |
| 43 | 0 → **3** | koşulmadı | koşulmadı |
| 211 | 0 → 0 | 0,638 → 0,331 | 3,510 → 3,467 |
| 223 | 0 → 0 | 0,024 → 0,000 | 0,928 → 0,911 |
| 307 | 0 → 0 | 0,100 → 0,049 | 4,515 → 5,065 |
| 331 | 0 → 0 | 0,477 → 0,318 | 3,522 → 3,826 |

Kabul şartı saf gürültüde sıfırdı. Büyük etkilerde üç makine kazandı, üçü ya kaybetti ya koşulmadı.

**Hız profili** (`perf_shares`, 4 çekirdek; 1000 satırlık bir hedef 2361 ms):

| Madde | Ölçüm |
|---|---|
| M06 oturum dışı hesap | 69 ms, yaklaşık %3 |
| M04 ortak çekirdek verisi | 9 ms, %1'in altında |
| M05 kalıcı faktör | Saklı hiperparametreyle yeniden kurma 91 ms; kazanılabilecek en fazla bu |
| M09 rank-k güncelleme | Arama her adımda hiperparametreyi değiştirdiği için uygulanamaz; geriye aynı 91 ms kalıyor |
| M07 işçi havuzu | Bir paralel bölümün kurulumu 0,12 ms. Bir fitte yaklaşık 25 değerlendirme var, toplam tahminen 10 ms |
| A04 karar önbelleği | İsabet %97 (399 245 / 412 236), en yüksek bellek 125 MB |

**Bölüm 5 simülasyonları** (`search_flags`; makineler 7/19/43, tohumlar 201–206, eşit süre, toplam gerçek kazanç):

| Arama | Saf gürültüde | Küçük etki 7 / 19 / 43 | Gerçekçi 7 / 19 / 43 | Sonuç |
|---|---|---|---|---|
| Varsayılan | 0 | 0,406 / 0,677 / 1,057 | 8,342 / 7,574 / 5,630 | |
| K01 `FAST_SCAN` | 0 | 0,433 / 0,421 / 1,109 | 6,705 / 6,897 / 5,112 | Gerçekçide kazanç %9–20 düşüyor, küçük etkide karışık: kapalı kalsın |
| A03 `LOCAL_SENSITIVITY` | 0 | aynı | aynı | Hiç eleme yapmadı (1985 çiftte 0): zararsız ama etkisiz |
| K09 `DEPENDENCY_CHECK` | 0 | 0,366 / 0,631 / 1,023 | 7,720 / 7,774 / 5,329 | Bedeli çoğunlukla küçük bir kayıp; karşılığı yalnız bilgi |

- K07, S04 (`heat_order_in_the_model`; doyan kayma, eşit olmayan süre, %10 kayıp koşu, 24 tohum): dönüşümlü sıra ısı etkisinin
  hatasını azaltmadı (0,0040 → 0,0040 ve 0,0043 → 0,0051). Model kaymayı zaten zamanla ayırıyor. Kapalı kalsın.
- K02 (`tail_acceptance`, bulut sanal makinesi, 12 tur): altı kuyruk ölçümünün hiçbiri reddedilmedi. Legion'da koşulmadı.
- S05, K10: birim testleri geçti. Gerçek cihazda bayrak aç/kapat ve `--verify-race` koşulmadı.

**K-2 için bulgu.** CPU, zamanlayıcı, bellek ve depolama kurallarının yazdığı, bu makinede ölçülebilen ayarlar zaten kalibrasyon
planında (`plan`, `calib::EXCLUDED` ve elle bırakılan donanım ayarları dışında). Kuralın değeri ölçüldüyse ortak arama onu tartıyor
ve ancak güvenle daha kötüyse (`KEEP_Z`) bırakıyor. Yani K-2 artık "hangi ayar ölçülsün" değil, "kural değerine tanınan bu öncelik
kalksın mı" sorusu. Simülatör kuralları (`decide_full`) çalıştırmadığı için simülasyonla sınanamıyor.

**AT-A3 incelemesi.** Bulunan ve düzeltilen hata: `model::fit_core` aykırı koşunun ağırlığını ikinci turda geri açıyordu ve
gürültüyü aykırılar tam ağırlıktayken tahmin ediyordu (`MODEL_VERSION` 8).

| Ölçüm (eski → yeni) | Tespit | Yanlış alarm | Diğer |
|---|---|---|---|
| 10 makine × 5 tohum, aynı kayıtlı koşular (7/19/43 ve yeni makineler) | 967/1081 → 1046/1125 (0,895 → 0,930) | 28/862 → 22/862 | Etki hatası 0,0167 → 0,0156 |
| 8 yeni makine × 3 tohum, baştan sona | 437/473 → 454/495 (0,924 → 0,917) | 14/402 → 17/402 | Karar kaybı 0,0977 → 0,0888 (p = 0,06); kapsama 0,858 → 0,892 |
| `seen_independent_holdout` 71 / 113 / 181 | 0,886 / 0,955 / 0,905 → **0,878** / 0,930 / 0,934 | 0,028 / 0,023 / 0,031 → 0,014 / 0,045 / 0,000 | **Kaldı** (71) |
| `seen_test_rates`, makine 7 | 0,964 → 0,982 | 4/42 → 4/42 | **Kaldı** (sınır 2/42) |
| `sim_regression` | | 4/42 | **Kaldı**: Gaming kaybı 0,141, `classic` yanlış karar 0,229 ve kapsama 0,833 de tolerans dışı |
| `loso_against_loo`, `optimism_sim_regression` | | | Geçti; oturum sapması 0,10'da LOSO kapsaması 0,71 → 0,65 |

Neden kodla kapanmıyor:

- "Güçlü" etki, gerçek değeri modelin kendi belirsizliğinin 3 katı olan etkidir; görülme eşiği ise 2,7–3,2 kat. Sınırdaki etkileri
  kusursuz bir test de kaçırır. Kusursuz kalibre testin aynı ayarlardaki tespiti **0,927**, kodunki 0,930. Bir makinede (601) tavan
  0,77; orada 0,90 hiçbir yöntemle tutmaz.
- `SEEN_ALPHA` %3 yanlış alarma izin verir, ölçülen %2,6. Gerçek oran %3 iken `sim_regression` sınırı (1/42) yalnız %64, makine 7
  sınırı (2/42) %87, makine 43 sınırı (1/36) %71 olasılıkla geçilir. Üçünü ve üç bağımsız makineyi birlikte geçmek şansa kalır.
- `sim_regression` 3 tohumla kaybı ±0,03'e bağlar; doğru bir model değişikliği de onu iki yönde oynatır.
- Denenip yarar vermeyenler: bağlı değerler için tam eşik, birleşik (omnibus) test, etkileşimleri bilen kâhin.

**Yeni ölçüt** (kullanıcı onayladı; `bb670c2`, makineler ve tohumlar ilk koşudan önce gönderildi). Sınırlar aynı (%5 yanlış alarm,
%90 tespit), oranlar bütün makineler üzerinden toplu:

| Test | Yanlış alarm | Tespit | Sonuç |
|---|---|---|---|
| `seen_test_rates` (7/19/43 × 8 tohum) | 5/320 = 0,016; gürültüde 0,005 | 0,932 (517 güçlü) | Geçti |
| `seen_independent_holdout` (71/113/181 ve 40 yeni makine) | 20/872 = 0,023; gürültüde 0,008 | **0,877** (1069 güçlü) | **Kaldı** |

- Yeni 40 makinede kusursuz testin tavanı 0,881, kodunki 0,864 (makine başına tavan 0,74–0,97). 0,90 hedefi bu "güçlü" tanımıyla
  oradaki verilerde tutmaz. Ölçüt sonuca bakılarak yeniden değiştirilmedi. 1001–1040 artık görüldü; ayar seçmek için kullanma.
- `sim_regression` 12 tohumla koşuyor. Aynı tohumlarda eski → yeni model: gerçekçi kayıp ortalaması 0,077 → 0,073, `false_seen`
  0,042 → 0,024; `classic` yanlış karar (Gaming) 0,188 → 0,208, `false_seen` 0,017 → 0,050. Baseline yeni modelin değerleridir.

**24 Aralık: model 9. Tespit ölçütü geçti, iki simülasyon testi kalıyor.** Üç neden bulundu ve `fit_core` içinde düzeltildi: ortak
etki ölçeği az veride sıfıra çöküyordu, birkaç büyük etki sıfır etkilerle aynı ölçüde bastırılıyordu, aykırı koşular gürültüyü
şişiriyordu. Eşik, tohum, ölçüt ve baseline değişmedi. Seçim yalnız 5001–5040 makinelerinde ve `classic` 500–799 tohumlarında yapıldı.
Gerçek Legion'da denenmedi.

| Ölçüm, baştan sona (eski → yeni) | Tespit | Yanlış alarm |
|---|---|---|
| 7001–7080, kod dondurulduktan sonra ilk ve tek koşu (`1c48493`) | 0,889 → **0,915** (1642/1795) | 0,022 → 0,022; gürültüde 0,014 → 0,015 |
| `seen_independent_holdout` | 0,877 → **0,905**: geçti | 0,023 → 0,022; gürültüde 0,008 → 0,012 |
| `seen_test_rates` | 0,932 → 0,922: geçti | 0,016 → 0,025; gürültüde 0,005 → 0,016 |

- İlk sürüm (`d490a52`) `seen_independent_holdout`'ta 0,8994 ile **kalmıştı** (1055/1173). İkinci sürüm hız için yazıldı ve aynı makineler
  yeniden koşuldu; bu yüzden asıl kanıt 7001–7080'dir. İlk sürüm 6001–6040'ta 0,893 → 0,909 verdi.
- "Güçlü" tanımı modelin kendi belirsizliğine bağlı: yeni model daha kesin, daha küçük etkiler de sayılıyor. Eski modelin güçlü saydığı
  etkilerde tespit 7001–7080'de 0,889 → 0,954. Etki hatası orada 0,0164 → 0,0116.
- `sim_regression` **kalıyor**: gerçekçi Gaming kaybı 0,125 → 0,058 (iyileşme, test iki yönlü), gerçekçi kapsama 0,979 → 0,917 (hedef
  0,90), `classic` kapsama 0,667 → 0,583. `classic` 300 başka tohumda tersini gösteriyor (0,683 → 0,750), kaybı orada biraz arttı
  (0,091 → 0,098). Baseline yenilenmedi: kullanıcı kararı.
- `optimism_sim_regression` **kalıyor**: test korumanın en az bir zararlı seçimi elemesini istiyor, bu koşuda koruma hiçbir seçimi
  elemedi. 5001–5040'ta değmeyen seçimler 71/636 → 37/634. Test değiştirilmedi.
- `loso_against_loo` ve `incumbent_head_start_steadies_decisions` geçti; oturum sapması 0,10'da kapsama 0,65, aynı.
- Hız (1000 satır, 4 çekirdek): sıfırdan kurma ve arama birlikte yaklaşık 4,1 s → 5,8 s, saklı ölçekle 0,72 s → 1,1 s.
- 71/113/181, 1001–1040, 6001–6040 ve 7001–7080 görüldü; ayar seçmek için kullanma.

Ayrı bir bulgu: büyük etkileri daha az bastıran ayar başına önsel, etki hatasını
0,0156 → 0,0138 indirdi (aynı kayıtlı koşular). AT-A3'ü etkilemiyor, yazılmadı.

## 1. Kısa durum

Kullanıcının şikâyeti: "Kalibrasyona onlarca ayar giriyor ama Autotune hep aynı presetleri üretiyor."

| Neden | Kanıt | Durum |
|---|---|---|
| Presetin çoğu sabit kurallardan geliyor | Son koşuda 83 önerinin 76'sı kural veya tahmin. 400 rastgele ağırlıkla Gaming'deki 60 satırın 43'ü hiç değişmedi (imza yokken, test profili) | **Açık**, karar K-2 |
| Açılış değeri kalibrasyon referansından farklı olan ayar aramadan düşüyordu | `vm.vfs_cache_pressure`, `vm.compaction_proactiveness`, `vm.watermark_boost_factor`, `mm.lru_gen_min_ttl` | Düzeltildi, `ced61b7` |
| Eşik her ayara tek tek uygulandığı için küçük kazançlar eleniyordu | Simülasyon, bölüm 2 | Gevşetildi, `ced61b7` |
| Ölçüm kalitesi zayıf | Custom + AC bağlamında 72 CPU satırının 58'i 0,20 ağırlıklı, sıcak Load satırı yok, I/O modeli yeni oturumu öngöremiyor | **Açık**, karar K-1 |

**Veri yaşı tek başına neden değil:** kullanıcının raporunda çekirdek indirimini kaldırmak da model saatini son ölçüme çekmek de
83 değerin hiçbirini değiştirmedi. Yeni kalibrasyondan beklenen, yaş değil kalite ve eksik sıcak Load kapsamıdır.

**Hiçbir düzeltme gerçek Legion'da veya kullanıcının kendi imzasıyla denenmedi.** Sayılar simülasyondandır.

## 2. Bu oturumda yapılan (`ced61b7`), tekrar yazma

- `joint_pass` ayarı artık bugünkü açılış değerine göre tartıyor. O değer hiç ölçülmediyse ayar dışarıda kalıyor ve notlarda
  "boot value was never measured" ile adı yazılıyor.
- Ortak kararda `JOINT_MARGIN` 0,02 ve `JOINT_MODESTY` 0,05 (`at:49`). Tek tek kararlar `MARGIN` 0,03 ile kaldı (`at:45`).
- Güvensiz bir kombinasyondaki ayar için ölçülmemiş ara değer önerilmiyor; eleme güvensiz açılış kombinasyonuna geri dönmüyor.

| Ayrılmış 8 sanal makine | Eski | Yeni |
|---|---|---|
| Seçilen değişiklik (gerçekçi senaryo) | 132 | 233 |
| Gerçek kazanç | – | %42 fazla |
| Küçük etkilerde seçilen | 2 | 21 |
| Saf gürültüde seçilen | 0 | 0 |

Bedeli: seçilen 254 değişikliğin 3'ü zararlı. 10 oturumda karar değişimi 10 → 16 (ortalama kayıp 0,187 → 0,129).
Daha gevşek 0,01 / 0,03 denendi ve saf gürültüde değişiklik seçtiği için reddedildi; yeniden deneme.

## 3. Açık kod işleri

Hepsi kodda okunarak doğrulandı; yalnız "kısmen" yazanlarda bir bölüm eski rapordan alındı. Hiçbiri için yazma onayı yok.

### 3.1 P0: tahmin, kayıt ve doğrulama

| No | Sorun (bugünkü kod) | Yapılacak | Kabul |
|---|---|---|---|
| **AT-03** | Rapordan kaydedilen preset `autotune` alanını taşıyor (`opt:4609`), genel **Farklı kaydet** taşımıyor (`saveAs`, `opt:3245`). İki sonucu var: (1) `confirmAutotuneRisk` alan yoksa hemen onaylıyor (`opt:4701`), yani riskli Autotune preseti ABBA sorusu gelmeden uygulanabiliyor; genel risk uyarısı kalıyor. (2) Doğrulama, presetin hedefi yerine o an seçili hedefi kullanıyor (`opt:4034`) | İki kaydetme yolu aynı alanları yazsın. Alan yoksa doğrulamadan önce hedefi kullanıcıya göster | Rapor → kaydet, kapat → farklı kaydet, yeniden aç ve satır düzenle yollarında aynı hedef ve ağırlık; değer değişince eski doğrulama geçersiz |
| **AT-01** | Tahmin karar anında hesaplanıyor (`at:3117`). Makinede olmayan veya güvenlik denetiminden dönen ayar daha sonra, `assemble` içinde eleniyor (`at:3156`); tahmin yenilenmiyor. Örnek: `cpu.epp_boost` yokken bile raporu şişirdi (0,108 yerine 0,030) | Kullanılabilir ayarları kararlardan önce belirle; son plandan yeniden hesapla | Ayarın olmadığı sistemde aramada, sayıda, alternatifte ve tahminde yok; seçim aynı kalır |
| **AT-02** | Tahmin, karar ile modeli aynı isim üzerinden eşliyor (`calibrated_cfg`, `at:2952`). Model THP için `thp`, disk için `vm.dirty` grubunu kullanıyor; karar listesinde `thp.enabled` gibi tek tek adlar var. Bu gruplar tahmine girmiyor. Açılışa göre fark kısmı yapıldı | Grup dönüştürmesini tek yerde yap (`context_value`, `at:1496` ilk örnek) | Yalnız THP veya dirty değişen sentetik örnekte bilinen etki görünür; aynı plan sıfır verir |
| **AT-04** | Doğrulamada `NOT_IN_VERIFY` denetimi canlı değer karşılaştırmasından önce (`cal:3796`). Zaten aynı olan `cpu.smt` bile "atlandı" sayılıyor ve atlama olan preset hiç geçemiyor. GUI'den doğrulama 4 tur ve yalnız Idle (`caljob.rs:14`, `:257`) | Önce güvenilir okumayla "zaten aynı" ayır, sonra yasak listesine bak. Load ve I/O kapsamını sonuçta açıkça yaz | Aynı kalan yasak ayar engel değil; gerçek fark veya okunamayan değer hâlâ engel |
| **AT-05** | CPU–GPU bütçe düzeltmesi güç ağırlığını artırıyor (`measurement_frame`, `at:1398`), ama rapora ve geçmişe önceki ağırlık yazılıyor (`at:3203`). Root yetkilendirmesi (`abverify::authorize`) hedefe ve ağırlığa bakmıyor; bunu yalnız GUI denetliyor | İstenen, uyarlanan ve kullanılan ağırlığı ayrı yaz. `authorize` hedef ve ağırlığı da karşılaştırsın | Aynı değerler, farklı hedefle eski onay geçmez; bütçe kredisi bir kez sayılır |

### 3.2 P1: karar kalitesi

| No | Sorun (bugünkü kod) | Yapılacak | Kabul |
|---|---|---|---|
| **AT-A3** | Üç simülatör testi kalıyor, bölüm 4 | Bölüm 4 | Bölüm 4 |
| **AT-06** | Güven tek sayı: önce dört hedefin en küçüğü (`calib:1559`), sonra Idle ve Load'un en küçüğü (`calib:1076`). Ağırlığı sıfır olan gürültülü bir hedef, güçlü bir hedefi bastırıyor. İlk puanlamayı ve THP'yi etkiliyor; ortak arama modeli doğrudan okuyor | Güveni hedef ve faz başına tut | Sıfır ağırlıklı gürültülü bellek verisi eklemek throughput katkısını değiştirmez |
| **AT-07** | `thp_measured` tahmini tamamen çıkarıp düşük güvenle küçültülmüş ölçümü koyuyor (`at:1719`): az veri, hiç veri olmamasından kötü. Gerekçedeki puan da ölçümden değil ham tahminden (`at:1796`) | Tahmin ile ölçümü güvene göre harmanla; puanı seçilen adaydan yaz | Güven sıfıra giderken sonuç kurala yaklaşır; ekrandaki puan seçilen adayınkiyle aynı |
| **A-2** | Hangi deneyin yapılacağını seçen `analyse` hâlâ 0,03 / 0,10 kullanıyor (`cal:1695`, `modest_cost` `model.rs:155`); karar 0,02 / 0,05 ile veriliyor. Ölçümler artık yanlış sınırın çevresinde toplanıyor | `JOINT_MARGIN` / `JOINT_MODESTY` ile eşitle, simülasyonla sına | Eşit bütçede kayıp artmaz; saf gürültüde değişiklik 0 |
| **AT-09** | Kararlılık cezası geçmiş açılışları **bugünkü** açılış değerine göre sınıflıyor ve olayları süreye göre paylaştırıyor (`stability.rs`, `field_risk`). `teo` "güvenle daha kötü" yazıldı, oysa ölçümü +0,021 idi; onu ceza eledi | Her açılışın kendi referansını sakla. Gerekçede ölçüm ile cezayı ayır | Açılış değeri sonradan değişince geçmiş süreler yeniden sınıflanmaz |
| **AT-10** | Bir kural ayarında değeri ölçüm seçse bile (`measured_rule`, `at:1178`) `measured_only` kümesine girmiyor; `joint_pass` onu kural sayıp koruyor (`at:1590`) | Kökeni ayara değil değere bağla | Aynı ölçüm adayı iki yoldan aynı sonucu verir; gerçek kural korunur |
| **AT-08** | Hesap kısmı bitti. Kalan: açılış kaydı `clean=false` iken de "before TLP/Centurion" yazıyor (`at:1107`); neden temiz olmadığı kaydedilmiyor (`defaults.rs:48`). Kullanıcının 13 kaydının hepsi `clean=false` | Metni duruma göre yaz, nedeni kaydet. Neden hiç temiz kayıt oluşmadığını bul (OpenRC sırası?) | Temiz olmayan kayıtta metin bunu söyler |
| **AT-11** | Koşu ağırlığı dış yük, ekran, sıcaklık gibi çarpanlardan oluşuyor ama satırda yalnız sonuç duruyor (`calib:682`). 0,20 ağırlığın nedeni sonradan bulunamıyor | Neden listesini yan tabloda tut | Yeni ölçümde ekran değişikliği ile IRQ yoğunluğu ayrılır; eskilerde "bilinmiyor" |
| **AT-12** | Kapsama sayacı ağırlığa ve çekirdeğe bakmıyor (`coverage_for`, `calib:1836`): 100 zayıf eski satır "ölçüldü" sayılıyor. Plan yalnız dört standart hedefi biliyor (`cal:1613`), kullanıcının ağırlıklarını değil | Kapsamayı etkin ağırlıkla say; isteğe bağlı olarak kullanıcının ağırlığını plana ekle | Zayıf satırlar yeni çekirdekteki ilk tam oturumu engellemez |
| **AT-13** | Oturum dışı doğruluk dört hedefin ortalaması olarak yazılıyor (`calib:2391`); I/O gecikme (−0,128) ve throughput (−0,116) bunun içinde kayboluyor | Faz × hedef olarak göster; yetersizde yeniden ölçüm iste | Eksi değer kullanıcıya görünür |
| **AT-14** | Başka bir profil için çalışınca her satır "değişiklik" sayılıyor (`at:2759`). `not_modelled`, "etkisi görülmedi" ile "bilinmiyor"u birlikte sayıyor (`at:2862`). Editörün doldurduğu satırlar ayrılmıyor (kısmen) | Önerilen, açılıştan farklı, canlıdan farklı, doldurulan ve bilinmeyen sayılarını ayır | Aynı değerlerden oluşan 83 satır 83 değişiklik görünmez |

### 3.3 P2 ve P3

| No | Sorun | Yapılacak |
|---|---|---|
| AT-15 | GUI'deki "bu ağırlıkla şu kazanır" ipucu 0,03 marjını uygulamıyor (`winnerUnder`, `gui/src/autotunereport.cpp:101`). Deep; `stability`, `storage` ve `budget` ağırlıklarını denemiyor (`at:3071`) | Marjı uygula veya "yaklaşık" yaz; denenmeyen eksenleri belirt |
| AT-16 | Aday puanı ve sapma maliyeti rapora yazılıyor, ortak aramanın eleme sırası ve marjı yazılmıyor | Eleme izini dışa aktar. Eşik tartışmasından önce gerekli |
| A-3 | Karar değişimi 10 → 16 (bölüm 2) | Gerçek cihaz sonucundan sonra `INCUMBENT` (`at:63`) değerini gözden geçir |
| A-4 | `docs/AUTOTUNE.md` (satır 222, 227) ve iki uyarı metni (`cal:1465`, `cal:3305`) koşu %30 / %10 sayılır diyor; kod ikisini de atıyor (`cal:1500`) | Belgeyi ve metinleri düzelt |
| A-5 | `autotune-seen.json` kilitsiz oku-değiştir-yaz (`at:2723`, `at:2932`). Yazma atomik, ama aynı anda çalışan iki hedef birbirinin kaydını ezer | Yazmadan önce yeniden oku veya kilitle |
| CAL-A04, M06, K11, M04, M05, M07, M09, M10 | Hız ve bellek işleri, hiçbiri ölçülmedi | Önce profil çıkar, kazanç yoksa yazma |
| C5 | Oyunlarda MangoHud ile A/B kare süresi. İçe aktarma var (`--field`), otomatik kayıt yok | `ROADMAP-AUTOTUNE-KALAN.md` |
| A8 | Koşu içindeki ölçüm sırası sonucu etkiliyor mu | Önce donanımda ölç; etki yoksa kapat |

## 4. AT-A3: bilinen başarısız testler

Bu turda `da5af3a` üzerinde koşuldu. Sayılar `ced61b7` öncesiyle aynı; yani yeni gerileme değil. CI bu testleri çalıştırmıyor.

| Test | Sonuç |
|---|---|
| `seen_independent_holdout` | **Kaldı:** makine 71 tespit 0,886 (hedef en az 0,90). 113 = 0,955 ve 181 = 0,905 geçti |
| `seen_test_rates` | **Kaldı:** makine 7 yanlış alarm 0,095 (4/42, sınır 0,05). Test burada durdu, 19 ve 43 koşulmadı |
| `sim_regression` | **Kaldı:** `false_seen` 0 → 0,095; Gaming kaybı 0,110 → 0,074 (iyileşme, test iki yönlü) |
| `loso_against_loo` | Geçti |
| `optimism_sim_regression`, `incumbent_head_start_steadies_decisions` | Geçti (`ced61b7` üzerinde, birleştirmeden önce) |

- Kod: `assess_seen` (`at:1207`), `seen_contrast` (`model.rs:1593`), değişikliğin geldiği commit `2c5e0e7`.
- Kaçan güçlü etkilerin yaklaşık yarısında o karşılaştırma için veri yetersizdi. 8 ek tohumda yanlış alarm 5/320 çıktı, yani 4/42
  küçük örnek etkisi olabilir. Bu, sonucu geçti yapmaz.
- `SEEN_ALPHA`, tohum, tolerans veya baseline değiştirerek geçirme. 71/113/181 ayar seçmek için kullanılmaz; geliştirme
  makineleri 7/19/43.

## 5. Kod var, kabulü yok

CI birim testlerini çalıştırıyor; aşağıdaki kabul ölçütleri hiç koşulmadı. Adımlar: `CLAUDE_TEST_DEVIR_2026-12-22_TR.md`.

| Madde | Nasıl açılır | Gerekli kabul |
|---|---|---|
| CAL-K02 kuyruk ölçümü yeterliliği | Her zaman açık | Eksik ölçüm oranı, karar kalitesi. Varsayılan davranışı etkilediği için **önce bu** |
| CAL-S05 protokol ayrımı | Her zaman açık | Bayrak aç → kapat → aç; eski geçmiş korunur |
| CAL-K01 hızlı tarama | `CENTURION_FAST_SCAN` | Eşit sürede karşılaştırma. Prototipte tam ölçümden iyi çıkmadı |
| CAL-K07, S04 termal blok sırası | `CENTURION_HEAT_BLOCK_AB` | Eşit bütçeli termal simülasyon |
| CAL-K09 bağımlılık denetimi | `CENTURION_DEPENDENCY_CHECK` | Açık/kapalı simülasyon |
| CAL-A03 yerel eleme | `CENTURION_LOCAL_SENSITIVITY` | Yanlış eleme oranı. A-2 ile birlikte ele al: aynı `MARGIN` (`cal:1745`) |
| CAL-K10 preset yarışı | `--verify-race` | Süre, geri alma. GUI'de yok |

## 6. Kullanıcı kararı isteyenler

| No | Karar | Öneri |
|---|---|---|
| K-1 | Çekirdek 7.4 üzerinde, sıcak Load dahil yeni kalibrasyon | Önce bölüm 7'deki 1. ve 2. adımı yap. AT-11 önce yazılırsa düşük ağırlığın nedeni de görülür |
| K-2 | Ölçülebilen sabit kuralları ölçüme açmak | "Hep aynı preset" için kalan en büyük kaldıraç, ama en riskli değişiklik. AT-06 ve AT-10'dan sonra, tek tek |
| K-3 | `sim-baseline.json` yenilensin mi | Hayır, AT-A3 kapanana kadar |

## 7. Yalnız kullanıcının Legion'ında

1. Yeni kodu kur, Autotune'u çalıştır. Raporda yeni seçilen ayarlara ve "never measured" notuna bak.
2. Preseti adıyla kaydedip açılış durumuna karşı ölç (`PRESET_ADI` değiştirilir):

```bash
sudo centurion-calibrate --verify "PRESET_ADI" --goal gaming
```

3. K-1 onaylanırsa kalibrasyon: prizde, Custom profil, ekran kararması kapalı, en az iki bağımsız oturum.
4. Kabul: en az dört ABBA bloğu, atlama ve OOM sıfır, geri yükleme doğrulanmış, karar aralığının alt sınırı sıfırın üstünde.
   Oyun iddiası için ayrıca aynı sahnede kare süresi ölçülür; benchmark puanı FPS değildir.
5. Ölçülmemiş diğerleri: koşu telemetrisi (A1), güç bütçesi (A2), sched_ext (E1), Calibration sekmesi (C2–C4, C6),
   CAL-S01 (panikte fan kilidi), CAL-A06 (uygulamanın geri alınması).

Uzaktan teşhis için yeterli dosyalar: `/var/lib/centurion/` içinden `signature.json`, `defaults.json`, `outcomes.json` ve
`~/.local/share/centurion/autotune-runs-v1.json`. Bu oturumda kullanıcının makinesine bağlanılamadı ve bu dosyalar görülmedi.

## 8. Önerilen sıra

1. **AT-03** (küçük, güvenlik sorusunu atlatıyor), ardından **AT-04** (doğrulama bugün çoğu Autotune presetinde geçemiyor olabilir).
2. **AT-01 + AT-02** birlikte: aynı tahmin kodu. Rapor doğru sayıyı göstermeden diğer kararlar değerlendirilemez.
3. **A-2**, sonra **AT-05**, **AT-11**.
4. Donanım: bölüm 7, adım 1–2; sonra K-1 kararı.
5. **AT-06, AT-07, AT-10, AT-09** tek tek, her biri simülasyonla.
6. K-2 kararı, sonra P2 ve P3.

## 9. Kurallar ve komutlar

- Yanıt Türkçe; kod, yorum ve commit İngilizce. Yeni arayüz metni `gui/i18n/centurion_tr.ts` çevirisi ister. CHANGELOG kaydı 0.9.0 altına.
- Her madde için kullanıcıdan **Yaz / Atla** al; bu rapor onay değildir. Atlananlar: NEW-02, AT-C5, CAL-A07.
- `main` ve `experimental` aynı commit'te, yalnız fast-forward. Önce `git fetch origin`; aynı depoda başka oturumlar da çalışıyor.
- Karar eşiğine veya aramaya dokunan her değişiklikte önce ve sonra simülasyon koş. Daha çok değişiklik seçmek başarı ölçütü
  değildir: gerçek kazanç artmalı, saf gürültüde seçim sıfır kalmalı.
- `docs/AUTOTUNE.md` içindeki sabitleri `tests/doc_consistency.rs` denetler; birlikte güncelle.

```bash
cargo test --release --workspace --locked
```

```bash
for t in seen_independent_holdout seen_test_rates sim_regression optimism_sim_regression loso_against_loo; do
  cargo test --locked --release -p centurion-helpers --bin centurion-calibrate "calsim::$t" -- --ignored --exact --nocapture || echo "FAIL $t"
done
```

Eşik karşılaştırması (makineler 401, 409, 419, 421; tek makine için `CENTURION_SIM_MACHINE=401`):

```bash
cargo test --locked --release -p centurion-helpers --bin centurion-calibrate "calsim::joint_thresholds" -- --ignored --exact --nocapture
```
