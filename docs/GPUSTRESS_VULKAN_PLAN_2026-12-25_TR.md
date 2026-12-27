# GPU stres testi: Vulkan genişletme planı (2026-12-25)

Kapsam: `centurion-gpustress` aracının, grafik sahnesi olmadan, yalnızca Vulkan compute ile ve üreticiden
bağımsız biçimde güçlendirilmesi. Mevcut davranışın tanımı [GPUSTRESS.md](GPUSTRESS.md)'dedir; bu belge
onun üstüne kurulacak önerilerdir. **Faz 1 (A1, A2, A3, K1) uygulandı** (2026-12-25) ve bir gerçek
GPU'da ölçüldü (bölüm 6); diğer fazlar uygulanmadı. Bölüm 1, Faz 1'den önceki durumu anlatır.

## Özet

1. **En büyük eksik gerilim düşümü (di/dt) testi.** Bugünkü `core` testi neredeyse sabit güç çeken, bellek
   beklemeyen bir döngü. Gerçek GPU ölçümlerine göre en yüksek gerilimi isteyen programlar bunlar değil,
   çekirdeklerin *birlikte* bellek bekleyip birlikte uyandığı programlar (B1). Yani `core` testinden geçen bir
   undervolt oyunda düşebilir.
2. **Referanssız, sonucu önceden bilinen float testi mümkün.** Vulkan'ın kesinlik kuralları buna izin veriyor
   (B4); prototip CPU sürücüsünde denendi (bölüm 3).
3. **VRAM testi hızlı kartlarda büyük olasılıkla boşa bekliyor** ve ölçtüğü hızı bildirmiyor. Oysa hız kaybı,
   donanımın gizlediği bellek hatalarının dışarıdan görülebilen belirtisi olabilir.
4. **Intel GPU kilitlenmesi sayılmıyor**, AMD ve Intel'de saat/güç/sıcaklık kaydedilmiyor.

Önerilen ilk iş paketi: **A1, A2, A3, K1, K3** (bölüm 6, Faz 1 ve 2).

## Clean-room notu (uygulamadan önce okuyun)

GPUSTRESS.md §0, uygulayanın başka GPU test araçlarının kaynağını okumamasını ister. Bu planı yazan oturum,
bu kuralı görmeden önce memtest_vulkan, gpu-burn, gpu-auto-optimizer ve ROCm Validation Suite'in bazı kaynak
dosyalarını okudu. Bu nedenle:

- Planın dayanağı olarak yalnızca makaleler, Vulkan standardı, çekirdek belgeleri ve bu deponun kodu
  gösterildi. O araçlardan kod, sabit ya da parametre alınmadı.
- Shader'ları **o kaynakları okumamış yeni bir oturum** yalnızca GPUSTRESS.md ve bu belgeyle yazmalı.
  Kuralı gevşetmek proje sahibinin kararıdır.

## 1. Mevcut durum

| Konu | Bugün | Değerlendirme |
|---|---|---|
| Cihaz seçimi | PCI adresiyle, asla "ilk cihaz" değil (`device.rs`) | Sağlam, korunmalı |
| VRAM desenleri | 5 desen, beklenen değer adresten hesaplanıyor (`vram.wgsl`) | Sağlam; kopya tutmuyor |
| Çökme kaydı | `running` kaydı, sonraki açılışta `crashed` olur (`gpustress.cpp`) | Sağlam |
| Hata enjeksiyonu | `fault-inject` özelliği ve lavapipe testi | Sağlam; her yeni teste uygulanmalı |
| `core` işlem karışımı | Kaynakta şerit başına 9 işlemin 1'i FMA, kalanı tamsayı, toplama, çarpma ve dönüşüm (`core.wgsl`) | Güç yükü için zayıf aday |
| `core` güç profili | Belleğe yalnızca sonda yazıyor, içeride bekleme yok | Gerilim düşümünü zorlamıyor (B1) |
| `core` referansı | GPU'nun kendi ilk iki çalıştırması | İkisinde de aynı çıkan hata görülmez |
| Gönderim | Her dispatch'ten sonra fence beklenir (`ctx.rs` `submit`) | İşler arasında boşluk; VRAM'de önemli (aşağıda) |
| VRAM hızı | `bytes_checked` var, GB/s yok | Gizli hata belirtisi kaçıyor |
| Ölçümler | Yalnızca NVML; yalnızca çekirdek saati (`gpustressbox.cpp` `clock(0)`) | AMD/Intel yok; VRAM testinde bellek saati bilinmiyor |
| Çekirdek olayları | `xid` ve `amdgpu` sayılıyor (`gpustress.cpp` `isGpuFault`) | Intel kilitlenmesi `igpu` türüyle geliyor (`eventinfo.cpp`), sayılmıyor |

**VRAM boşluğu, hesap (ölçüm değil):** 256 MiB'lik bir parça 500 GB/s hızda yaklaşık 0,54 ms sürer. Gönderip
fence bekleme turu 0,1 ms ise zamanın yaklaşık %16'sı boş geçer. Gerçek değer A1 ile ölçülmelidir.

**Taban çizgisi:** `experimental` 8180a0e5 üzerinde `cargo test --release -p centurion-gpustress`, lavapipe
ile 7/7 geçti; `--features fault-inject` ile de 7/7 geçti. Gerçek GPU'da ölçüm yapılmadı.

## 2. Araştırma bulguları

| No | Bulgu | Kaynak | Bizim için sonucu |
|---|---|---|---|
| B1 | En düşük kararlı gerilimi (Vmin) belirleyen asıl etken di/dt düşümü. Büyük düşüm için iki koşul: duraklama ve duraklamanın çekirdekler arasında eşzamanlı olması. Bellek ağırlıklı programlar bunu sağlar; hesap ağırlıklılar ya sabit güç çeker ya da eşzamansız duraklar | Leng, MICRO 2015 (Fermi/Kepler ölçümü) | **K3** ayrı ve öncelikli bir test |
| B2 | Aynı çalışmada işler arası geçiş ve işin başlangıcı ana neden *değil*; etki işin içinden geliyor | Leng, MICRO 2015 | Yükü dışarıdan aç/kapa yapmak (**K4**) K3'ün yerini tutmaz |
| B3 | Güç ağında iki rezonans bölgesi: HPCA 2015 modelinde ~100 ve ~1 MHz, HPCA 2026 modelinde 35 ve 1,5 MHz. Rezonanstaki yük, olağan işlere göre 2 kata kadar büyük düşüm yaratıyor | Leng, HPCA 2015; Jiang, HPCA 2026 | K3'ün periyodu taranmalı; tek sabit değer karttan karta tutmaz |
| B4 | `OpFAdd`, `OpFSub`, `OpFMul` ve dönüşümler doğru yuvarlanır; sonuç tam temsil edilebiliyorsa aynen döner. `Fma` birleşik olmak zorunda değil, `x*y+z` kesinliğini devralır | Vulkan belirtimi, SPIR-V ortam eki | **K1**: tüm ara değerler 2^24'ü aşmazsa sonuç her uyumlu GPU'da aynıdır |
| B5 | ABFT sağlama toplamı, gerçek arızalı GPU'larda sessiz hataları güvenilir biçimde yakalayamadı; belirlenimci yeniden hesaplama kullanıldı | Ma ve ark., arXiv 2502.12340 | Sonuçlar kelime kelime karşılaştırılmaya devam etmeli |
| B6 | Sıcaklık 40 °C'den 70 °C'ye çıkınca Vmin yaklaşık 0,02 V yükseldi | Leng, MICRO 2015 | Isınmadan verilen "geçti" zayıf kanıt; sıcaklık kaydedilmeli |
| B7 | Tam yükte kart en yüksek saatinde değildir; hata %40-60 yükte çıkabilir | OCCT geliştiricisi (üretici iddiası) | **K4** ara yükleri de kapsamalı |
| B8 | Yazmaç işine önbellek ve bellek erişimi eklemek toplam gücü artırıyor; fazlası bekleme yaratıp düşürüyor | FIRESTARTER 2 (CPU ölçümü) | **K2** karışımı ayarlanabilir olmalı; GPU'da ölçülmeli |
| B9 | GDDR6'da veri yolu ters çevirme (DBI) ve CRC var | Micron TN-ED-03 | Tümü 0 / tümü 1 deseni hatta beklenen geçişi yaratmayabilir. CRC hatasında yeniden deneme yapıldığı ikincil kaynaklarda geçiyor, birincil kaynakla doğrulanamadı |
| B10 | Sürücü sınırları: amdgpu kuyruk zaman aşımı güncel belgede tüm kuyruklar için 2000 ms, 6.14 belgesinde compute için 60 000, diğerleri için 10 000 ms; Intel xe iş zaman aşımı 5000 ms, öncelik devri 640 ms | Linux çekirdek belgeleri ve Kconfig | Gönderim hedefi 100 ms kalmalı, üst sınır 500 ms'den 250 ms'ye inmeli |

## 3. K1 prototipinin sonucu

Her adımda 32 bitlik durumdan `a < 2^12`, `b < 2^12`, `c < 2^13` alınır, `f32` ile `a*b+c` hesaplanır.
En büyük değer `4095² + 8191 = 2^24` olduğundan çarpım da toplam da tamdır; FMA'nın birleşik olup olmaması
sonucu değiştirmez. Aynı değer shader içinde tamsayı birimiyle de hesaplanıp karşılaştırılır.

| Deney | Sonuç |
|---|---|
| CPU: tüm `a, b` çiftleri, 4 farklı `c`, birleşik ve ayrı işlem | 0 hata |
| lavapipe: 65 536 iş öğesi × 4096 adım (268 milyon) | Float/tamsayı uyuşmazlığı 0; yalnızca tamsayı kullanan CPU hesabından farklı kelime 0 |

Bu, yöntemin doğru olduğunu gösterir; **gerçek bir GPU'da hata yakalama gücünü göstermez**. Prototip depoya
eklenmedi.

## 4. Öneri tablosu

Emek: K = küçük, O = orta, B = büyük. Öncelik: P0 en yüksek.

### 4a. Test çekirdekleri

| No | Test | Neyi zorlar | Nasıl | Hatayı nasıl bulur | Kabul ölçütü | Emek | Öncelik |
|---|---|---|---|---|---|---|---|
| **K1** | Bilinen sonuç (`exact`) | f32 çarpma/toplama, tamsayı, dönüşüm yolları | Bölüm 3'teki adım, bağımlı zincir | Shader içinde float/tamsayı karşılaştırması; ayrıca CPU'da hesaplanan örnek öğeler. **Referans gerekmez** | lavapipe'da 0 hata; enjekte edilen tek bit bulunur; NVIDIA, AMD, Intel'de stokta 0 hata | K | **P0** |
| **K2** | Güç (`power`) | Sürekli güç, ısı, güç sınırındaki eğri noktası | Yazmaçlarda çok sayıda bağımsız f32 FMA zinciri; ayarlanabilir önbellek/VRAM okuma payı. Kısa taramayla en yüksek güç (ölçüm yoksa iş hızı) seçilir | GPU'da referansla kelime kelime (mevcut yöntem) | Aynı kartta ortalama güç, bugünkü `core`'dan yüksek; değilse eklenmez | O | P1 |
| **K3** | Gerilim düşümü (`droop`) | Ani akım değişimi, undervolt sınırı | İş içinde dönüşüm: yoğun hesap → son düzey önbellekten büyük tabloda bağımlı okumalar → `workgroupBarrier` → yeniden hesap. Hesap uzunluğu 16-8192 adım, okuma 1-8 arasında logaritmik taranır | Tablo tam periyotlu bir doğrusal eşlik üreteci olduğundan okuma zincirinin sonu CPU'da hesaplanabilir; hesap kısmı K1 adımı | Aynı eğride `core` geçerken K3'ün hata verdiği en az bir gerçek kart. Bulunamazsa süre payı düşürülür | O | **P0** |
| **K4** | Yük geçişi (`step`) | Saat/gerilim geçişleri, ara yük | Değişen iş büyüklüğü (%10-100) ve 1-200 ms rastgele boşluk; sabit tohum, yani tekrarlanabilir | Her parça K1 ile doğrulanır | Kaydedilen saat aralığı K2'ninkinden geniş | K | P1 |
| **K5** | Önbellek (`cache`) | Workgroup belleği, L1/L2 | Paylaşılan bellekte ve önbelleğe sığan tamponda adres desenli yaz/karıştır/oku | Değer adresten hesaplanır | lavapipe ve enjeksiyon testi | K | P2 |
| **K6** | Dallanma (`branch`) | Denetim akışı | Veriye bağlı dal ve döngü sayısı. B1 kaynağında dallanmalı programlar undervolt'ta sonuç hatasından çok çöküşe yatkın | CPU'da hesaplanabilen tamsayı sonuç; çöküş `running` kaydıyla | Enjeksiyon testi | K | P2 |
| **V1** | VRAM: tek geçişte denetle ve ters yaz | Bellek veri yolu, oku-yaz dönüşü | Kelimeyi oku, denetle, tersini yaz; sonraki geçişte ters yönden | Değer adresten hesaplanır | Geçiş başına süre bugünkünden kısa; enjeksiyon testi | O | P1 |
| **V2** | VRAM: dağınık erişim | Adres hatları, satır değişimi | Tüm alanı tam kapsayan eşlik üreteci sırasıyla | Aynı | Her kelimeye tam bir kez dokunduğu testle kanıtlanır | K | P2 |
| **V3** | VRAM: bekletme | Hücre tutma, yenileme | Doldur, K2 ile ısıtırken 30-60 s bekle, denetle | Aynı | Enjeksiyon testi | K | P2 |
| **V4** | Birleşik (`combo`) | Isınmış bellek, ortak güç bütçesi | VRAM dolu ve denetlenirken araya K2/K3 parçaları | İki yöntem birlikte | Bellek sıcaklığı ya da toplam güç yalnız VRAM testinden yüksek | O | P1 |
| **X1** | f16, int8, matris birimleri, f64 | Üreticiye özgü birimler | Yalnızca cihaz özelliği bildirirse; yoksa atlanır ve "sınanmadı" yazılır | Tam temsil edilebilen tamsayılarla K1 yöntemi | Desteklemeyen cihazda davranış değişmez | B | P3 |

### 4b. Altyapı

| No | İş | Gerekçe | Yapılacak | Kabul ölçütü | Emek | Öncelik |
|---|---|---|---|---|---|---|
| **A1** | Boşluksuz gönderim | İşler arasında GPU boş kalıyor | Sırada 2-3 gönderim, her birine ayrı sonuç tamponu; VRAM'de birçok parça tek gönderimde (hedef 50-100 ms). K4 bilerek boşluk bırakır | Zaman damgasıyla ölçülen doluluk %98 üstü | O | **P0** |
| **A2** | Olay sayımını cihaza bağlama | Intel kilitlenmesi sayılmıyor; `amdgpu` olayı ise hangi GPU test edilirse edilsin sayılıyor | `list` çıktısındaki `vendor_id` GUI'ye alınır; `igpu` yalnızca Intel, `amdgpu` yalnızca AMD, `xid` yalnızca NVIDIA testinde sayılır. `gpustress_test.cpp:66` bugün `igpu`'nun sayılmadığını bekliyor, bilerek değiştirilmeli | Üretici × olay türü tablosunun tamamı test edilir | K | **P0** |
| **A3** | Süre üst sınırı | xe öncelik devri 640 ms (B10) | Tek dispatch için kabul üst sınırı 500 → 250 ms | Kalibrasyon birim testi | K | **P0** |
| **A4** | AMD ve Intel ölçümü | B6; bugün yalnızca NVML | amdgpu: `power1_average` / `power1_input`, `freq1_input` (çekirdek), `freq2_input` (bellek), `gpu_busy_percent`. xe: `energy1_input` farkından güç, `act_freq`. i915: `rps_act_freq_mhz`. Olmayan alan boş kalır, uyuyan GPU okunmaz (`hwmonSafe`) | Sahte sysfs ağacıyla test | O | P1 |
| **A5** | Bellek saati | VRAM testinin hangi saatte yapıldığı bilinmiyor | NVML `clock(2)` ve A4; ayrı `mem_mhz` alanı (`mhz` çekirdek saati olarak kalır, planlayıcı onu okuyor) | Eski kayıtlar okunmaya devam eder | K | P1 |
| **A6** | VRAM hızı | B9: bellek saati artarken hız düşüyorsa gizli hata olabilir | `progress` / `end` satırına `gbps`; GUI aynı kartın önceki sonuçlarıyla karşılaştırır. **Uyarıdır, "kaldı" kararı vermez** | A1'den sonra art arda ölçümler %2 içinde | K | P1 |
| **A7** | Hata özeti | 200 satır sınırından sonra ayrıntı kayboluyor | Beklenen ^ okunan için 32 bitlik sayaç, tek bit oranı, adres aralığı | Bilinen enjeksiyonla doğrulanır | K | P2 |
| **A8** | Stok referansı | Kararsız kartta alınan referans hatalı olabilir | K2 için sabit tekrar sayısı ve tohum; stok eğride alınan özet, cihaz + sürücü + shader kimliğiyle saklanır | Kimlik değişince referans geçersiz sayılır | O | P2 |
| **A9** | Test sürümü | Eski, zayıf "geçti" yeni testle eşdeğer sayılmamalı | Kayda `suite` alanı ve test başına süre/hata; `uvevidence.cpp` eski kaydı daha zayıf kanıt sayar | Planlayıcı testleri | K | P1 |

## 5. Uyumluluk

`centurion-gpustress core --device <pci> --seconds <s>` iki yerden çağrılıyor: GUI ve root ile çalışan
`intel_uv_search.rs` (saniye değeri 5-600). Ayrıca `uvevidence.cpp` yalnızca `mode == "core"` kaydını kanıt
sayıyor. Bu yüzden:

- `core` ve `vram` komutları, çıkış kodları ve mevcut JSON alanları **aynen kalır**; yalnızca alan eklenir.
- Tek testi seçmek için `--load exact|power|droop|step|cache|branch|mix` eklenir. Varsayılan `mix`'tir;
  bugünkü çekirdek, K2 onun yerini alana kadar `--load classic` olarak kalır.
- `mix` dilimlere ayrılır: dilim süresi `min(15 s, süre / 4)`. Böylece 5 saniyelik arama adımı da her türü görür.

**Tarihsel, artık geçerli değil** (geçerli paylar bölüm 6, Faz 2 ölçümü):

| `core` profili | exact | power | droop | step |
|---|---|---|---|---|
| Hızlı (≤ 60 s) | %20 | %20 | %40 | %20 |
| Standart (10 dk) | %10 | %30 | %40 | %20 |
| Uzun (30-60 dk) | %10 | %35 | %35 | %20 |

Paylar başlangıç varsayımıdır; hangi testin gerçek kartlarda önce hata verdiği ölçülünce değiştirilmelidir.

## 6. Fazlar

| Faz | İçerik | Bitti sayılması için |
|---|---|---|
| 1. Temel | A1, A2, A3, K1 | Tüm testler ve enjeksiyon testleri geçer; en az bir gerçek GPU'da doluluk ölçülür |
| 2. Undervolt | K3, K4, `mix`, A9 | Bilinen kararsız bir eğride eski ve yeni `core`'un hata bulma süresi karşılaştırılır |
| 3. Güç ve bellek | K2, V1, V4, A4, A5, A6 | NVIDIA, AMD ve Intel'den en az birer ölçüm |
| 4. Kapsam | K5, K6, V2, V3, A7, A8, X1 | Her madde kendi ölçütüyle |

**Faz 1 ölçümü (2026-12-25):** NVIDIA GeForce RTX 5080 Laptop GPU, sürücü 621.73.07, stok eğri, test başına 120 s, sürüm
a863aa1 veya sonrası. Çekirdek günlüğünde GPU hatası yok.

| Test | Tur | Hata | `gpu_busy_pct` | `submit_ms_max` |
|---|---|---|---|---|
| `core --load classic` | 2008 | 0 | 99,98 | 70,3 |
| `core --load exact` | 1249 | 0 | 99,98 | 108,0 |
| `vram --percent 30` (4,19 GB) | 6499 | 0 | 99,98 | 91,4 |

VRAM turlarından hesaplanan ortalama yazma + okuma hızı yaklaşık 544 GB/s (beş desenin turu 12 geçiş). Aynı kartta VRAM %80 (stok)
ve undervolt eğrisinde `classic` ile `exact` (10'ar dakika) da hatasız geçti; bunlar kullanıcının bildirimidir, çıktıları
burada yok. AMD ve Intel'de ve kararsız olduğu bilinen bir eğride ölçüm yapılmadı; `exact` yükünün gerçek bir hatayı yakaladığı henüz görülmedi.

**Faz 2 durumu (2026-12-25):** K3 (`droop`), K4 (`step`), `mix` (varsayılan) ve A9 (`suite`, `loads`) yazıldı; `power` (K2) gelene kadar
payını `classic` alıyor.

**Faz 2 ölçümü (2026-12-26, abaecdd):** aynı kart ve sürücü. Kullanıcının çıktıları.

| Eğri | Test | Süre | Tur | Hata | İlk hata | `gpu_busy_pct` | `submit_ms_max` |
|---|---|---|---|---|---|---|---|
| belirtilmedi | `droop` | 120 s | 1473 | 0 | - | 99,97 | 121,3 |
| belirtilmedi | `step` | 120 s | 774 | 0 | - | - | 96,5 |
| belirtilmedi | `mix` | 120 s | 1255 | 0 | - | 99,97 | 114,1 |
| kararsız | `classic` | 600 s | 6027 | 278 | 10,1 s | 99,98 | 112,7 |
| kararsız | `mix` (ilk paylar) | 600 s | 7126 | 105 | 41,4 s | 99,95 | 1292,5 |

`mix` içindeki 105 hatanın tamamı `classic`te (178 s GPU süresi); `droop` 238 s, `exact` 59 s, `step` 34 s'de hata bulmadı. Sonuç:

- Faz 2 ölçütü (karşılaştırma) yapıldı ve yeni testler bu kartta **yarar göstermedi**; ilk paylarla `mix` eski testten geç buldu.
- K3'ün kendi ölçütü sağlanmadı. Bölüm 4'teki kural gereği payı düşürüldü: `classic` %60 (ve ilk sırada), `droop` %20, `exact` %10, `step` %10,
  her sürede aynı. Bölüm 5'teki tablo artık geçerli değil. Yeni paylar gerçek kartta henüz ölçülmedi.
- Olası neden (**doğrulanmadı**): `droop` ve `step`in hesap kısmı `exact` adımıdır; çoğu tamsayı işidir ve f32 sonuçları hep tam sayıdır. `classic`
  yoğun, yuvarlamalı FMA yapar. K3 yoğun hesapla (K2 ya da `classic` adımı) yeniden denenmeli.
- Tek bir kart ve eğridir; `droop`un başka yerde işe yaramayacağını göstermez. Aynı nedenle A9'un eski `classic` geçişlerini zayıf sayması da
  bu ölçümle desteklenmiyor.
- 1292,5 ms'lik gönderim 250 ms sınırının üstünde; nedeni bilinmiyor. `end` artık her yükün en uzun gönderimini ayrı yazıyor.
- Kararsız koşuda çekirdek +390 ile birlikte bellek ofseti de açıktı. `classic` hatalarının yazılan 200'ü 10-23 bit farklı, yan yana adres yok: hesap
  hatasına uyuyor, bellek hatasına değil. Ofsetleri ayıran test henüz yapılmadı.
- K4'ün ölçütü (kaydedilen saat aralığı) ölçülmedi.

**Faz 2 incelemesi (ChatGPT, 28b0b03, 2026-12-26):** 11 bulgu kodda doğrulandı ve düzeltildi, şunlar dışında: (a) A9 sıralaması süreye bakmıyor, uzun
eski `classic` kaydı kısa yeni `mix`in arkasında kalır; (b) salt `timeout` ve adresi olmayan çekirdek olayı hâlâ eğrinin aleyhine sayılıyor (bilerek: kararsız eğri
GPU'yu kilitleyebilir), planlayıcı artık başka nedenin de olabileceğini söylüyor; (c) gönderim başına tam kayıt yerine en uzun işin yükü ve aşaması
yazılıyor; (d) K3'ün yoğun FMA'lı deney profili yazılmadı. 1292,5 ms'nin nedeni hâlâ bilinmiyor.

Her faz, GPUSTRESS.md'nin ilgili bölümünü, TECHNICAL.md / HANDBOOK.md metnini ve `centurion_tr.ts`
çevirisini aynı değişiklikte günceller.

## 7. Şimdilik yapılmayacaklar

| Fikir | Neden |
|---|---|
| Grafik sahnesi | Bu aşamanın kapsamı dışında. Bedeli: rasterizer, ROP, doku ve RT birimleri sınanmaz; "geçti" metni bunu söylemeli |
| Yalnızca sağlama toplamıyla denetim | B5 |
| Rezonansı tutturduğunu iddia etmek | Kart başına gerilim ölçümü olmadan bilinemez; yalnızca tarama yapılır |
| Saat, eğri veya güç sınırı değiştirmek | Araç yalnızca yük bindirir (GPUSTRESS.md §0) |
| CUDA | Önce Vulkan; ileride isteğe bağlı ek |

## 8. Riskler ve açık sorular

- **Eski kanıt:** B1, B2 ve B6 Fermi/Kepler dönemine ait. Güncel kartlarda düşüm önleyici devreler sonucu
  değiştirebilir; K3'ün kabul ölçütü bu yüzden gerçek karttır.
- **Çöküş artabilir:** K3 ve K4 kararsız eğride makineyi kilitleyebilir. `running` kaydı bunu yakalar; GUI
  metni işi kaydetmeyi önermeli.
- **naga sürümü:** Kullanılan 22.1 `f16` desteklemiyor. 31.0.1'de `SHADER_FLOAT16` ve `COOPERATIVE_MATRIX`
  var, ama Rust 1.87 istiyor (crate bugün 1.77). Yalnızca X1 için gerekli.
- **Derleyici iyileştirmesi:** Sürücü K1'deki iki hesabı birleştirirse float/tamsayı karşılaştırması anlamsız
  kalabilir. CPU'da hesaplanan örnekler ortak
  hatayı bulur, ama doğru sonuç veren birleşik hesabı ayırt edemez. Bu yüzden her şeridin başlangıcı ayrı bir çalışma
  zamanı değerine bağlıdır; sürücünün makine kodu gerçek kartta ölçülmedi.
- **Karar verildi (2026-12-25):** Faz 1'i, o araçların kaynağını açmayan yeni bir oturum yazdı. Proje sahibi aynı gün sonraki
  işler için kaynak okumaya izin verdi; kod alınırsa ya da Rust'a taşınırsa o aracın lisansı ve atıf şartı yine geçerlidir.

## 9. Kaynaklar

- Leng ve ark., *Safe Limits on Voltage Reduction Efficiency in GPUs*, MICRO 2015: <https://www.cs.sjtu.edu.cn/~leng-jw/resources/Files/leng15micro-gpuvminexp.pdf>
- Leng ve ark., *GPU Voltage Noise*, HPCA 2015: <https://cs.sjtu.edu.cn/~leng-jw/resources/Files/lenghpca15-gpuvnoise.pdf>
- Jiang ve ark., *Exploration of LLM Workload Reliability based on di/dt Effects and Voltage Droops*, HPCA 2026: <https://utw10244.utweb.utexas.edu/pubs/jiang_hpca26.pdf>
- Ma ve ark., *Understanding Silent Data Corruption in LLM Training*: <https://arxiv.org/abs/2502.12340>
- *FIRESTARTER 2*: <https://arxiv.org/abs/2108.01470> (yalnızca arama özetinden)
- Vulkan belirtimi, SPIR-V ortam eki: <https://github.com/KhronosGroup/Vulkan-Docs/blob/main/appendices/spirvenv.adoc>
- amdgpu modül parametreleri: <https://docs.kernel.org/gpu/amdgpu/module-parameters.html>; ölçüm dosyaları: <https://docs.kernel.org/gpu/amdgpu/thermal.html>
- Intel xe varsayılanları: <https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/Kconfig.profile>
- Micron TN-ED-03 (GDDR6): <https://mouser.com/pdfDocs/tned03_gddr6-4.pdf>
- OCCT, uyarlanabilir GPU testi: <https://www.ocbase.com/news/occt-gpu-stress-testing-modern-adaptive-approach>

## K2/K3 ek tasarım düzeltmeleri

K2 ve Droop-FMA seçilebilir deney profilleri olarak uygulandı; otomatik güç birincisi seçimi ve donanım kabulü henüz yapılmadı. K2 taramasında aday başına 5 saniye yerleşme ve en az 30 saniye ölçüm, en az 20 geçerli güç örneği ve %80 kapsama kullan. Pencere ortalaması tüm ölçüm aralıklarından hesaplanır; eksik değer sıfır değildir. Adaylar ayrı koşularda ölçülür.

K3 karşılaştırması aynı başlangıç, çağrı sayısı ve toplam FMA adımına sahip üç varyant içermeli: yalnız hesap; aynı hesap + grup bariyeri + beklenen tablo hesabı; bunlara ek bağımlı maskeli tablo okumaları. Sağlıklı durumda okunan ile beklenen değerin XOR farkı sıfırdır. Farkı geri beslemeye kat, ilk uyuşmazlığı ayrıca kalıcı kaydet. Böylece hatasız hesap girdisi korunur. Gözlem tamponları ve referansları eşleştir, derleyicinin işlemleri kaldırmadığını doğrula. Bu tasarım yeni experimental.wgsl için geçerlidir; mevcut Exact tabanlı droop değiştirilmez. Yeni profiller varsayılan mix listesine kendiliğinden eklenmez.

**Uygulama:** power-1/2/4, power-mem64/256 ve droop-fma-control/barrier/fma ayrı yüklerdir. GUI seçim ve sonuç kaydı, CLI parametreleri ve tamamlanan iş sayaçları bulunur. Mix ağırlıkları ve suite 3 değişmedi. Gerçek kartta güç/gerilim kabulü, eşit iş şekliyle A/B/C karşılaştırması ve otomatik aday seçimi açık kalır.

**Yama incelenirken değiştirilenler (2026-12-26):** Her yükün en az bir kez çalışması, süre dolsa da korunur; yoksa Intel voltaj aramasının kısa testleri başarısız sayılırdı. Tek deney yükünün geçmesi planlayıcıda kanıt sayılmaz, hata bulması sayılır. Hiç eğri yazılmamış ya da yarım satır kalmış günlük, eğrinin değiştiği anlamına gelmez. Elle verilen `--rounds`, ölçülen süreye göre 250 ms sınırına sığıyorsa çalışır.

**Gerçek kart ölçümü (2026-12-26):** dokuz tekli yük ve karma test, GAMING eğrisi ile stok karşılaştırması: [GPUSTRESS_OLCUM_2026-12-26_TR.md](GPUSTRESS_OLCUM_2026-12-26_TR.md).

## A4–A7 ve A9 takip değişikliği

A4: AMD/Intel PCI'ye bağlı salt-okunur telemetri, etkin çalışma durumu kontrolü ve Intel enerji farkı; A5: ayrı bellek saat örnekleri; A6: tamamlanan mantıksal VRAM trafiği, aynı koşullara yakın geçmişle karşılaştırma ve yalnız uyarı; A7: örnek satır sınırından bağımsız tüm raporlanan hata sözcükleri için bit histogramı, tek bit oranına temel sayı ve adres sınırları. A9: eksik süre/kapsam/ölçüm içeren geçiş sadece geçmiş olarak görünür, daha düşük voltaj önerisini desteklemez. Kesin başarısızlıklar önceliklidir. Ölçütler GPUSTRESS.md'de; gerçek kart doğrulaması ve sonraki fazların yeni çekirdekleri açık kalır.


## V1 ve V4 takip uygulaması

V1: `vram --vram-profile invert` tek ilk doldurmadan sonra okuma + doğrulama + beklenen değerin tersini yazma işlemlerini birleştirir. Sonraki tur ters sırada doğrular; iki tam doğrulanmış tur olmadan geçiş verilmez. Eski beş desen varsayılan kalır.

V4: `combo-power` ve `combo-droop` hesap yükünün belleğini önce ayırır, kalan bütçede VRAM'i doldurur, aynı Vulkan kuyruğunda uçuşta iş bırakmadan FMA/parçalı VRAM işlerini dönüşümlü yürütür. Tam VRAM turu ve hesap turu olmadan geçiş yoktur. Eşzamanlı çalıştığı veya daha çok güç/ısı ürettiği iddia edilmez; gerçek kart kabul ölçümü açıktır. V1 hız karşılaştırması da gerçek kartta yapılacaktır.

**A4–A7/A9, V1, V4 yaması incelenirken değiştirilenler (2026-12-26):** i915 saat dosyaları PCI aygıtında değil DRM kart düğümündedir, oradan okunur. VRAM hız karşılaştırması eğri günlüğünün hiç olmamasını dışlama sebebi saymaz (`curve_unchanged` yeter). Aynı boyuttaki birkaç yavaş gönderim deney yükünü bir kez yarıya indirir ve sonraki ölçüm yeniden büyütebilir; önceden üst üste yarılanıp küçük kalıyordu (RTX 5080'de `power-4` 8,8 ms'ye düşmüştü).

## Kapsam takip paketi

V2 scattered ve V3 retention opt-in profilleri; K5 cache (4 KiB workgroup + 1 MiB storage) ve K6 branch (bounded branch, ayrı select kontrolü ve CPU örnekleri) opt-in yükleri. A8 ayrı, kullanıcı stok onayına dayanan sabit parametreli CLI capture/verify; tam çıktı ve kimlik saklanır, GUI referans yönetimi açık. K2-S geçmişteki eş koşullu iki tekrarın güvenli önerisi, otomatik tarama orkestrasyonu açık. X1 yalnız özellik sorgulama; özel shader/cihaz etkinleştirme ve toolchain kararı açık. K3-C gerçek kart eş iş/eş süre karşılaştırması ve bütün gerçek GPU kabul ölçümleri açık. Mix ve standart VRAM varsayılanları korunur.
