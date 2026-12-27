# GPU stres testi: devir tablosu (27 Aralık 2026)

arabcian/centurion · `experimental` ucu `91e4be0` üzerinde yazıldı. Konu: `centurion-gpustress` (Vulkan compute ile çekirdek ve VRAM testi) ve
arayüzdeki **GPU Test** kutusu. Bu belge işin geçmişini bilmeyen birinin devralması için yazıldı.

**Kanıt sütunu:** *kart* = RTX 5080 Laptop'ta çalıştırıldı · *yazılımsal* = yalnız Mesa lavapipe'ta (CPU üzerinde Vulkan) çalıştırıldı ·
*kod* = bu turda koda bakıldı · *belge* = önceki kayıttan alındı, yeniden doğrulanmadı.

## 0. Kısaca durum

- Planın kodunun çoğu `experimental`de. Eksik kod: X1, A8'in arayüzü ve K2'nin otomatik taraması.
- Gerçek kartta yalnız 727e803 ve öncesi çalıştı. **PR 63 ve sonrasında eklenen hiçbir şey hiçbir gerçek GPU'da çalıştırılmadı.** AMD ve Intel hiç denenmedi.
- Kararsız eğride şimdiye kadarki bütün hataları eski yük (`classic`) buldu. Yeni yüklerin ondan iyi olduğunu gösteren bir ölçüm yok.
- **İlk düzeltilecek şey B-1:** Undervolt planlayıcısı bu kartta hatasız bir karma testi bile "zayıf" sayıyor.

## 1. Bu işe nereden bakılır

| Ne | Nerede |
|---|---|
| Aracın tanımı (komutlar, JSON alanları, çıkış kodları, yüklerin çalışması) | `docs/GPUSTRESS.md`; eskiyen yerleri için bölüm 5, B-9 |
| Plan, gerekçeler, kaynak makaleler | `docs/GPUSTRESS_VULKAN_PLAN_2026-12-25_TR.md` |
| 26 Aralık kart ölçümlerinin tamamı | `docs/GPUSTRESS_OLCUM_2026-12-26_TR.md` ([PR 99](https://github.com/arabcian/centurion/pull/99) ile geliyor) |
| Çekirdek testi: ortak döngü, karma sırası, `classic` | `crates/centurion-gpustress/src/cores.rs` |
| `exact` ve `step` · `droop` · `power`/`droop-fma` · `cache`/`branch` | `exact.rs` · `droop.rs` · `experimental.rs` · `coverage.rs` |
| VRAM testi · stok referansı · Vulkan gönderimi ve süre ölçümü | `vram.rs` · `stock.rs` · `ctx.rs` |
| Shader'lar (WGSL, `build.rs` içinde naga ile SPIR-V'ye çevrilir) | `crates/centurion-gpustress/shaders/` |
| Arayüz mantığı ve kutu | `gui/src/gpustress.cpp`, `gui/src/gpustressbox.cpp` |
| Sonucun undervolt kanıtına çevrilmesi | `gui/src/uvevidence.cpp` (`gradePass`), `gui/src/uvplan.h` (`judge`) |
| Aracı root ile çağıran ikinci yer | `crates/centurion-helpers/src/intel_uv_search.rs` (Intel iGPU voltaj araması) |

## 2. Fazlar

| Faz | İçerik | Kod | "Bitti" ölçütü | Durum |
|---|---|---|---|---|
| 1. Temel | A1, A2, A3, K1 | Var | Testler geçer, bir gerçek GPU'da doluluk ölçülür | **Bitti.** Doluluk %99,98 (hedef %98) |
| 2. Undervolt | K3, K4, `mix`, A9 | Var | Kararsız eğride eski ve yeni testin hata bulma süresi karşılaştırılır | Karşılaştırma ilk paylarla yapıldı, yeni yük yarar göstermedi. Bugünkü paylarla aynı eğride tekrarlanmadı |
| 3. Güç ve bellek | K2, V1, V4, A4, A5, A6 | Var; K2 taraması elle | NVIDIA, AMD ve Intel'den en az birer ölçüm | **Açık.** Yalnız K2 yükleri birer dakika kartta çalıştı |
| 4. Kapsam | K5, K6, V2, V3, A7, A8, X1 | X1 yok, A8 yalnız komut satırı | Her madde kendi ölçütüyle | **Açık.** Kartta hiçbiri çalışmadı |

## 3. Madde madde durum

### 3a. Çekirdek yükleri (`core --load …`)

| No | Yük | Ne yapar | Geldiği yer | Kartta ne görüldü | Kalan |
|---|---|---|---|---|---|
| - | `mix` (varsayılan) | Dakikada `classic` %60, `droop` %20, `exact` %10, `step` %10; `suite` 3 | abaecdd, paylar 28b0b03, düzeltmeler 08ee966 | GAMING eğrisinde 300 s'de 34 hata, stokta 0 (birer koşu) | Düzeltilmiş eğride en az 15 dk |
| - | `classic` | Yoğun, yuvarlamalı FMA; sonucu ilk iki koşudan alınan referansla karşılaştırır | Faz 1 öncesi | Kararsız eğride 600 s'de 278 hata, ilki 10,1 s'de | Karmada K2'nin yerini tutuyor |
| K1 | `exact` | Sonucu önceden bilinen f32 işi, referans istemez | e9f65dc | Stokta 0 hata; kararsız eğride de hata bulamadı | Gerçek bir hatayı yakaladığı hiç görülmedi |
| K3 | `droop` | Yoğun iş, bellek beklemesi, yeniden iş; ani akım değişimi | abaecdd | Kararsız eğride 238 GPU saniyesinde 0 hata | Kendi ölçütü sağlanmadı, payı bu yüzden düşürüldü |
| K4 | `step` | 1-200 ms boşluklarla değişen büyüklükte işler | abaecdd | Kararsız eğride 34 GPU saniyesinde 0 hata | Saat aralığı ölçütü hiç ölçülmedi; B-1 |
| K2 | `power-1/2/4`, `power-mem64/256` | Farklı yoğunlukta FMA zincirleri | 46dab48, düzeltme 5d720ac | Beşi de 60 s hatasız; çoğu yaklaşık 139 W güç sınırında | `power-4` ve `power-mem256` yeniden ölçülmeli (B-4); kazanan seçilmedi |
| K3-C | `droop-fma-control/barrier/fma` | Yoğun FMA ile `droop`, iki kontrol yüküyle | 46dab48 | Üçü de 60 s hatasız | Eşit iş ve eşit sürede karşılaştırma |
| K5 | `cache` | Paylaşılan bellek ve 1 MiB çalışma alanı | 7aaff22, yavaş cihaz düzeltmesi 2f385c3 (PR 67) | Çalışmadı (yazılımsal) | Kartta ilk koşu |
| K6 | `branch` | Veriye bağlı dallanma | 7aaff22, 2f385c3 (PR 67) | Çalışmadı (yazılımsal) | Kartta ilk koşu |
| X1 | f16, int8, f64, matris | - | 7aaff22 yalnız desteği `list` içinde bildirir | - | Yük yazılmadı. f16 ve matris için naga ve Rust sürümü yükselmeli (plan bölüm 8) |

### 3b. VRAM profilleri (`vram --vram-profile …`)

| No | Profil | Ne yapar | Geldiği yer | Kartta ne görüldü | Kalan |
|---|---|---|---|---|---|
| - | `patterns` (varsayılan) | Beş desen: yaz, sonra denetle | Faz 1 öncesi, gönderim e9f65dc ve a863aa1 | Stokta %30 dolulukta 120 s, 0 hata, hesapla yaklaşık 544 GB/s. %80 koşusu cian'ın bildirimi | Bellek offset'i açıkken uzun koşu |
| V1 | `invert` | Oku, denetle, aynı geçişte tersini yaz | 63583f3 (PR 63) | Çalışmadı (yazılımsal) | Geçiş süresini `patterns` ile karşılaştır |
| V4 | `combo-power`, `combo-droop` | VRAM denetimi arasına FMA işi koyar. **Dönüşümlüdür, eşzamanlı değildir** | 63583f3 (PR 63) | Çalışmadı (yazılımsal) | Güç ya da bellek sıcaklığı yalnız VRAM testinden yüksek mi |
| V2 | `scattered` | Tüm alana dağınık sırayla dokunur | 7aaff22, test düzeltmesi 2f385c3 (PR 67) | Çalışmadı (yazılımsal) | Kartta ilk koşu |
| V3 | `retention` | Doldur, 30-60 s ısıtarak beklet, denetle | 7aaff22 | Çalışmadı (yazılımsal) | Kartta ilk koşu |

### 3c. Altyapı

| No | İş | Geldiği yer | Kanıt | Kalan |
|---|---|---|---|---|
| A1 | Sırada 3 gönderim, doluluk ölçümü | e9f65dc | kart: %99,95-99,98 | - |
| A2 | Çekirdek hatalarını test edilen GPU'nun üreticisine ve PCI adresine göre sayma | e9f65dc, a863aa1 | kod, GUI testi | Gerçek bir Xid, amdgpu ya da Intel olayıyla denenmedi |
| A3 | Tek iş için 250 ms üst sınırı | e9f65dc | kart: kalibrasyon tutuyor, ama üç kez aşıldı | B-3 |
| A4 | AMD ve Intel güç, saat, sıcaklık okuma | 63583f3, i915 yolu 5d720ac | kod, sahte sysfs testi | AMD ve Intel kart |
| A5 | Bellek saati (`mem_mhz`) | 63583f3 | kod | Kartta ilk okuma |
| A6 | VRAM hızı ve %5 düşüş uyarısı (yalnız uyarı) | 63583f3 | kod | Art arda iki koşu %2 içinde mi |
| A7 | Hata özeti: bit sayaçları, adres sınırları | 63583f3 | kod, yazılımsal | Kararsız eğride gerçek hatayla |
| A8 | Stok referansı al ve doğrula | 7aaff22 | kod | Kartta ilk koşu; arayüzü yok |
| A9 | `suite`, yük başına süre ve hata, "güçlü geçiş" ölçütü | abaecdd, 63583f3 | kod | **B-1** |
| K2-S | "Compare power runs" düğmesi | 7aaff22 | kod | Her `power` yükünden iki geçerli koşu ister; testleri kendisi başlatmaz |

## 4. Kartta ölçülenler

RTX 5080 Laptop GPU, `0000:01:00.0`, sürücü 621.73.07.

| Tarih, sürüm | Eğri | Test | Hata | İlk hata |
|---|---|---|---|---|
| 25.12, a863aa1 veya sonrası | Stok | `classic`, `exact`, VRAM %30; 120'şer s | 0 | - |
| 26.12, abaecdd | Belirtilmedi | `droop`, `step`, `mix`; 120'şer s | 0 | - |
| 26.12, abaecdd | Çekirdek +390 **ve** bellek +3000 (NVML birimi; kutuya 1500 yazılmıştı) | `classic` 600 s | 278 | 10,1 s |
| 26.12, abaecdd | Aynı | `mix` 600 s, eski paylar (`classic` %30) | 105, hepsi `classic`te | 41,4 s |
| 26.12, 727e803 | GAMING: 900 mV'ta 2812 MHz (stok 2452), bellek 0 | Dokuz tekli yük, 60'ar s | 0 | - |
| 26.12, 727e803 | GAMING | `mix` 300 s | 34, hepsi `classic`te | 188,5 s |
| 26.12, 727e803 | Stok | `mix` 300 s | 0 | - |

Çıktısı görülmeyen bildirimler: 25.12'de stokta VRAM %80 ve o günkü undervolt eğrisinde `classic` ile `exact` hatasız (cian). 26.12'de GAMING ve
VRAM +1000 ile 60 s çekirdek testi 0 hata (NVIDIA Curve konusunun kaydı).

**Bundan ne çıkar**
- GAMING eğrisi büyük olasılıkla kararsız. Koşullar birer kez ölçüldü, kesin kanıt değil. Bellek offset'i 0 olduğu için sebep bellek hız aşırtması olamaz.
- 60 saniye kısa: GAMING'de `classic` ilk hatayı 114 GPU saniyesinden sonra verdi.
- +390 / +3000 koşusunun ilk 200 hatasında 10-23 bit farklı ve yan yana adres yok. Bu çekirdeği gösteriyor, ama ofsetleri ayıran test yapılmadı.

**Ham günlükler** yalnız cian'ın bilgisayarında (tux), başka kopyası yok: `/var/tmp/gpustress-gaming.xWZiKz`, `/var/tmp/gpustress-stock.zWQznJ`;
daha eski koşular ev dizininde (`~/gpu-*.txt`, `~/gpu-*.jsonl`, `~/kararsiz-*.jsonl`). `/var/tmp` temizlenmeden kopyalanmalı.

## 5. Açık bulgular

| No | Bulgu | Kanıt | Öneri |
|---|---|---|---|
| **B-1** | **Planlayıcı bu kartta hatasız karma testi "zayıf" sayıyor ve voltaj önerisinde kullanmıyor.** `gradePass` her yükten istenen sürenin en az %3,5'i kadar GPU süresi istiyor. `step`in karmadaki sırası %10 ve çoğu bilerek boş geçiyor: 300 s'de 9,1 ve 9,7 s ölçüldü, eşik 10,5 s. Pay süreyle aynı oranda arttığı için testi uzatmak düzeltmez | Stok koşusunun GPU süreleri `uvevidence::fromTest`e verildi, diğer koşullar sağlanmış sayıldı: 9,7 s zayıf, 10,6 s güçlü. `piece()` dizisinden hesap: 100 ms'lik tam işte pay yaklaşık %3,55, 90 ms'de %3,3; kurulum süresi bunu daha da düşürür. Karttaki gerçek kayıt dosyasıyla denenmedi | `step` için ayrı ve daha düşük eşik (örneğin %2) ya da GPU süresi yerine geçiş sayısı. `uvplan_test.cpp` bugün 600 s'de 40 s `step` varsayıyor, kart yaklaşık 19 s verir; teste ölçülen sayılar konmalı |
| B-2 | GAMING eğrisi kararsız görünüyor; düzeltilmiş eğri henüz yok | kart | cian eğriyi düşürür (tahmin: tamamı 45 MHz aşağı), sonra 15 dk `mix` |
| B-3 | Bazı işler çok uzun sürdü: 1292, 618 ve 534 ms (sınır 250). Nedeni bilinmiyor | kart | `end` satırındaki `submit_max_in` yükü ve aşamayı yazar; tekrarında buna ve o andaki saatlere bak |
| B-4 | `power-4` ve `power-mem256` yavaş bir işten sonra küçülmüş yükle ölçüldü. Kod düzeltildi (5d720ac) | kod, birim testi | Kartta yeniden ölç. Eski sayıları diğerleriyle karşılaştırma |
| B-5 | `end` satırında 250 ms'yi aşan iş sayısı ve en küçük/en büyük `rounds` yok | kod | Alan ekle; B-3 ve B-4'ü izlemeyi kolaylaştırır |
| B-6 | `loads.classic.fma_operations` 0 yazıyor; anlamı "sayılmadı", "yok" değil | kod | Alanı `classic`, `exact`, `droop`, `step`, `cache`, `branch` için hiç yazma |
| B-7 | `power-1` sırasında kart 9 örnek boyunca 1440 MHz ve yaklaşık 57 W'a indi; nedeni bilinmiyor | belge | Tekrarlanırsa sınırlama nedenleriyle birlikte kaydet |
| B-8 | Bariyerlerin doğruluğu yalnız kod okuması ve sayımla denetleniyor; doğrulama katmanı bilerek kaldırılan bariyeri yakalamadı. Durdurma testi sahte saatle denenmiyor | belge | Düşük öncelik |
| B-9 | Belgeler kodun gerisinde. `GPUSTRESS.md`: girişi yalnız Faz 1'in uygulandığını söylüyor, bölüm 2'deki komutlarda yeni yükler ve VRAM profilleri yok, bölüm 7 yalnız zaman aşımının eğri aleyhine sayıldığını yazıyor. Planın girişi de Faz 1'de kalmış, "Faz 2 incelemesi" (b) maddesi eskidi. `TECHNICAL.md` komut listesi eksik | kod: `judge()` yalnız zaman aşımı olan kaydı atlıyor | Tek bir belge değişikliğiyle güncelle |
| B-10 | 7aaff22 için threadlerde ayrı bir kod incelemesi kaydı bulunmadı; CI hataları PR 67'de düzeltildi | belge | `coverage.rs` ve `stock.rs`i gözden geçir |

## 6. Verilmiş kararlar, yeniden açmayın

| Karar | Neden | Kim, ne zaman |
|---|---|---|
| **Clean-room:** Faz 1 ve 2, başka GPU test araçlarının kaynağı açılmadan yazıldı | Lisans sorunu çıkmasın | cian, 25.12 |
| Aynı kural sonra gevşetildi: kaynak okunabilir, Rust'a taşınabilir | Kod alınırsa ya da taşınırsa **o aracın lisansı ve atıf şartı geçerli kalır** | cian, 25.12. `GPUSTRESS.md` §0 hâlâ eski katı hâli yazıyor |
| Araç saat, eğri, güç sınırı değiştirmez; kullanıcı olarak çalışır | Yalnız yük bindirir. Tek istisna: Intel voltaj araması onu root ile ve temiz ortamla çağırır | Tasarım |
| `mix` içinde `classic` %60 ve ilk sırada | Ölçülen kararsız eğrilerde hataları yalnız o buldu; ilk paylarla `mix` eski testten geç buldu | 26.12, tek kartın ölçümü |
| Yeni yükler ve VRAM profilleri isteğe bağlı; `mix` ve beş desen varsayılan, `suite` 3 | Kartta yararı gösterilmeden varsayılan değişmez | 26.12 |
| Tek yükün geçmesi planlayıcıda kanıt sayılmaz (`classic` zayıf geçiş olarak görünür), hata bulması sayılır | Tek yük eğrinin tamamını sınamaz | 26.12 |
| "Güçlü geçiş": tam `mix`, en az 5 dk, eğri değişmemiş, çekirdek günlüğü okunmuş, süreler GPU saatinden | Eksik kanıtla voltaj düşürülmesin. PR 63'ten önceki bütün geçişler zayıf sayılır | PR 63. Eşik hatası için B-1 |
| Yalnız zaman aşımı eğri aleyhine kanıt sayılmaz; test sonucu yine "kaldı" görünür | Nedeni sürücü ya da başka program olabilir | PR 63, önceki kararın yerine geçti |
| Karma testte her yük süre dolsa da en az bir kez çalışır | Yoksa Intel aramasının kısa testleri boş yere başarısız sayılır | 26.12 |
| VRAM hız düşüşü uyarıdır, "kaldı" vermez | Soğutma ve başka programlar da düşürür | PR 63 |
| Grafik sahnesi, CUDA ve "rezonansı tutturduk" iddiası yok | Plan bölüm 7 | Plan |

## 7. Sıradaki adımlar

1. **B-1'i düzelt.** Kart istemez, küçük bir değişiklik; yapılmadan karttaki yeni uzun testler planlayıcıda işe yaramaz.
2. **Günlükleri kopyala** (bölüm 4), bilgisayar açıkken.
3. **Güncel sürümü kur ve kartta stokta çalıştır.** Sıra: yeni yükler birer dakika, sonra VRAM profilleri, sonra 5 dakikalık `mix`. Komutlar aşağıda.
4. **Düzeltilmiş GAMING eğrisiyle 15 dakika `mix`** (B-2). Arayüzden çalıştırılırsa sonuç planlayıcıya da kaydedilir; komut satırı kaydetmez.
5. **Ofset ayırma testi:** yalnız çekirdek +390, sonra yalnız bellek. cian bunu hata düzeltmeleri bitince yapacağını söyledi; ona sormadan başlatma.
6. **Güç adayı:** her `power` yükünden aynı koşulda iki koşu, sonra "Compare power runs". Hepsi güç sınırındaysa kazanan çıkmaması normaldir.
7. B-5, B-6 ve B-9'u tek değişiklikte topla. X1 ve A8 arayüzü en sonda.

```
GPU=0000:01:00.0; D=$(mktemp -d ~/gpustress-XXXX)
for y in cache branch power-4 power-mem256; do
  centurion-gpustress core --device $GPU --seconds 60 --load $y > $D/$y.jsonl; sync; sleep 15
done
for p in patterns invert scattered retention combo-power combo-droop; do
  centurion-gpustress vram --device $GPU --percent 80 --seconds 120 --vram-profile $p > $D/vram-$p.jsonl; sync; sleep 15
done
centurion-gpustress core --device $GPU --seconds 300 > $D/mix.jsonl
tail -qn1 $D/*.jsonl
```

Beklenen: hepsinde `"status":"pass"`, `"errors":0`, `coverage_complete` true (`patterns` dahil) ve en uzun iş 250 ms altında. Toplam yaklaşık 25 dakika.

## 8. Kurallar ve tuzaklar

- **Kararsız eğri bilgisayarı kilitleyebilir.** Önce açık işler kaydedilsin; eğri, offset ve sahneyi yalnız cian değiştirir.
- Testten önce eğriyi doğrula: `/var/lib/centurion/oc-journal.jsonl` içindeki son `gpu_curve` satırı. Otomatik sahne eğriyi yeniden uygulayabilir.
- cian'ın bilgisayarında `centurion` (`--help` bile) çalıştırma: arayüzü açar ve otomatik sahneyi uygular.
- Rust testleri lavapipe ister, yoksa atlanır. CI ile aynısı (`gpustress` işi):

```
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json CENTURION_REQUIRE_LAVAPIPE=1
cargo test --release --locked -p centurion-gpustress
cargo test --release --locked -p centurion-gpustress --features fault-inject
```

- Bu testler sonuçların doğruluğunu gösterir; doluluk, güç, süre ve gerçek hata yakalama hakkında bir şey söylemez.
- JSON alanları ve çıkış kodları yalnız eklenerek değişir; arayüz ve Intel araması onlara bağlı. Karmanın gücü değişirse `suite` artar.
- `experimental`e doğrudan push dal kuralıyla kapalı, değişiklik PR ile gider. Yeni arayüz metni `gui/i18n/centurion_tr.ts` çevirisi ister.

**Bu turda çalıştırılan:** `91e4be0` üzerinde Rust testleri lavapipe'ta normal (43 + 13) ve hata enjeksiyonlu (43 + 11) derlemede geçti; `uvplan` testi
geçti. Aynı uçta GitHub CI de yeşil. Arayüz testlerinin geri kalanı burada çalıştırılmadı.
