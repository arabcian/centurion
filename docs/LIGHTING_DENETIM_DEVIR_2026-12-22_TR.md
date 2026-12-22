# Lighting sayfası denetimi ve devir notu — 22 Aralık 2026

- **İncelenen kod:** `4f7bee6`, dal `claude/affectionate-rubin-hi88hq`
- **Durum:** 19 maddenin hepsi onaylandı ve düzeltildi (`claude/practical-clarke-7c720q`). Bilerek dışarıda kalanlar: klavyeyle tuş seçimi, X11 yakalama süresi, 10. ekran efekti, ölü kod. Klavyede denenmedi; "Donanım" kabulleri açık.
- **LT-17 kararı:** Kendiliğinden biten ekran yakalama yeniden başlatılmaz; kullanıcının paylaşımı kapatmasından ayırt edilemiyor. Ses kaynağı ve yeniden denenebilir portal hataları en çok üç kez denenir.
- **Kapsam:** Profil düzenleyici, Live effects, Resource Reactive, 4 bölgeli klavye, kilit/helper, tepsi ve sahne bağlantıları
- **Eş belge:** Efekt algoritması önerileri `docs/LIGHTING_EFEKT_ONERI_DEVIR_2026-12-22_TR.md` içinde
- **Tekrar çalıştırma:** `docs/qa/lighting-2026-12-22/run.sh` (yaklaşık 1 dakika; sahte helper kullanır, klavyeye dokunmaz). Çıktı: aynı klasörde `output.txt` (önce) ve `output-after.txt` (sonra)

Kanıt sütunu:
- **Çalıştırıldı:** hata, gerçek sınıflarla ve sahte helper ile görüldü.
- **Kod okuması:** akış kodda izlendi, çalıştırılmadı.
- **Donanım gerekli:** kesin sonuç için gerçek klavye lazım.

## 1. Özet

19 bulgu var: 2 yüksek, 8 orta, 9 düşük. Klavyeye geçersiz değer yazan bir yol bulunmadı; helper'ın sınır kontrolleri sağlam.

| No | Önem | Bulgu | Kanıt |
|---|---|---|---|
| LT-01 | Yüksek | Renk penceresi açıkken profil yenilenirse uygulama belleğin dışına yazar | Çalıştırıldı (ASan) |
| LT-02 | Yüksek | Uykudan dönünce canlı efektin sürmesi için hiçbir kod yok | Kod okuması; sonuç için donanım gerekli |
| LT-03 | Orta | Logo hızlı açılıp kapatılırsa klavye ilk seçimde kalır | Çalıştırıldı |
| LT-04 | Orta | "Tüm ışıklar" Static efektinin rengiyle boyamak diğer tuşları efektten çıkarır | Çalıştırıldı |
| LT-05 | Orta | Animasyonlu önizleme Rainbow wave'i ters yönde gösterir | Çalıştırıldı |
| LT-06 | Orta | Efekt iptal edilince durum satırı kırmızı ve eski metinle kalır | Çalıştırıldı |
| LT-07 | Orta | Chord garden, orta oktavda çalınmayan notaları yakar | Çalıştırıldı |
| LT-08 | Orta | Ses verisinin yaklaşık üçte biri hiç incelenmez; vuruşlar kaçar | Çalıştırıldı |
| LT-09 | Orta | Işık şeritleri (319 lambanın 217'si) önizlemede görünmez | Çalıştırıldı (yapay yerleşim) |
| LT-10 | Orta | Türkçe arayüzde sayfanın büyük kısmı İngilizce kalır | Betik + kod okuması |
| LT-11 | Düşük | Scene curtain rengi hedefe ulaşmaz | Çalıştırıldı |
| LT-12 | Düşük | Screen edge glow iki dengeli renk arasında titrer | Çalıştırıldı (zorlayıcı görüntü) |
| LT-13 | Düşük | Pencere küçültülünce Resource Reactive okumaya ve çizmeye devam eder | Kısmen çalıştırıldı |
| LT-14 | Düşük | Canlı önizlemede tuş harfleri hep US düzeninde | Kod okuması |
| LT-15 | Düşük | *Off* düğmesi ekran desteği kontrol edilirken kapalı | Çalıştırıldı |
| LT-16 | Düşük | *Rotate colors* beyaz vurguları boyar | Çalıştırıldı |
| LT-17 | Düşük | Ses veya ekran kaynağı bir kez koparsa efekt tamamen durur | Kod okuması |
| LT-18 | Düşük | Eski helper ile Resource Reactive tuş seçimleri yeniden açılışta kaybolur | Kod okuması |
| LT-19 | Düşük | Küçük metin ve kullanım sorunları (liste aşağıda) | Kod okuması |

## 2. Bulgular

### LT-01 — Renk penceresi açıkken bellek dışına yazma (Yüksek)

**Yer:** `gui/src/lightingtab.cpp:1345-1349`, aynı kalıp `:1363`

**Nasıl oluşuyor**
1. Düzenlenmemiş bir profilde üç renkli bir efektin son renk kutusuna basılır.
2. Kod renk sırasını pencere açılmadan önce kontrol eder.
3. Pencere açıkken profil yeniden okunur. Bunu Fn+Space bildirimi (`mainwindow.cpp`) veya bir sahne adımı (`scenes.cpp`) tetikler.
4. Klavyedeki profil bu arada değiştiyse efektin rengi daha az olabilir.
5. Pencere onaylanınca `e.colors[c] = n` artık olmayan sıraya yazar.

AddressSanitizer sonucu: `heap-buffer-overflow, WRITE of size 14`. Hata ayıklama derlemesinde uygulama `index out of range` ile kapanır.

**Olasılık:** Düşük. Yenileme yalnızca uygulanmamış değişiklik yokken olur ve profil içeriğinin gerçekten değişmesi gerekir. Yine de bellek bozulması olduğu için önce düzeltilmeli.

**İkinci etki:** Renk sayısı yeterliyse çökme olmaz, ama renk yanlış efekte yazılabilir. `+` düğmesinde de aynı durum var.

**Öneri:** Pencereden önce efektin kopyasını al. Dönüşte `current()` aynı satırı ve `work_[i]` aynı efekti göstermiyorsa değişikliği bırak, durum satırında bildir. `:1349` ve `:1363` için aynı kontrol kullanılmalı.

**Kabul:** `run.sh` içindeki `chip` durumu ASan hatası vermeden biter. Yeni profil değişmemiş olur.

### LT-02 — Uykudan dönüş ele alınmıyor (Yüksek, donanımla doğrulanmalı)

**Yer:** `gui/src/reactivelighting.cpp:215-241` (helper kapanışı), `:1053-1076` (aynı kareyi göndermeme); `crates/centurion-spectrum/src/lamparray.rs` (`set_autonomous(false)` yalnızca akış başında)

Lighting kodunda `PrepareForSleep` işleyen bir yer yok. Uykudan dönünce iki olası sonuç var:
- **Klavye USB'den düşer:** Helper hata verip kapanır. Efekt "The lighting helper disconnected." ile durur ve tekrar denenmez.
- **Klavye kendi moduna döner:** Gönderilen kareler etkisiz kalabilir. Ayrıca sabit görüntüde `frame == previousFrame_` olduğu için yeni kare hiç gönderilmez.

**Öneri:** logind `PrepareForSleep(false)` gelince çalışan akışı kapatıp aynı efektle yeniden başlat. Açılışta kullanılan sınırlı deneme mekanizması (`restoreAttempts_`) burada da kullanılabilir. Kilitliyken ek parola penceresi açılmamalı; `restoreStream_` yolu bunu zaten çözüyor.

**Kabul (donanım):** Audio reactive, Stained glass ve Resource Reactive açıkken uyku/uyanma. Her birinde efekt 10 saniye içinde geri gelir.

### LT-03 — Logo seçimi yarışı (Orta)

**Yer:** `gui/src/lightingtab.cpp:750`, `sendSet` `:1087-1116`

**Nasıl oluşuyor**
1. *Lid logo* işaretlenir, hemen ardından işaret kaldırılır.
2. İki ayrı helper aynı anda çalışır; sıra garantisi yoktur.
3. İlk istek daha geç biterse klavye "açık" kalır. Kutu da "açık"a geri döner.

Denemede ilk istek geciktirildi. Yazma sırası `False, True` oldu; kullanıcının son seçimi ise "kapalı"ydı.

**İkinci etki:** Logo yanıtı parlaklık değerini de taşır ve yeni parlaklığın üzerine eski değeri yazabilir. Parlaklık isteği sıraya alınmış, logo alınmamış.

**Öneri:** Parlaklıktaki "biri yolda, en yenisi beklemede" düzenini logo için de kullan. Bekleyen logo isteği varken yanıt kutuyu değiştirmesin.

**Kabul:** `run.sh logo` sonunda son yazma `False`, kutu boş.

### LT-04 — "Tüm ışıklar" efektiyle aynı renkte boyama (Orta)

**Yer:** `gui/src/lightingtab.cpp:1206-1240`

**Nasıl oluşuyor**
1. Profilde tüm ışıkları kapsayan (`0x65`) tek renkli bir Static efekt vardır.
2. Bir tuş seçilip aynı renkle *Paint selection* denir.
3. `moveKeys`, "tüm ışıklar" listesini açmak yerine boşaltır. Efekt 1 tuşa iner; altında başka efekt yoksa kalanlar söner.

*Use selection* aynı kodu kullanır. Orada efektin yalnızca seçime inmesi istenen davranış olabilir. Boyamada ise açıkça yanlıştır.

**Olasılık:** Uygulamanın kendisi Static için `0x65` yazmıyor. Bu profil başka bir programdan gelmiş olmalı.

**Öneri:** `paintSelection` içinde hedef efekt zaten tüm ışıkları kapsıyorsa listeyi `map_.unique()` ile aç, sonra seçimi taşı.

**Kabul:** `run.sh paint "Paint selection"` sonrasında efekt bütün ışıkları kapsar.

### LT-05 — Animasyonlu önizleme yönü (Orta)

**Yer:** `gui/src/lightingpreview.h:19-25`, `gui/src/lightingtab.cpp:1405-1435`

- Rainbow wave `faz + konum`, Colour wave `faz - konum` kullanır. Aynı yön kodunda iki efekt ters yöne gider.
- "Left → right" (kod 4) seçiliyken Rainbow wave önizlemesi sola kayar: aynı renk 0,50 konumundan 0,45'e geçer.
- Konum, tuşun ekrandaki yeri değil listedeki sırasıdır. Bu yüzden "yukarı/aşağı" ile "sola/sağa" ayrı görünmez.
- Renk listeli Smooth ve Colour change yumuşak geçmez, renkten renge atlar.

Klavyeye yazılan yön kodu doğru; yalnızca önizleme yanlış.

**Öneri:** `frame()` işlevine tuşun gerçek `x, y` değerini ver. Yöne göre tek konum hesapla ve iki dalgada da `faz - konum` kullan. Screw rainbow için merkez etrafındaki açıyı kullan. Renk listesinde iki komşu rengi karıştır.

**Kabul:** Dört yön ve iki dalga için tepe noktasının doğru yöne gittiğini ölçen birim testi. Gerçek yön kodları donanımda bir kez karşılaştırılmalı.

### LT-06 ve LT-15 — Takılı durum satırı ve kapalı *Off* (Orta / Düşük)

**Yer:** `gui/src/reactivelighting.cpp:691-726`, `:270-300`, `:360`, `:540`

**Durum A: efekt değiştirirken iptal**
1. Audio reactive çalışırken Resource Reactive başlatılır. Durum "Switching to Resource Reactive…" olur.
2. Eski helper kapanırken *Off* seçilir.
3. Bekleyen efekt silinir ama metin silinmez. Sonuç: kırmızı nokta ve "Off … · Switching to Resource Reactive…". Metin sonraki işleme kadar kalır.

**Durum B: ekran desteği kontrolü sırasında iptal (Wayland)**
1. İlk ekran efekti seçilir; "Checking screen capture support…" kırmızı noktayla görünür. Bu bir hata değildir.
2. Bu sürede sayfadaki *Off* kapalıdır ve seçilen kutu işaretli görünmez.
3. Tepsiden *Off* denirse metin kalıcı olur.

**Öneri:** `select(Off)` her durumda `status_` değerini temizleyip `changed` göndersin. `:540` ve kutu işareti `probeFor_` değerini de saysın. `:360` kontrol sürerken kırmızı yerine uyarı rengi kullansın.

**Kabul:** `run.sh` içindeki `status` ve `probe` durumlarında *Off* sonrası ayrıntı metni yok, nokta gri. Kontrol sırasında *Off* açık.

### LT-07 — Chord garden yanlış nota gösterir (Orta)

**Yer:** `gui/src/lightingframes.cpp:295-306`

1024 örneklik pencerede frekans adımı 46,9 Hz'dir. Orta oktavda komşu notalar arası yaklaşık 15-25 Hz'dir, bu yüzden akorun sesleri birbirine karışır.

| Çalınan | Beklenen | Yanan |
|---|---|---|
| C4 majör | C E G | E F F# B |
| F4 majör | F A C | C E F G# A B |
| G4 majör | G B D | C C# D G A# |
| C5 majör ve denenen üst akorlar | doğru | doğru |

Tek notada sonuç iyidir: C3-C7 arası 49 notanın 45'i doğru, en alttaki 4 nota hiç görünmüyor.

**Öneri:** Yalnızca bu efekt için son 4096 örneği (85 ms) tutan ayrı bir halka tampon kullan. Aynı tepe bulma yönteminin Python modelinde C3-C6 arası majör akorların tam doğru oranı 18/37'den 37/37'ye çıktı. Vuruşlar için kısa pencere kalmalı.

**Kabul:** `notes` çıktısında yukarıdaki yedi akorun hepsi tam doğru.

### LT-08 — Atlanan ses verisi (Orta)

**Yer:** `gui/src/reactivelighting.cpp:935-971`

Klavye yaklaşık 33 ms'de bir kare alır. Her karede yalnızca son 21 ms incelenir; aradaki 12 ms atılır.

- 4 ms'lik bir tıklama 32 farklı zamanlamanın 21'inde göründü.
- 120 BPM yapay parçada 40 vuruşun 32'si, 174 BPM'de 58 vuruşun 40'ı yakalandı.
- 174 BPM'de gerçek vuruş aralığı 6,9 tik iken tahmin 9,7 tik oldu.

Kaçan vuruşlarda algılama eşiğinin payı da olabilir; ikisi ayrı ölçülmedi.

**Öneri:** Son kareden beri gelen bütün örnekleri tut (en çok 100 ms). 512 örnek adımla birkaç pencere hesapla ve bant başına en yüksek değeri kullan.

**Kabul:** Tıklama 32/32 görünür. 90-174 BPM arasında vuruşların en az %95'i yakalanır, aralık hatası %3'ün altında kalır. GUI iş parçacığındaki ek süre kare başına 1 ms'nin altında.

### LT-09 — Işık şeritleri önizlemede yok (Orta)

**Yer:** `gui/src/lampcanvas.cpp:71-77`

16AFR10H'de 0-101 numaralı lambalar tuşlarda, 102-318 numaralı 217 lamba ön ve arka şeritlerdedir. Tuş kodu olmayan lambalar çizilmez. Sonuç:
- *Rear strip only* seçiliyken bile önizlemede şerit görünmez.
- Hiçbir lambanın tuş kodu yoksa yerleşim hiç çizilmez; "yerleşim daha sonra okunur" metni kalır.
- Resource Reactive'de şeritler gösterge olarak seçilemez; her zaman arka plan rengini alır.

**Öneri:** Tuş kodu 0 olan lambaları gerçek konumlarında ince çubuklar olarak çiz (düzenleyicide `bar` türü var). Şeritleri Resource Reactive'de seçilebilir yapmak ayrı bir özellik; kullanıcıya sorulmalı.

**Kabul:** Yapay 319 lambalık yerleşimde 102 tuş ve 217 şerit lambası çizilir. Gerçek konumlar donanımdan bir kez okunup karşılaştırılmalı.

### LT-10 — Eksik Türkçe (Orta)

`tr()` içindeki bütün metinlerin çevirisi var (8 dosya, 0 eksik). Sorun `tr()` kullanmayan metinlerde:
- `lightingtab.cpp`: yaklaşık 50 metin. Örnek satırlar: 268, 499-516, 564-581, 611-667, 696-705, 1108-1202, 1230-1244, 1343-1396
- `zone4tab.cpp`: 45-76, 105 ve durum metinleri
- `lighting.cpp`: efekt adları (biri dışında) ve helper hata metinleri

**Öneri:** Metinleri `tr()` içine al, `gui/i18n/centurion_tr.ts` dosyasına ekle. Testler ve otomasyon İngilizce metne bakıyorsa `objectName` kullan.

**Kabul:** Türkçe arayüzde üç bölümün ve 4 bölge sayfasının ekran görüntüsünde İngilizce metin kalmaz (efektlerin özel adları kararı hariç).

### LT-11 — Scene curtain renk sapması (Düşük)

**Yer:** `gui/src/lightingframes.cpp:499` (`mix`), `:848`

`mix` ondalığı atar. Renk her karede hedefe biraz yaklaştırıldığı için artan kanallar takılır. Denemede 20 saniye sonra renk `c71302`, hedef `d01c04` idi; azalan yönde tam ulaştı.

**Öneri:** `state.drapes` ondalıklı tutulsun. Yalnızca `mix` içinde yuvarlama yapmak yetmez; küçük adımlar yine takılır.

**Kabul:** Her iki yönde 5 saniye içinde fark en çok 1.

### LT-12 — Screen edge glow titremesi (Düşük)

**Yer:** `gui/src/lightingframes.cpp:729-790`

Bölgede iki renk eşit ağırlıktaysa baskın renk her karede değişebilir. Kırmızı/mavi dengeli ve hafif gürültülü yapay görüntüde 10 saniyede 145 renk atlaması ve 25 sahte dalga oluştu. Bu kasıtlı zor bir durum; normal videoda sıklığı ölçülmedi.

**Öneri:** Yeni renk, mevcut renkten en az %25 ağır basmadıkça değişmesin. Renge 120 ms yumuşatma ekle. Dalga yalnızca yumuşatılmış renk 48'den fazla değişince başlasın.

**Kabul:** Aynı görüntüde en çok 1 atlama, 0 dalga. Gerçek sahne kesiminde dalga en geç 150 ms içinde başlar.

### LT-13 — Küçültülmüş pencerede gereksiz iş (Düşük)

**Yer:** `gui/src/lightingsources.cpp:306-309`, `gui/src/resourcereactive.cpp:277-298`

Küçültülen pencere için Qt `isVisible()` doğru döner (denemede `isVisible=1`, `onscreen=0`). Bu sayfa açıkken pencere küçültülürse sensörler 0,5 saniyede bir okunur, önizleme 80 ms'de bir hazırlanır. Pil tüketimine etkisi ölçülmedi.

**Öneri:** İki yerde de `onscreen::visible()` ve `onscreen::whenShown()` kullan. Efekt klavyede çalışıyorsa okuma sürmeli; `demand()` bunu zaten sağlıyor.

**Kabul:** Efekt kapalı ve pencere küçükken 5 saniyede okuma sayısı 0. Pencere açılınca 1 saniye içinde yenilenir.

### LT-14 — US tuş harfleri (Düşük)

**Yer:** `gui/src/lampcanvas.cpp:41-68`

Profil düzenleyici etkin düzeni kullanır, canlı önizleme sabit US tablosu kullanır. Türkçe Q klavyede Ğ Ü Ş İ Ö Ç yerine `[ ] ; ' , .` görünür.

**Öneri:** HID kodunu evdev koduna çevirip `kblayout::legends()` kullan; bulunamazsa bugünkü tabloya dön.

**Kabul:** `CENTURION_XKB_LAYOUT=tr` ile altı harf doğru; düzen değişince önizleme yenilenir.

### LT-16 — Rotate colors beyazı boyar (Düşük)

**Yer:** `gui/src/lightingframes.cpp:81-90`

Dönüşüm doygunluğu en az 0,62 yapar. Beyaz ekran *Screen color sync* içinde renkli olur; Stereo wings ve Cross echo'nun beyaz vuruşları da renklenir. Seçenek varsayılan olarak açıktır. Panoramic compass'ta renk yönü anlatır; döndürme açıkken bu anlam kaybolur (kod okuması). Bir açıklama satırı bunu "nötr girdi de renk alsın" diye bilerek yaptığını söylüyor, bu yüzden bir karar gerekiyor.

**Öneri:** Parlak ve az doygun renkler beyaz kalsın. Ayrıntı efekt notunda, T-05.

### LT-17 — Kaynak kopunca kalıcı durma (Düşük)

**Yer:** `gui/src/reactivelighting.cpp:208-212`, `:1078-1114`

PipeWire yeniden başlarsa `parec` kapanır ve efekt "The audio monitor disconnected." ile durur. Deneme hakkı yalnızca açılışta verilir.

**Öneri:** Beklenmeyen kopmada 2, 5 ve 10 saniye sonra en çok üç deneme. Kullanıcı *Off* derse veya ekran paylaşımını reddederse deneme yok.

**Ayrıca denenmeli:** Varsayılan ses çıkışı değişince `@DEFAULT_MONITOR@` yeni çıkışı izliyor mu? Kodda bunu izleyen bir şey yok.

### LT-18 — Eski helper'da kaybolan tuşlar (Düşük)

**Yer:** `gui/src/resourcereactive.cpp:67-74`, `gui/src/lampcanvas.cpp:76`

Tuş kodu göndermeyen helper'da tuşlara eksi numara verilir (`-(lamba+1)`). Kayıt okunurken sıfırdan küçük değerler atılır; seçimler yeniden açılışta kaybolur.

**Öneri:** Yerleşimde tuş kodu yoksa eksi numaraları `-(lamba sayısı)` sınırına kadar kabul et. Güncel helper ile sorun olmadığı için son sıraya bırakılabilir.

### LT-19 — Küçük sorunlar (Düşük)

| Yer | Sorun | Öneri |
|---|---|---|
| `mainwindow.cpp:225, 251, 267` | Alt başlık kaldırılan "sensor columns" özelliğini anlatıyor | "Sound and screen effects" |
| `reactivelighting.cpp:544` | Efekt kutularının çoğunda açıklama yok | Her efekte bir cümlelik ipucu; metinler efekt notunda |
| Efekt galerisi | 10 ses efekti (5+5), 9 ekran efekti (5+4); son satır boşluklu | 10. ekran efekti (efekt notu, N-01) |
| `lightingtab.cpp`, `lampcanvas.cpp` | Hızlı sürüklemede aradaki tuşlar seçilmez | İki fare noktası arasındaki çizgiyi de tara |
| Tuş seçimi | Klavyeyle tuş seçilemez | Ok tuşu + boşluk; ayrı iş |
| `zone4tab.cpp:193` | Kayıt hatası bildirilmez | `sync()` ve `status()` kontrolü |
| `reactivelighting.cpp:1010` | X11'de tam ekran görüntüsü her karede GUI iş parçacığında alınır | Önce süreyi ölç; yalnızca X11'i etkiler |
| `lightingtab.h:154-155` | `phys_` ve `legends_` kullanılmıyor | Ölü kod; istenirse silinir |

## 3. Kontrol edilip sorun bulunmayan yerler

- Helper: değer sınırları, tek yazma kilidi, akış sonrası yetki bırakma, kare hızı sınırı
- Profil yazma: 960 bayt sınırı, 255 tuş sınırı, yarım yazma bildirimi, uygulanmamış değişiklik uyarısı
- Parlaklık sürgüsü: geç yanıt sürgüyü geri çekmiyor
- Kilit: kilitliyken yazma yapılamıyor; geç gelen izin eski isteği başlatmıyor
- Ekran izni: anahtar yalnızca kullanıcıya açık dosyada; ret sonrası tekrar sorulmuyor
- 4 bölge raporunun biçimi ve sınırları; 33 baytlık klavye Spectrum sanılmıyor
- NVML kapanışı, aynı renkleri birleştirme, tuş grubu dosyası okuma

## 4. Çalıştırılan testler

| Test | Sonuç |
|---|---|
| `centurion-lightingframes-test` (ASan/UBSan) | Geçti |
| `centurion-reactivelighting-test` (ASan/UBSan) | Geçti |
| `centurion-resourcereactive-test` (ASan/UBSan) | Geçti |
| `cargo test -p centurion-spectrum` | 21 geçti |
| `docs/qa/lighting-2026-12-22/run.sh` | Çalıştı. Bulguları gösterir; geçti/kaldı testi değildir |

Çalıştırılmayanlar: gerçek klavye, uyku/uyanma, gerçek ses ve ekran yakalama, Türkçe ve açık tema görünümü, tam CTest.
Denemelerdeki 319 lambalık yerleşimin sayıları gerçek, konumları varsayımdır.

## 5. Önerilen sıra

1. **LT-01**, sonra **LT-03 + LT-04** (aynı dosya, küçük değişiklikler).
2. **LT-06 + LT-15.**
3. **LT-02 + LT-17** (aynı yeniden başlatma kodu). Önce donanımda uyku davranışına bak.
4. **LT-08, LT-07, LT-11, LT-12.** Efekt önerilerinin temeli; efekt işine başlamadan yapılmalı.
5. **LT-09 + LT-14** (aynı çizim kodu), **LT-05**, **LT-10**.
6. **LT-13, LT-16, LT-18, LT-19.**

**Kullanıcı kararı gerekenler**
- LT-04: *Use selection* "tüm ışıklar" efektini yalnızca seçime mi indirsin? Öneri: evet, bugünkü gibi kalsın; yalnızca boyama düzelsin.
- LT-09: şeritler Resource Reactive'de seçilebilsin mi? Öneri: önce yalnızca önizleme.
- LT-10: efekt adları çevrilsin mi? Öneri: evet; canlı efekt adları zaten çevrili.
- LT-16: beyazlar beyaz mı kalsın? Öneri: evet.

## 6. Devralacak modele talimat

- Türkçe yanıt ver; kod, yorum ve commit İngilizce olsun.
- `4f7bee6` sonrası değişiklik varsa satır numaralarını yeniden bul.
- Her madde için kullanıcıdan ayrı **Yaz / Atla** onayı al. Bu rapor kod onayı değildir.
- Yalnızca ilgili satırları değiştir. Helper'daki sınır ve yetki kontrollerini gevşetme.
- Canlı efektleri asla klavyenin kalıcı profil belleğine yazarak yapma.
- Yeni görünen her metin için `gui/i18n/centurion_tr.ts` çevirisi ekle.
- Düzeltmeden önce ve sonra `run.sh` çalıştır. Kalıcı testleri `gui/tests/reactivelighting_test.cpp` ve `lightingframes_test.cpp` içine ekle.
