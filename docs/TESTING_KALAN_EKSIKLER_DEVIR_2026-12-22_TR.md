# Centurion · Health Center → Advanced → Testing · Kalan eksikler devri

22 Aralık 2026 · Depo: `arabcian/centurion` · İncelenen kod: `964ec6c` (dal `claude/quirky-meitner-zl5vxf`) · Plan: T01–T20 (`Centurion-Advanced-Testing-Plan-1e00bd7.md`, depoda yok, kullanıcıda)

Bu rapor işi devralan modele yazıldı ve önceki konuşmayı görmediğini varsayar. Satır numaraları `964ec6c` içindir; kod ilerlediyse işlev adıyla ara. Gereken kabul ölçütleri aşağıya yazıldı, plan dosyası olmadan da çalışabilirsin.

## 1. Kısa durum

- T06, T07, T08 ve T17–T20 kodlandı. T09–T16 `main`'de kısmen var; eksikleri Bölüm 4'te.
- **Hiçbir madde gerçek Legion / NVIDIA donanımında denenmedi.** Hiçbirine "tamamlandı" deme.
- İncelemede bir hata doğrulandı (E1, düzeltildi) ve bir gizlilik eksiği bulundu (E2, düzeltildi). İkisi de `main`'de önceden vardı.
- T01–T05 plana karşı sistemli denetlenmedi. Görülen farklar Bölüm 5'te.

| Commit | İçerik |
|---|---|
| `d1e9850` | T06 NVIDIA seçenek değişikliği takibi |
| `0a28172` | T07 kullanıcının sonraki uykusu |
| `33c2b79` | T08 GPU etkin saati başına hata |
| `c01225c` | T17 CPU ve karma yük evreleri |
| `e02930f` | T18 fan tepkisi |
| `2a38cdd` | T19 bellek modülü sıcaklığı ve alarmı |
| `74831e5` | T20 GPU bağlantısı yük altında |
| `964ec6c` | `main` (`c33ee36`) dala birleştirildi, çakışmasız |

**`main` durumu:** Yukarıdaki commit'ler ve E1 düzeltmesi (`0cd790b`) `934b394` ile `main` ve `experimental`'da. E2 düzeltmesi (`752365d`) için kullanıcı "CI geçince al" dedi; bu satır yazılırken CI sürüyordu. Alındı mı diye bak:

```bash
git fetch origin && git merge-base --is-ancestor 752365d origin/main && echo alinmis
```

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

## 3. Devir tablosu

Yalnızca açık işler, önerilen sırayla. Efor: K küçük, O orta, B büyük. Kabul ölçütü ve ayrıntı Bölüm 4'te. "Öneri" sütunundaki eşikler plandan değil, bu raporu yazandan gelir.

### 3.1 Kod işleri

| Sıra | Madde | Eksik | Çözüm önerisi | Dokunulacak yer | Bitti sayılması için test | Efor | Bağımlılık |
|---|---|---|---|---|---|---|---|
| 1 | T11 | Çelişen çiftlere "belirgin fark yok" deniyor; B₁−A₁ ve B₂−A₂ görünmüyor | İki farkı tabloya ekle. İşaretler ters ve ikisi de blok içi gürültüden büyükse "tutarsız" yaz | `abPower()`, `abReport()` | Ters büyük çiftler "tutarsız"; ters küçük çiftler "belirgin fark yok"; aynı yönlü çiftlerde sonuç değişmez | K | – |
| 2 | T11 | Bloklar medyan yerine ortalamayla özetleniyor | Ortalamayı koru, gerekçeyi tablo notuna yaz. Medyana geçilecekse günlük kaydına yöntem alanı ekle | `abPower()`, `abRecord()` | Eski kayıtlar yeni yöntemle aynı tekrarda sayılmaz | K | – |
| 3 | T16 | NVIDIA'da kayıt geri alınınca "özgün değer geri geldi" deniyor; çalışan modül eski değerde olabilir | NVIDIA için "Kayıtlı değer geri alındı, sürücü yeniden yüklenince geçerli olur" mesajı | `TestingKnobDialog::control()`, `TestingPage::restoreAll()` | NVIDIA ve diğer türlerde farklı mesaj; T06 satırı "bekliyor" kalır | K | – |
| 4 | T14 (ilk parça) | Uyarı ve kritik sıcaklık dakikaları raporda yok | Yardımcının zaten döndürdüğü iki sayaç için fark sütunu ekle | `nvmeThermal()` | Farklı disk, firmware veya açılışta fark yazılmaz | K | – |
| 5 | T16 | Özgün / istenen / okunan / son değer tablosu yok; PCIe'de birlikte dönen L1 durumları listelenmiyor | `restore()` her ayar için `{label, original, applied, live}` döndürsün, arayüz tabloyu göstersin | `testing_journal.rs`, `testing_knobs.rs` `control()`, diyalog | Dışarıdan değişen değer ezilmez ve tabloda görünür; biri hata verince diğerlerinin sonucu kaybolmaz | O | 3 |
| 6 | T09 | Bildirimler koda göre sıralı; eylem değişince pencereler siliniyor; ortak kod işaretlenmiyor | Pencereye eylem adı ve sıralı `{ms, olay}` listesi ekle; pencereleri eylem başına sakla; başka eylemde de görülen kodu "ortak" say ve aday yapma | `WmiWindow`, `wmiReport()`, `startWmi()`, `stopWmi()` | E3/E7 ile E5/E7/E9 örneğinde E7 ortak; boşluklu pencere kesin sonuç vermez | O | – |
| 7 | T10 | Bildirimden durum değişimine geçen süre yok; uyumsuz durumlar ayrılmıyor | Pencere boyunca profil ve güç kaynağını arka planda sık oku; süreyi iki okuma arası aralık olarak ver; "olay var, değişim yok" ve tersini ayrı bulgu yap | `beginWmiWindow()`, `stopWmi()`, `wmiReport()` | Dört durum: ikisi de var, yalnız olay, yalnız değişim, değişim olaydan önce | O | 6 |
| 8 | T10 | Klavye aydınlatması gözlenmiyor | Tek ve salt okunur güvenilir kaynak varsa ekle, yoksa "gözlenmedi" yaz | Örnekleyici | Kaynak yokken değişim iddiası çıkmaz | O | 7 |
| 9 | T13 | Referans her okumada değişiyor | "Referansı sabitle" düğmesi; ara okuma yalnızca karşılaştırır | `readNvme()`, `previousNvme_` | Üç ara okumadan sonra referans aynı | K | – |
| 10 | T13 | Soğuma eğrisi, 3 °C yakına dönüş, ek sensörler ve en düşük pay yok; kullanıcının kendi yükü izlenemiyor | Yük başlatmayan izleme; sıcaklığı hwmon etiketiyle oku, SMART / HCTM yalnızca başta ve sonda | `NvmeLoad` yanında yeni izleme, `nvmeLoad()` raporu | Dönüş süresi; "henüz dönmedi"; geçersiz üst sınır atılır; Composite eşiği ek sensöre uygulanmaz | O | 9 |
| 11 | T12 | Az örnekte p95 uyarısı yok | 20'den az okumada p95 yanına uyarı | `latency()`, `shownLatency()` | 4 ve 19 okumada uyarı var, 20'de yok | K | – |
| 12 | T12 | Ölçüm listesi, tür, birim ve örnek sayısı yok; güç, gecikme, AER ve askı oranı ayrı yerlerde | Sayı listesi yapıştırma, tür ve birim seçimi; A/B için tek özet tablosu | `LinkRun`, `pcieComparison()`, PCIe sekmesi | Ağ RTT'si ile disk gecikmesi karşılaştırılmaz; geçersiz satır sayısı yazılır; AER artışı güç kazancıyla aynı satırda | O | 11 |
| 13 | T14 | HCTM, APST, I/O hacmi ve gecikmeyi birleştiren rapor yok; diğer ayarın sabitliği denetlenmiyor | Sabit referans üzerine birleşik rapor; I/O için `/sys/block/<disk>/stat`; iki ayar değiştiyse yalnızca gözlem yaz | `nvmeThermal()` yanında yeni rapor | Sıfırlanan sayaç, farklı disk ve iki ayar birden değişme senaryoları | O | 4, 10, 12 |
| 14 | T15 | Kayıtlı tarif, "Tekrarla" ve ön koşul listesi yok | İlk sürüm yalnızca Power Limit Drift: süre, canlı GPU seçimi, profil, güç kaynağı, cihaz kimliği. Önce uyuşmayanları göster | `startWatch()`, QSettings | Farklı cihaz veya profil sessizce kabul edilmez; kayıtta komut veya ayar değeri yok | O | Karar 5 |
| 15 | T03 | Yeni değerde geçen süre ve eski değere dönüş ayrı gösterilmiyor | Değişim satırına "bu değerde kaldığı süre" ekle; uyku ve boşlukta süreyi kes | `LimitLog::report()` | 60→75→60 için süre; kesintide "en az" ifadesi | K | – |
| 16 | T01, T02, T04, T05 | Kabul ölçütlerine karşı tek tek denetlenmedi | Kod okumasıyla ölçüt başına var / eksik listesi çıkar, sonra ayrı madde aç | Yalnızca inceleme | Her ölçüt için dosya ve test adı | O | – |
| 17 | T07 | Gerçekten girilen uyku durumu değil, seçili kip kaydediliyor | Donanım uykusu payı zaten kaydediliyor. Girilen kipi çekirdek günlüğündeki `PM: suspend entry (…)` satırından al ve uykunun zamanıyla eşleştir; satır yoksa "bilinmiyor" | `sleepEvidence()`, `sleepResolve()` | Seçili ve girilen kip ayrı sütun; kanıt yoksa bilinmiyor | O | – |
| 18 | E2 | Paylaşılan metinde "Sahne Sahne 1 → Sahne 2" yazıyor | Yerine geçen adı olay satırında "#1", "#2" yap veya olay önekini kaldır | `LimitLog::report()` | Sözcük bir kez geçer | K | – |

### 3.2 Donanım isteyen işler

Bunları kod yazmadan yapabilecek tek yer kullanıcının Legion'ı. Adımlar Bölüm 7'de.

| Konu | Bilinmeyen | Sonuç farklı çıkarsa öneri |
|---|---|---|
| T18 | 100 dev/dk eşiği ve 3 okumalık boşta aralığı yeterli mi | Boştaki dalgalanma büyükse eşiği ölçülen aralığa göre belirle |
| T19 | Alarm biti okununca siliniyor; başka araçlar alarmı kaçırabilir | Rahatsız ederse alarmı yalnızca gözlemin başında ve sonunda oku |
| T20 | GPU yükü %50 eşiği ve 32 GT/s ×16 beklentisi doğru mu | Kısa yüklerde hız geç çıkıyorsa yükün ilk saniyelerini değerlendirme dışı bırak |
| T17 | 120 W ve 70 W limitleri doğru okunuyor mu | Farklıysa iki kaynağı birlikte göster, birini doğru sayma |
| T06, T07 | Sürücü yeniden yükleme ve gerçek uyku sonrası kayıtlar | Kayıt yoksa önce uyku kancasının kurulu olduğunu denetle |
| Güvenlik | Varsayılan gözlem uykudaki dGPU'yu uyandırıyor mu | Uyandırıyorsa **diğer işleri durdur ve önce bunu düzelt** |

### 3.3 Kullanıcı kararları

| No | Soru | Öneri |
|---|---|---|
| 1 | T07 hangi sekmede olsun? | NVIDIA'da kalsın; plan da orayı söylüyor |
| 2 | T11'de otomatik süreli yazma yeterli mi? | Yeterli; onay, parola ve kendiliğinden geri dönüş var |
| 3 | T20 hangi sekmede olsun? | Güç Limiti Değişimi'nde kalsın; aynı yük evrelerini kullanıyor |
| 4 | T17 için çizelge gerekli mi? | Önce donanımda tabloyu dene, yetmezse çizelge ekle |
| 5 | T15 ilk sürümü yalnızca Power Limit Drift olsun mu? | Evet; kapsamı küçük tutar |

## 4. Eksikler

### E1 · Uyku veya ölçüm kaybı doğrulama zincirini kesmiyor (T03) · düzeltildi

**Bu raporu güncelleyen commit'te düzeltildi.** Uyku, 12 saniyeyi aşan boşluk veya okunamayan değer artık bekleyen değeri düşürür; model testi var. Donanımda denenmedi. Aşağısı düzeltmeden önceki durumu anlatır.

- **Beklenen:** Yeni limit değerini iki ardışık okuma doğrular. Aradaki kayıp veya uyku zinciri keser.
- **Bugün:** `LimitLog::add()` (`gui/src/testingmodel.cpp:1506`) `pending_` kaydını zamana veya uykuya bakmadan ikinci örnekle eşleştiriyor.
- **Kanıt:** PL1 60, 60, 75 W okunup bir saatlik uykudan sonra yeniden 75 W okununca `changes()` 1 döndü. Küçük bir deneme programıyla çalıştırıldı.
- **Yapılacak:** Aynı işlev, T18 için `MaxGapMs` ve `suspendNs` ile bir `steady` koşulu hesaplıyor (`trackFans` çağrısı). Bunu yerel değişkene al; süreklilik yoksa `pending_` kayıtlarını doğrulama sayma.
- **Dikkat:** Uykudan sonraki ilk okuma yeni bir bekleyen değer olmalı, değişim kaybolmamalı. Tek okuma olarak kalan eski değer `brief_` listesine düşmemeli.
- **Test:** Yukarıdaki senaryo değişim üretmez; uykudan sonra iki kez 75 W okunursa bir değişim üretir. 12 saniyeyi aşan boşluk için aynısı.

### E2 · Sahne adları rapora giriyor · düzeltildi

**Bu satırı ekleyen commit'te düzeltildi.** Ekranda ad tırnak içinde görünür. Dışa aktarma ve yerel geçmiş `Report::privateNames` ile "Sahne 1", "Sahne 2" yazar; numara yalnızca o rapor içinde geçerlidir. Aşağısı önceki durumu anlatır.

- **Bugün:** `conditionText()` sahne adını olduğu gibi döndürüyor. Ad, "Profile, Power Source and Scene" tablosunda ve "Scene A → B" olaylarında görünüyor. `diag::redactPrivateText()` (`gui/src/diagreport.cpp:108`) içinde sahne adı için kural yok. Sonuç kod okumasına dayanıyor, dışa aktarma ekranında denenmedi.
- **Yapılacak:** Ekranda ad kalsın, paylaşılan metinde "Scene 1", "Scene 2" gibi sıra adı kullanılsın. Ortak dışa aktarmaya dokunmadan önce yaklaşımı kullanıcıya sor.
- **Test:** Özel sahne adı dışa aktarılan metinde geçmez; iki farklı sahne ayırt edilebilir kalır.

### T09 · WMI olay dizisi ve ortak kodlar

**Kabul ölçütü:** Fn+Q dizisi E3/E7, adaptör dizisi E5/E7/E9 ise E7 iki eylem için de ayırt edici sayılmaz. Veri kaybı olan pencere kesin sonuç üretmez.

**Var:** 5 saniyelik sessiz ve eylem pencereleri, boşluk sayacı, kod adları, ilk görülme zamanı.

**Eksik:**
- Bildirimler geliş sırasıyla değil, sınıf ve koda göre listeleniyor (`WmiWindow::counts` bir `QMap`). Yalnızca ilk görülme zamanı tutuluyor, E3 → E7 → E3 gibi bir dizi kayboluyor.
- Eylem seçimi değişince pencereler siliniyor (`gui/src/testingpage.cpp:253`, `actionWindows_.clear()`). Bu yüzden iki eylem hiç karşılaştırılamıyor.
- `wmiReport()` tek eylem adı alıyor; ortak kod kavramı yok.

**Yapılacak:** `WmiWindow` içine eylem adını ve sıralı `{ms, olay}` listesini ekle. Pencereleri eylem başına sakla, seçim değişince silme. Yeni sessiz pencere veya envanter değişimi yine hepsini siler. Başka bir eylemin geçerli penceresinde de görülen kodu "Shared with …" diye değerlendir ve aday sayma.

**Dikkat:** Bugün toplam 6 pencere ve pencere başına 128 farklı olay sınırı var. Pencere sınırı eylem başına olmalı. Sıralı liste de sınırlanmalı; sınır aşılırsa boşluk sayılmalı.

**Test:** Yukarıdaki E3/E7 ve E5/E7/E9 örneği; boşluklu ikinci eylem penceresi; eylem değiştirip geri dönme.

### T10 · Bildirimden duruma geçiş

**Kabul ölçütü:** Pencere açılışından ilk bildirime geçen süre tuş gecikmesi diye sunulmaz. "Durum değişti, olay yok" ile "olay var, durum değişmedi" ayrılır.

**Var:** Profil ve güç kaynağı yalnızca pencerenin başında ve sonunda okunuyor (`beginWmiWindow()`, `stopWmi()`).

**Eksik:**
- İlk uygun bildirimden durum değişimine kadar geçen süre yok.
- İki uyumsuz durum için ayrı bulgu yok.
- Klavye aydınlatması gözlenmiyor.

**Yapılacak:** Önce Fn+Q ve adaptör. Pencere boyunca profil ve güç kaynağını kısa aralıklarla, arayüz iş parçacığının dışında oku. Sonucu "bildirimden 0,2 – 0,4 sn sonra" gibi iki okuma arası aralık olarak ver. Aydınlatmayı yalnızca salt okunur, tek bir güvenilir kaynak varsa ekle; yoksa "gözlenmedi" yaz.

**Test:** Olay ve değişim var; olay var, değişim yok; değişim var, olay yok; değişim olaydan önce.

### T11 · Ters sıra doğrulaması

**Kabul ölçütü:** İki çift ters yönde sonuç verirse "tutarsız" yazılır. Birden fazla ayar değiştiyse kazanım tek ayara bağlanmaz.

**Var:** Otomatik A-B-B-A (`gui/src/testingexperiment.cpp`), günlük, tekrar özeti, birden fazla PCIe değişikliği uyarısı.

**Eksik:**
- `abReport()` (`testingmodel.cpp:628`) çelişen çiftlerde "No clear difference" diyor. Yanlış kazanım iddiası çıkmıyor: çiftler ters yöndeyse fark, `abPower()` içindeki gürültüyü aşamaz. Yalnızca adı yanlış.
- B₁−A₁ ve B₂−A₂ gösterilmiyor.
- Bloklar medyanla değil ortalamayla özetleniyor (`abPower()`, satır 593).

**Yapılacak:** İki çift farkını tabloya ekle. Farkların işareti tersse ve her ikisi blok içi gürültüyü aşıyorsa "tutarsız" yaz; küçük ters farklar "belirgin fark yok" kalsın. Bu eşik benim önerim, planda yok.

**Dikkat:** Medyana geçiş `abRecord()` ile saklanan `a_w` / `b_w` değerlerinin anlamını değiştirir ve eski kayıtlarla karşılaştırmayı bozar. Ya ortalamayı koru ve gerekçesini yaz, ya da kayda yöntem alanı ekle. Otomatik akışı baştan yazma.

**Açık karar:** Plan "adımlar kendiliğinden ayar yazmaz" diyor. Mevcut akış kullanıcı onayı ve parolayla B'yi süreli yazıp geri alıyor.

### T12 · Güç ve gecikme dengesi

**Kabul ölçütü:** Ağ RTT'si ile disk gecikmesi eşleştirilmez. Az örnekte p95 uyarısı çıkar. Hata artışı güç kazancının arkasında gizlenmez.

**Var:** Kendi NVMe okuma gecikmesi (medyan / p95) ve yakalama başına elle girilen tek ms değeri (`LinkRun::latencyMs`). AER artışı ayrı tabloda.

**Eksik:**
- Ölçüm listesi içe alınamıyor.
- Elle girilen değerin türü, birimi ve örnek sayısı yok.
- `latency()` (satır 489) 4 okumayla p95 gösteriyor; bu, en büyük değerin kendisi. Uyarı yok.
- Askıda kalma (`suspended`) oranı, AER ve güç aynı satırda değil.

**Yapılacak:** Yapıştırılan veya dosyadan okunan sayı listesi; tür seçimi (disk okuma, ağ RTT, kare süresi, diğer) ve birim. Tür veya birim farklıysa karşılaştırma yapma. 20'den az örnekte p95 yanında uyarı göster (eşik benim önerim). A ve B için güç, gecikme, AER ve askı oranını tek tabloda ver.

**Dikkat:** Dosya yolu ve serbest metin rapora girmemeli. Satır ve dosya boyutu sınırı koy; geçersiz satırı sessizce atlama, sayısını yaz.

### T13 · NVMe ısınma ve soğuma eğrisi

**Kabul ölçütü:** Ara okuma referansı değiştirmez. Sensör türü eşleşmezse eğri ile SMART karşılaştırılmaz. Gözlem bitince hâlâ sıcaksa "henüz dönmedi" yazılır.

**Var:** Centurion'ın kendi okuma yükü, saniyelik Composite sıcaklık ve hız grafiği, başlangıç ve en yüksek sıcaklık (`nvmeLoad()`, satır 870).

**Eksik:**
- `readNvme()` (`testingpage.cpp`) her okumada `previousNvme_` değerini değiştiriyor; sabit referans yok.
- Yük bitince örnekleme duruyor. Soğuma eğrisi ve referansın 3 °C yakınına dönüş süresi yok.
- Kullanıcının kendi iş yükünü izleyen, yük başlatmayan bir gözlem yok.
- Ek sensör eğrileri (Sensor 1, 2) ve gözlem boyunca en düşük termal pay yok.

**Yapılacak:** "Referansı sabitle" ve yük başlatmayan izleme. Sıcaklığı hwmon'dan etiketiyle oku; SMART ve HCTM'yi yalnızca sınır noktalarında al. Composite eşiğini ek sensöre uygulama. 65.261,8 °C gibi geçersiz üst sınırları at.

**Dikkat:** Sık SMART sorgusu APST'yi ve boştan ilk erişimi etkiler. hwmon okumasının da denetleyiciye komut gönderip göndermediğini çekirdek kaynağından doğrula; bunu kontrol etmedim.

**Kullanıcının cihazı (arşivden, canlı ölçüm değil):** nvme0 Samsung MZVLC1T0HFLU, Composite 46,85 °C ve Sensor 1 67,85 °C. nvme1 Samsung PM9A1, 44,85 °C ve Sensor 2 52,85 °C.

### T14 · HCTM ve APST etkisi · yapılmadı

**Kabul ölçütü:** Farklı disk, firmware, açılış veya sıfırlanan sayaçta fark üretilmez. İki ayar birden değişirse yalnızca gözlem sunulur.

**Var:** Yeni T1/T2 geçişleri (`nvmeThermal()`), aynı açılış ve denetleyici koşuluyla. `health_nvme.rs:68` uyarı ve kritik sıcaklık dakikalarını (`warning_temp_minutes`, `critical_temp_minutes`) zaten döndürüyor.

**Eksik:**
- Uyarı ve kritik dakikaları Testing raporunda gösterilmiyor.
- APST toleransı, I/O hacmi, gecikme ve HCTM'yi birleştiren rapor yok.
- Deneyde diğer ayarın sabit kaldığı denetlenmiyor.

**Yapılacak:** İki dakika sütunu bağımsız ve küçük bir iş, önce o yapılabilir. Birleşik raporu T13'ün sabit referansı üzerine kur. I/O hacmi için yuvarlanmış `written_tb` yerine `/sys/block/<disk>/stat` gibi yüksek çözünürlüklü bir sayaç kullan ve onu aynı denetleyiciye eşle.

**Dikkat:** APST durumu okunmadıysa PS4'e girildiğini söyleme. HCTM desteği, T1/T2'nin etkin olduğunu göstermez.

### T15 · Deneyi tekrarla

**Kabul ölçütü:** Kayıt cihaz komutu, yazma izni veya uygulanabilir ayar içermez. Farklı cihaz veya güç profili sessizce kabul edilmez.

**Var:** A/B günlüğü (`testing-experiments.json`, son 200 koşu) ve aynı `key` değerini tekrar sayan `repeatFinding()` (satır 728). Çekirdek, BIOS veya sürücü değişimi belirtiliyor.

**Eksik:** Süre, ölçüm alanları, sabit koşullar ve adımlardan oluşan kayıtlı tarif yok. "Tekrarla" ve eksik ön koşul listesi yok. Günlük yalnızca A/B deneylerini kapsıyor.

**Yapılacak:** Önce kapsamı kullanıcıyla daralt. En küçük yararlı sürüm, Power Limit Drift için süre, canlı GPU seçimi, profil, güç kaynağı ve cihaz kimliği saklayan tek bir tariftir. "Tekrarla" önce uyuşmayan koşulları listeler, gözlemi yalnızca kullanıcı başlatır.

**Dikkat:** Günlükteki `key` alanı ayar değerlerini içeriyor. Onu tarif olarak yeniden kullanma.

### T16 · Geri alma doğrulaması

**Kabul ölçütü:** Değer dışarıdan değiştiyse geri alma engeli korunur. NVIDIA'da dosyadaki değerin geri alınması ile çalışan modülün değişmesi ayrı sonuçlardır.

**Var:** Root günlüğü (`crates/centurion-helpers/src/testing_journal.rs`). `put_back()` dışarıdan değişen değeri ezmiyor ve yazdıktan sonra okuyup doğruluyor.

**Eksik:**
- Özgün, istenen, okunan ve deney sonundaki değeri birlikte gösteren sonuç yok.
- `testing_restore` yanıtı yalnızca `{"ok": true}`; PCIe'de birlikte dönen L1 durumları listelenmiyor.
- NVIDIA'da da "The original value is back." ve "All original values are back." yazılıyor (`testingknobdialog.cpp:353`, `TestingPage::restoreAll()`). Oysa yalnızca kayıtlı ayar döner, çalışan modül yeniden yüklemeye kadar eski değerde kalabilir. T06 tablosu bunu doğru gösteriyor, mesaj göstermiyor.

**Yapılacak:** Önce NVIDIA mesajını ayır. Ardından `restore()` her ayar için `{label, original, applied, live}` döndürsün; diyalog ve toplu geri alma bunu tablo olarak göstersin.

**Dikkat:** `restore()` dışarıdan değişmiş ayarı günlükten siliyor (`foreign`). Son değer bilgisini silmeden önce yanıta koy. Bir ayar hata verse de diğerlerinin sonucu görünmeli.

## 5. T01–T05'te görülen farklar

Sistemli denetim değil, yalnızca çalışırken görülenler:

- T03: Süreler 1 / 30 / 60 dakika, planda 1 / 5 / 15.
- T03: Yeni değerde geçen süre ve eski değere dönüş ayrı alan olarak gösterilmiyor. Dönüş yalnızca ikinci bir değişim satırı olarak görünür.
- T02 ve T17: Seriler çizelge değil, tablo ve özet.

T01, T02, T04 ve T05 için kabul ölçütleri tek tek karşılaştırılmalı.

## 6. Yeni maddelerin bilinen sınırları

| Madde | Sınır |
|---|---|
| T06 | Kayıt QSettings'te, geri alma günlüğü root dosyasında. İkisi ayrı tutuluyor, çünkü günlük değişiklik anındaki çalışan değeri saklamıyor. |
| T07 | Uyku kipi, uyku başlarken seçili ayardır; gerçekten girilen durum kaydedilmiyor. Xid / GSP araması uyanmadan sonra 300 saniyedir. Uyku kancası kurulu değilse kayıt oluşmaz. Otomatik uyku testi bekleyen işareti ileri iter. |
| T08 | En çok 40 dönem. Aralarında 300 saniyeden az olan satırlar tek olaydır. Ses işlevinin AER sayaçları dahil değildir. Olaylar kayıtlı günlükten gelir, Centurion çalışmıyorken eksik olabilir. |
| T17 | Yükü kullanıcı işaretler. Yanlış işaret yanlış evre demektir. |
| T18 | "Yükselme", boşta aralığının 100 dev/dk üstünde iki okumadır; 100 benim seçimim. Yükten önce en az 3 okuma gerekir. Çözünürlük 1 dakikalık gözlemde 2, uzun gözlemde 5 saniyedir. |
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
| T18 | Aynı koşu, sonunda "Yük yok" ve birkaç dakika bekleme | Fan 1, 2 ve 4 birer kez; süreler kulakla uyumlu |
| T19 | Aynı koşu; ayrıca alarm 1 iken başlat | "Başlangıçta alarm var, okumalar sınırın altında" |
| T20 | Canlı GPU ölçümüyle boşta ve oyunda | Boşta 2,5 GT/s uyarı vermez. Yükte 32 GT/s ×16 beklenir. GPU ve ses tek bağlantı |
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

**Alınan sonuçlar:** `964ec6c` üzerinde model testi, diyalog testi ve Python testleri geçti. Rust `testing_knobs` testleri (7) birleştirmeden önce, T20 koduyla geçti. Türkçe NVIDIA ve Güç Limiti sekmelerine örnek verilerle, `main` birleştirilmeden önce bakıldı.

## 9. Kullanıcı kararı bekleyenler

Bölüm 3.3'teki tablo.
