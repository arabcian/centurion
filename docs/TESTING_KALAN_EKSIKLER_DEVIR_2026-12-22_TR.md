# Centurion · Health Center → Advanced → Testing · Devir

22 Aralık 2026 · Depo: `arabcian/centurion` · Plan: T01–T20 (`Centurion-Advanced-Testing-Plan-1e00bd7.md`, depoda yok; T01–T05 ölçütleri 22 Aralık'ta bu dosyayla karşılaştırıldı)

Bu rapor işi devralan modele yazıldı ve önceki konuşmayı görmediğini varsayar. Eksiklerin kodlanmadan önceki ayrıntılı hali bu dosyanın `4012bd0` sürümünde.

## 1. Kısa durum

- Eksik tablosundaki 18 satırın hepsi kodlandı. T01–T05 plan ölçütleriyle karşılaştırıldı, sonuç Bölüm 3.1'de.
- **Hiçbir madde gerçek Legion / NVIDIA donanımında denenmedi.** Hiçbirine "tamamlandı" deme.
- Arayüze Türkçe, 1765×765 sayfada örnek verilerle ekransız bakıldı: PCIe, NVMe, Güç Limiti, WMI ve gecikme penceresi. Canlı akışlar (düğmeye basıp gerçek okuma) denenmedi.

## 2. Kullanıcı tercihleri ve kurallar

- Yanıtlar Türkçe; kod, commit ve CHANGELOG İngilizce. Her yeni arayüz metninin `gui/i18n/centurion_tr.ts` içinde Türkçesi olmalı.
- En az kod, cerrahi değişiklik, varsayımı açık yazma. Birden fazla yorum varsa sor.
- Arayüzde simetri önce gelir. Olağan pencere yaklaşık 1844×852, sayfa yaklaşık 1765×765.
- Madde başına bir commit. Otomatik test, donanım sonucu ve açık kısıt ayrı yazılır.
- Kullanıcı istemeden PR yok. `main`'i ilerletmek onay ister; ilerlerse `experimental` aynı commit'e getirilir.

Değişmez davranışlar:

- Salt okunur deney ayar yazmaz, yük veya uyku başlatmaz, uyuyan dGPU'yu uyandırmaz.
- Okunamayan değer sıfır değildir. Zaman çakışması neden göstermez.
- PIN kilidi, yazma kilidi, sayfa gizleme ve geri alma davranışı korunur. Geciken yanıt yeni koşuya karışmaz (`lockEpoch_`, `samplingGeneration_`).
- Paylaşılan rapora UUID, seri numarası, serbest metin veya özel sahne adı girmez.

## 3. Bu turda kodlananlar

| Madde | Ne değişti | Commit |
|---|---|---|
| T16 | Geri alma sonucu tablosu (özgün, yazılan, şimdiki değer); NVIDIA için "yalnızca kayıtlı değer" | `6439711` |
| T07 | Seçili kip yanında çekirdeğin girdiği uyku durumu | `15edef5` |
| T03, E2 | Yeni değerde kalma süresi, eski değere dönüş, 5 ve 15 dakika; paylaşılan raporda sahneler `#1`, `#2` | `c752d4f` |
| T11, T12 | Çift farkları, "tutarsız" sonucu; gecikme listesi (tür, birim), A/B özet tablosu, az örnekte p95 uyarısı, hata artışı güç kazancıyla birlikte | `6a4fd10` |
| T13, T14 | Yük başlatmayan sıcaklık izleme, soğuma süresi, sabit referans; HCTM ve APST koşu karşılaştırması, uyarı ve kritik dakikaları | `94e6d27` |
| T09, T10 | Eylem başına pencereler, bildirim sırası, ortak kod; bildirimden durum değişimine geçen aralık | `7e32652` |
| T15, T17 | "Düzeni kaydet" ve "Tekrarla…"; CPU ve GPU gücü çizelgesi | `a43683c` |

| T02–T05 | Denetimde bulunan boşluklar: zaman çizelgesi ve koşullar tablosu, bitiş nedeni, 15 dakikaya kadar 2 saniyelik okuma, GPU tüketimi bulgusunun düzeltmesi | `317fcba` |

Kullanıcı kararları: T07 NVIDIA sekmesinde, T20 Güç Limiti Değişimi sekmesinde kalır. T11'de otomatik akış yeterli. T15 yalnızca Güç Limiti gözlemini kapsar. T17 için çizelge istendi.

### 3.1 T01–T05 denetimi

Koda ve model testlerine göre; donanım sonucu değildir.

| Madde | Ölçüt | Sonuç |
|---|---|---|
| T01 | 0/0 aralık değer sayılmaz; farklı iki kaynak birlikte görünür; kaynak değişimi sıçrama sayılmaz | Vardı. WMAE yalnızca başta ve sonda okunur, aradaki zamana yayılmaz |
| T02 | Hedef sabitken yalnızca tüketim artışı doğru tanımlanır | Düzeltildi: ilgisiz bir CPU limiti değişince bulgu kayboluyordu |
| T02 | Kullanım, sıcaklık ve kısıtlama nedeni ilgili noktada | Eklendi: zaman çizelgesinde ve çizelge ipucunda |
| T02 | Desteksiz alan boş; varsayılan gözlem dGPU'yu uyandırmaz | Vardı |
| T03 | Kısa sıçrama ve doğrulanmış değişim ayrımı, boşlukta zincirin kesilmesi | Vardı |
| T03 | 15 dakikaya kadar 2 saniye aralık; kullanıcı durdurması ile normal bitiş ayrı | Düzeltildi |
| T04 | Sahne, kısmi uygulama, oyun, Fn+Q, güç kaynağı, X3D ve EPP olayları, zaman belirsizliğiyle | Eklendi: önceden yalnızca bir limit değişiminin yanında görünüyordu |
| T04 | Aynı profilde sahne değişince ayrı bölüm; çakışma neden sayılmaz | Vardı |
| T05 | %80→%78 = 2 puan; 75,93→75,83 Wh = 0,10 Wh; kesinti, şarj ve eksik okuma ayrılır; önceki kayıp eklenmez; HC18'e geçiş | Vardı |
| T05 | Düşüş, limit ve güç kaynağı olaylarının yanında | Eklendi: zaman çizelgesinde |

## 4. Kalanlar ve açık düşünceler

| Konu | Durum | Öneri |
|---|---|---|
| T02 çizim | CPU ve GPU gücü çizilir. cTGP ve sürücü limiti ayrı çizgi değildir; tabloda ve çizelgede noktanın üstüne gelince yazar | Ayrı çizgi istenirse `LineChart` birden çok seri desteklemeli |
| T03 sürücü limiti | Sürücü limitinin tek okumalık sıçramaları "Kısa Değişimler"e yazılmaz (Dynamic Boost sürekli oynatır), yalnızca en düşük / en yüksek sütununda görünür | Donanımda gürültü azsa eklenebilir |
| T11 eşiği | "Tutarsız", iki çift ters yönde ve her biri iki bloğunun gürültüsünün 2 katından büyükse yazılır; eşik planda yok | Gerçek koşularda sık çıkarsa eşiği gözden geçir |
| T11 kayma | A-B-B-A boyunca hep aynı yönde değişen tüketim de "tutarsız" çıkar; rapor bunu açıklar | Pil tüketimi uzun süre kayıyorsa ilk bloktan önceki bekleme uzatılabilir |
| T11, T12 günlük | Bloklar ortalamayla özetlenir, gerekçesi tablo notunda | Medyana geçilirse kayda yöntem alanı ekle; yoksa eski kayıtlar karışır |
| T13 okuma maliyeti | Çekirdek her hwmon sıcaklık okumasında diske SMART sorgusu gönderir; 10 saniyelik izleme en derin uykuyu engelleyebilir | Boşta güç ölçümüyle aynı anda izleme yapma |
| T13 yük testi | Yük testinin yanındaki izleme HCTM / APST tablosuna girmez, çünkü SMART uçları yok | Karşılaştırma için önce "Sıcaklığı izle", sonra yük testi |
| T14 HCTM ve gecikme | Gecikme ölçülürken HCTM'nin aynı kaldığı denetlenmez, yalnızca APST ve açılış denetlenir | HCTM okuması parola yetkisi ister; gerekirse ölçüme ekle |
| T14 koşular | Yalnızca oturum boyunca bellekte (10 koşu), uygulama kapanınca silinir | Kullanıcı isterse kaydet |
| T10 aydınlatma | `platform::kbd_backlight` yalnızca tek renkli klavyelerde var; RGB modelde "gözlenmedi" çıkması beklenir | RGB için salt okunur, güvenilir kaynak bulunursa ekle |
| T10 okuma sıklığı | Profil 5 saniye boyunca yaklaşık 200 ms'de bir okunur | Donanımda sessiz pencerede fazladan WMI bildirimi doğuruyor mu bak |
| T07 günlüğü | Girilen kip `dmesg` üzerinden okunur; satır silinmişse "bilinmiyor" | Donanımda s2idle ve deep için birer kez dene |

## 5. Donanım isteyen işler

Bunları kod yazmadan yapabilecek tek yer kullanıcının Legion'ı. Adımlar Bölüm 7'de.

| Konu | Bilinmeyen | Sonuç farklı çıkarsa öneri |
|---|---|---|
| T18 | 100 dev/dk eşiği ve 3 okumalık boşta aralığı yeterli mi | Boştaki dalgalanma büyükse eşiği ölçülen aralığa göre belirle |
| T19 | Alarm biti okununca siliniyor; başka araçlar alarmı kaçırabilir | Rahatsız ederse alarmı yalnızca gözlemin başında ve sonunda oku |
| T20 | GPU yükü %50 eşiği ve 32 GT/s ×16 beklentisi doğru mu | Kısa yüklerde hız geç çıkıyorsa yükün ilk saniyelerini değerlendirme dışı bırak |
| T17 | 120 W ve 70 W limitleri doğru okunuyor mu | Farklıysa iki kaynağı birlikte göster, birini doğru sayma |
| T06, T07 | Sürücü yeniden yükleme ve gerçek uyku sonrası kayıtlar | Kayıt yoksa önce uyku kancasının kurulu olduğunu denetle |
| Güvenlik | Varsayılan gözlem uykudaki dGPU'yu uyandırıyor mu | Uyandırıyorsa **diğer işleri durdur ve önce bunu düzelt** |

## 6. Yeni maddelerin bilinen sınırları

| Madde | Sınır |
|---|---|
| T06 | Kayıt QSettings'te, geri alma günlüğü root dosyasında. İkisi ayrı tutuluyor, çünkü günlük değişiklik anındaki çalışan değeri saklamıyor. |
| T07 | Girilen kip çekirdek günlüğünden gelir; satır yoksa bilinmiyor. Xid / GSP araması uyanmadan sonra 300 saniyedir. Uyku kancası kurulu değilse kayıt oluşmaz. Otomatik uyku testi bekleyen işareti ileri iter. |
| T08 | En çok 40 dönem. Aralarında 300 saniyeden az olan satırlar tek olaydır. Ses işlevinin AER sayaçları dahil değildir. Olaylar kayıtlı günlükten gelir, Centurion çalışmıyorken eksik olabilir. |
| T17 | Yükü kullanıcı işaretler. Yanlış işaret yanlış evre demektir. |
| T18 | "Yükselme", boşta aralığının 100 dev/dk üstünde iki okumadır; 100 benim seçimim. Yükten önce en az 3 okuma gerekir. Çözünürlük 1, 5 ve 15 dakikalık gözlemde 2, daha uzununda 5 saniyedir. |
| T19 | `spd5118` sürücüsü alarm bitini okununca siliyor (güncel çekirdek kaynağında `spd5118_read_alarm()` ile doğrulandı). Gözlem ayar yazmaz, ama alarmı başka araçlardan önce tüketebilir. Bellek testinin okumaları (`dimmTemperatures()`) alarmlara dokunmaz. |
| T20 | Plan PCIe sekmesi diyor; yük evrelerini paylaştığı için Güç Limiti Değişimi sekmesinde. "Canlı GPU ölçümü" açık ve GPU uyanık olmalı. Karar için GPU yükü %50 ve üstünde 3 okuma gerekir. Hedef hız yalnızca gözlemin iki ucunda okunur. |

T18 ile birlikte `sysinfo.cpp` içindeki `read_fans()` da değişti: fan 0 dev/dk iken kaynak artık başka sürücüye geçmiyor. Bu ortak okuyucudur, Ana Sayfa da kullanır.

## 7. Donanım kabul listesi

Önce otomatik testleri geçen bir derleme kur. Her satırın sonucunu "geçti", "kaldı" veya "yeniden üretilemedi" diye yaz. BIOS, çekirdek ve sürücü sürümünü ekle.

| Madde | Adım | Beklenen |
|---|---|---|
| T06 | Bir seçeneği kaydet, yeniden başlatmadan oku; sonra yeniden başlatıp oku | Önce "bekliyor", sonra yüklendi. Başka kaynak aynı ayarı yazıyorsa görünür |
| T07 | Sonraki uykuyu işaretle, bilgisayarı kendin uyut, uyandır, yanıtla | Uyku kipi, uyanma, olay ve ekran sütunları ayrı dolar |
| T07 | İşaret beklerken otomatik uyku testini çalıştır | Otomatik uykular işareti tüketmez |
| T08 | Normal kullanımda iki farklı günde oku | Oran etkin saate göre; süre yoksa oran yok |
| T17 | 60 sn boşta, CPU yükü, sonra oyun; her geçişte evreyi seç | CPU gücü düşerse "limit değişti" denmez. 120 W ve 70 W doğru okunur |
| T04 | Limit değişmeyen bir gözlemde Fn+Q'ya bas, sonra sahne değiştir | İkisi de zaman çizelgesinde, sırayla |
| T18 | Aynı koşu, sonunda "Yük yok" ve birkaç dakika bekleme | Fan 1, 2 ve 4 birer kez; süreler kulakla uyumlu |
| T19 | Aynı koşu; ayrıca alarm 1 iken başlat | "Başlangıçta alarm var, okumalar sınırın altında" |
| T20 | Canlı GPU ölçümüyle boşta ve oyunda | Boşta 2,5 GT/s uyarı vermez. Yükte 32 GT/s ×16 beklenir. GPU ve ses tek bağlantı |
| T16 | Bir PCIe L1 durumunu ve bir NVIDIA seçeneğini değiştir, "Tümünü başlangıca döndür" | Her ayar tabloda; NVIDIA satırı "(kayıtlı)" |
| T07 | s2idle ve varsa deep ile birer uyku | Girilen kip sütunu çekirdek günlüğüyle aynı |
| T09, T10 | Sessiz kayıt; Fn+Q ve şarj aleti için ikişer kayıt | E7 "ortak"; profil değişimi için aralık yazılır |
| T13 | "Sıcaklığı izle", yük testi, soğuyana kadar bekleme | Bütün sensörler listelenir, 65261 °C görünmez, dönüş süresi yazılır |
| T14 | Aynı yükle iki izleme, arada yalnızca T1 değişsin | "yalnızca HCTM değişti" |
| T15 | Düzeni kaydet, profili değiştir, "Tekrarla…" | Farklı profil yazılır, kendiliğinden başlamaz |
| T17 | Canlı GPU açık ve kapalı birer gözlem | İki eşit çizelge; GPU yoksa tek geniş çizelge |
| Güvenlik | Hybrid kipte dGPU uykudayken gözlem başlat | `runtime_status` `suspended` kalır |
| Arayüz | Türkçe, olağan pencere boyutu | Kesilen metin veya bozuk hizalama yok |

## 8. Derleme, test ve kod haritası

```bash
cmake -S gui -B build -G Ninja -DCENTURION_BUILD_TESTS=ON
```

```bash
cmake --build build --parallel 4 --target centurion-testingmodel-test centurion-testingknobdialog-test centurion-hometab-test
```

```bash
QT_QPA_PLATFORM=offscreen ctest --test-dir build -R "health-testing|hometab" --output-on-failure
```

```bash
cargo test --locked -p centurion-helpers --lib testing
```

- Tam derleme uzun; tüm takımı CI çalıştırıyor. GUI işi yaklaşık 30 dakika.
- `gui/tests/translation_tr_test.py` yer tutucuları denetler. Türkçede `%50` yazma, "yüzde 50" yaz; test bunu yer tutucu sanıyor.
- Qt kodunda `Q_SIGNALS` ve `Q_EMIT` kullan.
- `.ts` dosyasında yalnızca kendi satırlarını değiştir.

| Dosya | İçerik |
|---|---|
| `gui/src/testingmodel.{h,cpp}` | Bütün raporlar, `LimitLog`, WMI, A/B, NVMe, NVIDIA; arayüzden bağımsız |
| `gui/src/testingsampler.{h,cpp}` | Canlı okumalar, NVML, GPU bağlantısı, uyku ve hata kanıtı |
| `gui/src/limitwatch.{h,cpp}` | Gözlem zamanlayıcısı ve olay kaynakları |
| `gui/src/testingpage.{h,cpp}` | Sekmeler, kilitler, QSettings kayıtları |
| `gui/src/testingexperiment.{h,cpp}` | Otomatik A-B-B-A |
| `gui/src/testingknobdialog.{h,cpp}` | Ayar düzenleyicisi ve geri alma |
| `gui/src/dimmtemperatures.h` | Bellek modülü okuması |
| `crates/centurion-helpers/src/testing_*.rs` | Ayar yazma, günlük, uyku, NVMe yükü |
| `gui/tests/testingmodel_test.cpp` | Model testleri; yeni senaryoyu buraya ekle |

**Alınan sonuçlar:** Yerel Debug derlemesinde 179 ctest testinin hepsi geçti; beşi `QT_QPA_PLATFORM=offscreen` ister, yoksa ekran bulamayıp düşer. CI'daki bütün Python testleri ve Rust `testing` testleri (30) geçti.
