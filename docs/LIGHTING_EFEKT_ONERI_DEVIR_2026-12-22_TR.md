# Canlı RGB efektleri: inceleme, öneri ve devir tablosu — 22 Aralık 2026

- **İncelenen kod:** `4f7bee6`, `gui/src/lightingframes.cpp`, `gui/src/reactivelighting.cpp`
- **Durum:** Yalnızca plan. T-01, T-05 ve bölüm 5 hata düzeltmeleriyle yapıldı; gerisi onay bekliyor. Güncel ölçümler ve düzeltilen kabuller: `docs/LIGHTING_KALAN_ISLER_DEVIR_2026-12-22_TR.md`.
- **Kapsam:** 10 ses efekti, 9 ekran efekti, Resource Reactive ve önerilen 1 yeni efekt
- **Eş belge:** Hatalar (LT-01 … LT-19) `docs/LIGHTING_DENETIM_DEVIR_2026-12-22_TR.md` içinde
- **Görüntü:** `docs/qa/lighting-2026-12-22/effects-sheet.png`. Her satır bir efekt, soldan sağa altı ardışık an. Sıra, bölüm 2'deki tabloyla aynı.

Parametreler başlangıç değeridir. "Daha güzel" kararı gerçek klavyede, kullanıcıyla verilmelidir.
Görüntü ve sayılar yapay müzik (120 BPM), yapay sahne ve konumları varsayılan 319 lambalık yerleşimle üretildi.

## 1. Genel sonuç

1. **Üç ritim efekti birbirine benziyor.** Cross echo, Vinyl groove ve Pendulum vuruşlar arasında aynı mavi-mor dalgayı gösterir. Aynı "ribbon" ve "bed" katmanı efektin kendi şeklini örtüyor.
2. **Işık şeritleri tasarımda yok.** 319 lambanın 217'si ön ve arka şeritte. Bugün en yakın tuş sırasının uzantısı gibi davranıyorlar. Oysa odada en çok görünen ışık onlar.
3. **Vuruşlar kaçıyor.** 120 BPM'de 40 vuruşun 32'si yakalandı (LT-08). Ritim efektleri bu düzelmeden canlı hissettirmez.
4. **Üç ekran efekti çoğu zaman karanlık.** Lambaların %30 parlaklığın altında kalma oranı: Panoramic compass %100, Ink contour %86, Motion embers %76.
5. **Sahne kesimi bütün klavyeyi bir anda parlatabiliyor.** Motion embers'ta ortalama parlaklık tek karede 0,81 değişti. Göz rahatlığı için sınır gerekli.

En yüksek kazanç sırası: ortak altyapı (T-01 … T-04), sonra Pendulum, Vinyl groove, Cross echo, Panoramic compass.

## 2. Ölçümler

Parlaklık 0-1 arası (LED eğrisinden sonra). "Karanlık" 0,3'ün altındaki lamba oranı. "En büyük sıçrama" iki kare arasındaki ortalama değişimin en yükseği.

| Efekt | Tuş | Şerit | Karanlık | En büyük sıçrama | Görüntüden izlenim |
|---|---|---|---|---|---|
| Audio reactive | 0,49 | 0,48 | %47 | 0,22 | Okunaklı; tepe işaretleri alttaki renge karışıyor |
| Bass bloom | 0,80 | 0,78 | %0 | 0,29 | Parlak ama neredeyse hep dolu; "açılma" hissi az |
| Spiral rainbow | 0,54 | 0,54 | %16 | 0,32 | Güzel; bas halkaları aniden sıçratıyor |
| Sound loom | 0,59 | 0,60 | %13 | 0,12 | Üç kalın çizgi; dokuma hissi yok |
| Stereo wings | 0,63 | 0,59 | %26 | 0,47 | Dikdörtgen bloklar; kanat gibi değil |
| Cross echo | 0,60 | 0,55 | %2 | 0,33 | Vuruş anı güçlü, araları Pendulum ile aynı |
| Vinyl groove | 0,50 | 0,47 | %5 | 0,24 | Plak ve iğne seçilmiyor |
| Pendulum | 0,55 | 0,48 | %7 | 0,29 | Sarkaç yalnızca vuruş anında görünüyor |
| Chord garden | 0,68 | 0,72 | %4 | 0,26 | Saplar hep tam boy; çubuk gibi |
| Rhythm weave | 0,56 | 0,55 | %10 | 0,29 | Renkli ama durağan |
| Screen color sync | 0,73 | 0,74 | %0 | 0,09 | İyi |
| Screen edge glow | 0,58 | 0,55 | %11 | 0,11 | Dalga güzel; zemin düz |
| Motion embers | 0,36 | 0,20 | %76 | 0,81 | İzler güzel; sahne kesiminde bütün klavye parlıyor |
| Stained glass | 0,85 | 0,85 | %0 | 0,02 | Renkler çok iyi; kurşun çizgi yok, geçiş sert |
| Panoramic compass | 0,23 | 0,23 | %100 | 0,00 | Kamera dönmüyorsa neredeyse boş |
| Scene curtain | 0,70 | 0,70 | %0 | 0,18 | Kesimde çok iyi; aralarda hareketsiz |
| Ink contour | 0,43 | 0,10 | %86 | 0,01 | Şık; şeritler boş |
| Shadow theatre | 0,77 | 0,83 | %0 | 0,16 | En iyilerden; şeritler tek renk |
| Depth of field | 0,46 | 0,35 | %33 | 0,03 | İyi; odak geçişi fark edilmiyor |

## 3. Ortak altyapı önerileri

Büyüklük: **K** küçük (tek işlev), **O** orta (birkaç işlev ve test), **B** büyük (yeni durum veya veri yolu).

| No | Öncelik | Öneri | Başlangıç değerleri | Büyüklük / risk | Kabul |
|---|---|---|---|---|---|
| T-01 | 1 | Bütün ses verisini kullan (LT-08) | 512 örnek adım, bant başına en yüksek değer | O / orta: GUI süresi | 4 ms tıklama 32/32 görünür |
| T-02 | 1 | Vuruş takibi: spektral artış ve uyarlanan eşik. Sonraki vuruşu tahmin et, güven değeri tut | Yalnızca 35-175 Hz artışı; eşik = son 1,5 sn ortancası × 1,6; aralık 0,29-1,0 sn; üç kaçan vuruşta güven 0 | B / orta: yanlış tempo | 90-174 BPM'de en az %95 yakalama, yarım/çift tempo yok |
| T-03 | 1 | Şerit rolleri: her lamba `Tuş`, `Arka` veya `Ön` | Arka: `rearStripLamps()`. Ön: tuş kodu 0 ve bütün tuşların altında. Diğerleri tuş gibi | O / düşük | 319 lambalık testte 102 tuş, 217 şerit. Tuş kodu yoksa eski davranış |
| T-04 | 1 | Ortak katman azaltma: `ribbon` yalnızca Cross echo'da kalsın. `bed` vuruştan sonra yavaşça gelsin | `bed` çarpanı 0,6 → 0,25; vuruştan sonra 0,4 sn bastır | K / düşük | Aynı sesle üç efektin kareleri arası ortalama renk farkı en az iki katına çıkar |
| T-05 | 2 | Beyazı koruyan renk döndürme (LT-16) | `s < 0,30` ve `v > 0,75` ise olduğu gibi; araya yumuşak geçiş | K / düşük; varsayılan görünüm değişir | Beyaz ekran ve beyaz vuruşta doygunluk ≤ 0,15 |
| T-06 | 2 | Efektler arası yumuşak geçiş | Eski son kare ile yeni kare 300 ms karışır; yalnızca aynı ses/ekran kaynağında | K / düşük | Tek karede değişim, efektin kendi en büyük sıçramasını aşmaz |
| T-07 | 2 | Parlama sınırı: bütün klavye aynı anda parlıyorsa yükselişi yay | Ortalama artış kare başına en çok 0,25; saniyede en çok 3 tam klavye parlaması | O / orta: vuruşu yumuşatabilir | Yapay sahne kesiminde sıçrama ≤ 0,25. Küçük bölgeler etkilenmez |
| T-08 | 2 | Ekran renginde zaman yumuşatma ve kararlı renk seçimi (LT-12) | 120 ms; yeni renk %25 ağır basmalı; sahne kesiminde yumuşatma kapalı | O / düşük | LT-12 testi: en çok 1 atlama. Kesim tepkisi ≤ 150 ms |

**Şeritler için ortak dil (T-03 üzerine):**
- **Arka şerit** odaya vuran ışıktır: yavaş, geniş, düşük ayrıntılı.
- **Ön şerit** vuruşa cevap verir: ortadan iki yana giden kısa dalga veya parıltı.
- İki şerit tuşlardan en fazla %20 daha parlak olur, tuş harflerini bastırmaz.

## 4. Efekt başına öneriler ve devir tablosu

Ortak kural: her efekt sessizlikte ve durağan ekranda okunaklı bir zemin bırakır. Bütün hızlar saniyeye bağlıdır; kare hızına bağlı sabit kullanılmaz.

### Ses efektleri

| No | Efekt | Bugünkü algoritma | Zayıf yan | Önerilen değişiklik | 4 bölge | Büyüklük | Öncelik | Kabul |
|---|---|---|---|---|---|---|---|---|
| E-01 | Audio reactive | 16 bant çubuk, tepe işareti, dönen gökkuşağı | Tepe işareti çubuğun rengine eklendiği için kayboluyor; zemin sönük | Tepe işareti yerçekimiyle düşsün (ivme 2,2 /sn², vuruşta küçük sıçrama) ve altındaki rengi örtsün. Arka şerit 16 bandın yumuşak yansıması, ön şerit bas vuruşunda ortadan dalga | Aynı kalır | O | 2 | İşaret 1 sn içinde iner; işaretin rengi altındaki renkten en az 60 farklı |
| E-02 | Bass bloom | Merkezden sabit yarıçaplı parıltı, tizde kıvılcım | Neredeyse hep dolu | Her bas vuruşu yeni bir halka başlatsın: en çok 3 halka, 0,6 sn'de kenara ulaşsın, genişlik 0,18, sonda sönsün. Merkez çekirdeği nefes alsın. Halka kenara varınca şeritler 80 ms parlasın | Halka 2 orta bölgeden dışa atlar | O | 2 | Vuruştan 0,3 sn sonra parlak halka merkez dışında; halkalar arası karanlık payı ≥ %20 |
| E-03 | Spiral rainbow | İki kollu spiral, bas halka sıklığını anında değiştiriyor | Basta kenarlar sıçrıyor | Bas değeri 200 ms yumuşatılsın; dönüş hızına vuruşta kısa itme (+%60, 0,4 sn'de söner). Sessizlikte çok yavaş dönsün. Şeritler spiralin dış kolunu izlesin | Tek yönlü renk akışı | K | 3 | Bas darbesinde bir karede faz değişimi ≤ 0,05 tur |
| E-04 | Sound loom | Son 0,8 sn soldan sağa üç yatay çizgi | Dokuma görünmüyor; alttan üste düz | İplikler sin dalgasıyla birbirinin üstünden altından geçsin (genlik 0,16, dalga boyu 0,5 klavye). Kesişmede üstteki iplik parlak, alttaki %35. Geçmiş 1,6 sn'ye çıksın | Bugünkü gibi en güçlü iplik | O | 2 | Yatay bir kesitte en az 4 kesişme; tek renkte karışıp griye dönmez |
| E-05 | Stereo wings | Sol/sağ güç orta noktadan dışa | Blok gibi; tek karede 0,47 sıçrama | Kanat ucu yay-kütle modeliyle hareket etsin (doğal frekans 3 Hz, sönüm 0,55): vuruşta açılır, hafif sallanır, kapanır. Tüyler satıra göre eğik (0,22) ve 5 dişli. Arka şerit kanat ucunun devamı | Dört bölge aynı | O | 1 | Sıçrama ≤ 0,25; yalnız sol kanal çalarken sağ yarı zeminde |
| E-06 | Cross echo | Bas soldan sağa, trampet sağdan sola; çakışma beyaz | Vuruş arası kimliksiz | Dalganın arkasında 3 sönen yankı bırak (aralık 0,16, çarpan 0,55). Çarpışınca iki yana kıvılcım halkası (0,25 sn). Dalga kenara varınca arka şeritten geri dönsün. `ribbon` yalnızca bu efektte kalsın | Dalga bölge bölge | O | 1 | Bas + trampet testinde çakışma noktası ve 3 yankı ayrı tepe olarak ölçülür |
| E-07 | Vinyl groove | Kenarda dönen parlak uç | Plak görünmüyor | Sabit koyu plak: 3 eş merkezli oluk, parlaklık 0,10-0,18, tempoda yavaş dönen yansıma. Parlak iğne vuruşta öne atılsın, arkasında 0,35 turluk iz. Tizde küçük toz parıltıları. Şeritler plağın dış kenarı: tek nokta tur atar | Dört bölgede dönen nokta | O | 1 | Vuruş yokken plak görünür. 120 BPM'de iğne 2 sn'de 1 tur (sapma < %5) |
| E-08 | Pendulum | Vuruşta genliği yenilenen sinüs; yalnızca vuruşta parlak | Sarkaç kayboluyor | Sarkaç hep görünsün (taban parlaklık 0,35, vuruşta 1,0). Tahmin edilen vuruşta uçta olsun; hız uçlarda yavaş, ortada hızlı. Arkasında 5 karelik iz. Uçta ön şerit "tik" parlaması. Vuruş yoksa kendi hızında (60 BPM) sallansın | Bölgeler arası geçiş | O | 1 | 120 BPM'de uç noktası ile vuruş farkı ≤ 50 ms; hiçbir karede sarkaç kaybolmaz |
| E-09 | Chord garden | 12 nota sütunu, güç ×3 | Yanlış nota (LT-07); saplar hep tam boy | Önce LT-07. Sap boyu gücün kareköküyle, 0,25 sn büyüme ve 1,2 sn solma. Tepede 2 tuşluk çiçek (tamamlayan renk). Güçlü akorda komşu notalar aynı renk ailesine kaysın. Şeritler kök notanın rengi | Bölgede en güçlü nota | O | 2 | C4, F4, G4 akorları doğru. Güç 0,3 iken sap en çok yarı boy |
| E-10 | Rhythm weave | 16 adımlı ölçü, önceki ölçü soluk | Değişmeyen sütunlar | Adım sıralayıcı gibi göster: alt iki sıra bas, orta trampet, üst iki sıra tiz. Oynatma çizgisi hep görünsün. Vuran adım 2 tuşluk kare olarak sıçrayıp solsun. Dört ölçüde tekrar eden adımlar altın renge ısınsın | 4 bölge = 4 vuruş | B | 3 | Yapay 120 BPM parçada bas 1-2-3-4, trampet 2-4 doğru satırda |

### Ekran efektleri

| No | Efekt | Bugünkü algoritma | Zayıf yan | Önerilen değişiklik | 4 bölge | Büyüklük | Öncelik | Kabul |
|---|---|---|---|---|---|---|---|---|
| E-11 | Screen color sync | 8×4 renk ızgarası ve yerel örnek | Az; yalnız geçiş | T-08 yumuşatma. Şeritler ayrıntı yerine geniş bulanık renk (yatay pencere %25). Kesimde anında geçiş | Aynı | K | 3 | Kesimde ≤ 2 kare; durağan gürültüde değişim < 0,01 |
| E-12 | Screen edge glow | Ekranın alt kenarı arkadan öne akar; değişimde dalga | Zemin düz; titreme (LT-12) | LT-12. Dalga komşu sütunlara biraz gecikmeyle yayılsın (30 ms/sütun), kavisli görünsün. Dalga ön şeride varınca kısa parıltı | Bölge başına dalga | K | 2 | Tek sütun değişince dalga yay biçiminde; LT-12 kabulü |
| E-13 | Motion embers | Hareket ısısı, közden beyaza renk | Kesimde bütün klavye parlıyor; hareket yoksa karanlık | Isı yukarı taşınsın ve hafif dağılsın (1,2 satır/sn, yana ±0,3): alev gibi. Kesim algılanınca ısı bütün yerine %35 rastgele közde başlasın. Durağanlıkta 6-10 köz yavaş nefes alsın. Arka şerit sıcak parıltı | Isı bölgede, taşınma yok | O | 1 | Kesimde sıçrama ≤ 0,25. Durağan 10 sn'de en az 6 köz görünür |
| E-14 | Stained glass | 12×6 cam, tek renge kilitli | Renk geçişi sert; ızgara düz | Cam sınırları her sırada yarım cam kaysın. Sınırdaki tuşlar %45 parlaklıkta kurşun çizgi olsun. Renk değişimi 250 ms. Yavaş geçen güneş huzmesi (12 sn, +%20) | Dört cam | K | 2 | Kurşun çizgi tuş payı %15-30; harf okunabilirliği korunur (≥ 0,25) |
| E-15 | Panoramic compass | Bütün görüntü kayınca yönlü bantlar | Çoğu zaman boş | Zemin 0,075 yerine ekranın yumuşak rengi (0,30). Kayma durunca bantlar atalet ile 1,2 sn süzülsün. Pusula iğnesi arka şeritte yönü göstersin. Döndürme bu efektte kapalı olsun; renk yön demektir | Bant şerit boyunca | O | 1 | Kayma yokken karanlık payı < %30. Kaymada yön hatası ≤ 15° |
| E-16 | Scene curtain | Pileli kumaş; kesimde altın dikişle süpürme | Kesim dışında hareketsiz; renk sapması (LT-11) | LT-11. Pileler hafif rüzgârla sallansın (0,08 Hz, genlik 0,04; hareketli sahnede iki katı). Altın dikişin ardında 0,3 sn parıltı tozu. Şeritler perde eteği | Süpürme bölge bölge | K | 2 | Durağan ekranda kareler değişir ama sıçrama ≤ 0,02 |
| E-17 | Ink contour | Dikey camgöbeği, yatay pembe kenarlar | %86 karanlık; şeritler boş | Kenar değişince mürekkep 0,5 sn iz bıraksın ve hafif yayılsın. Zemin sahnenin soğuk tonu (0,18). Güçlü kenarda çift ton. Şeritler toplam yatay/dikey dengesini iki renkle göstersin | Bölge baskın yönü | O | 2 | Karanlık payı < %60; durağan kenar titremez |
| E-18 | Shadow theatre | Yerel pozlama, kenarda turkuaz | Az | Kenar ışığı hareket yönünde uzasın (en çok 2 tuş). Turkuaz kenarın gücü 150 ms yumuşasın. Arka şerit gökyüzü, ön şerit zemin rengi | Aynı | K | 3 | Yavaş kayan silüette kenar atlamaz |
| E-19 | Depth of field | En keskin yere odak, gerisi bulanık | Odak değişimi fark edilmiyor | Odak yayla gitsin, varınca bir kez hafif aşsın (0,45 sn). Yeni odakta genişleyen ince halka. Odak dışı parlak noktalar yumuşak bokeh. Şeritler bulanık arka plan | En keskin bölge parlak | O | 3 | Odak değişince halka bir kez görünür; dokulu durağan görüntüde odak gezmez |

### Resource Reactive ve yeni efekt

| No | Konu | Öneri | Büyüklük | Öncelik | Kabul |
|---|---|---|---|---|---|
| R-01 | Hızlı yükselen, yavaş inen gösterge | Uçtaki tuşun kısmi yanması zaten var. *Smooth* ayarında tek 1 sn sabiti yerine yükselişte 0,4 sn, düşüşte 1,2 sn | K | 2 | Ani yükselişin %63'ü 0,4 sn'de, düşüşün %63'ü 1,2 sn'de görünür |
| R-02 | Uyarı nefesi | Değer üst sınırı aşınca gösterge 0,5 Hz nefes alsın; %5 altına inince dursun. Yanıp sönme değil | K | 2 | Sınır çevresinde gidip gelme yok; parlaklık 0,6-1,0 arası |
| R-03 | Şeritler | Şeritler ayrı gösterge seçilebilsin (LT-09 kararı). Öneri: arka şerit CPU, ön şerit GPU sıcaklığı | O | 3 | Eski kayıtlar aynı görünür |
| N-01 | Yeni: **Rain glass** (Yağmur camı) | Ekran efekti. Damlalar arka şeritten başlar, ekrandaki yerel rengi alır, tuş sıralarından iz bırakarak iner, ön şeritte sıçrar. Hız ekrandaki harekete bağlı: 1,5-9 damla/sn, düşüş 0,5-0,9 sn, en çok 24 damla. Zemin sahne rengi 0,20. Galeriyi 5+5 dengeli yapar | O | 2 | Durağan ekranda sürekli damla; 4 bölgede damla yerine sırayla parlama; aynı tohumla aynı kareler |

## 5. Efekt ipuçları (kutuların açıklaması boş olanlar)

| Efekt | İngilizce | Türkçe |
|---|---|---|
| Audio reactive | Sixteen bars rise with the music. | On altı çubuk müzikle yükselir. |
| Bass bloom | Bass opens light from the center; treble adds sparks. | Bas, ışığı ortadan açar; tizler kıvılcım ekler. |
| Spiral rainbow | A rainbow spiral turns with the sound. | Gökkuşağı spirali sesle döner. |
| Sound loom | Bass, mids and treble travel as three threads. | Bas, orta ve tiz üç iplik gibi ilerler. |
| Stereo wings | The left and right channels open two wings. | Sol ve sağ kanal iki kanat açar. |
| Cross echo | Kick and snare waves meet in the middle. | Davul ve trampet dalgaları ortada buluşur. |
| Vinyl groove | A needle circles the keyboard on each beat. | İğne her vuruşta klavyenin çevresinde ilerler. |
| Pendulum | Light swings to the beat. | Işık ritimle sallanır. |
| Chord garden | Each note grows its own column. | Her nota kendi sütununu büyütür. |
| Rhythm weave | One measure of beats repeats across the keys. | Bir ölçülük ritim tuşlarda tekrar eder. |
| Screen color sync | The keys take the colors of the picture. | Tuşlar görüntünün renklerini alır. |
| Motion embers | Movement on the screen glows and cools. | Ekrandaki hareket köz gibi yanar ve soğur. |
| Stained glass | Screen colors become panes of glass. | Ekran renkleri vitray camlarına dönüşür. |
| Panoramic compass | Camera pans send colored bands across the keys. | Kamera dönüşleri tuşlardan renkli bantlar geçirir. |
| Ink contour | Edges in the picture are drawn in two inks. | Görüntüdeki kenarlar iki renk mürekkeple çizilir. |
| Depth of field | The sharpest part of the picture stays in focus. | Görüntünün en keskin yeri odakta kalır. |

Bu metinler bugünkü davranışı anlatır. Efekt değişirse metin de güncellenmeli.

## 6. Uygulama planı

| Aşama | İçerik | Bitti sayılır |
|---|---|---|
| 0 | Hata düzeltmeleri: LT-07, LT-08, LT-11, LT-12 | Hata notundaki kabuller geçer |
| 1 | T-02, T-03, T-04 ve testleri | Görünüm yalnız T-04 nedeniyle değişir; vuruş ölçümleri hedefte |
| 2 | Öncelik 1 efektler: E-05, E-06, E-07, E-08, E-13, E-15 | Kabuller geçer; kullanıcı klavyede önce/sonra bakar |
| 3 | T-05 … T-08, diğer öncelik 2 maddeler (R-01, R-02, N-01 dahil), ipuçları | Galeri 5+5; çeviriler tam |
| 4 | Öncelik 3 maddeler | Kullanıcı isterse |

Her efekt ayrı commit olmalı. Beğenilmeyen değişiklik tek başına geri alınabilsin.

**Kullanıcı kararı gerekenler**
1. Değişen efektler eskisinin yerine mi geçsin? Öneri: evet. Eski/yeni seçeneği eklemek kod ve arayüzü iki katına çıkarır.
2. *Rotate colors* varsayılanı ne olsun? Öneri: ekran efektlerinde kapalı, ses efektlerinde açık.
3. Yeni efekt Rain glass eklensin mi? Öneri: evet, ama 2. aşamadan sonra.
4. Önce hangi efektler? Öneri: Pendulum ve Vinyl groove; en büyük fark orada.

## 7. Teknik sınırlar

- Kare aralığı en az 32,2 ms (yaklaşık 30 kare/sn). Daha hızlı hareket görünmez.
- Kareler klavyenin kalıcı profil belleğine asla yazılmaz; yalnız canlı akış kullanılır.
- Efekt hesabı GUI iş parçacığında çalışır. Hedef: 319 lamba için kare başına 2 ms altı. Bugünkü süre ölçülmedi; önce ölç.
- Tahmini şerit konumu kullanma. Ön ve arka şerit ayrımı gerçek yerleşimle doğrulanmalı; ayırt edilemezse bugünkü davranış kalmalı.
- 4 bölgeli klavyede her efekt anlamlı kalmalı. Bugünkü testler bunu denetliyor; gevşetme.
- Rastgelelik lamba ve zaman numarasından üretilmeli (`sparkle` gibi). Böylece testler tekrarlanabilir olur.

## 8. Devralacak modele talimat

- Türkçe yanıt ver; kod, yorum ve commit İngilizce olsun.
- Her madde için kullanıcıdan ayrı **Yaz / Atla** onayı al. Bu belge kod onayı değildir.
- Değişiklikten önce ve sonra `docs/qa/lighting-2026-12-22/run.sh` çalıştır. `sheet.png` dosyalarını yan yana kullanıcıya göster.
- Kabul ölçütlerini `gui/tests/lightingframes_test.cpp` içine test olarak ekle. Bugünkü testlerden biri kasıtlı görünüm değişikliği yüzünden düşerse nedenini yaz; testi sessizce değiştirme.
- Yeni metinler için `gui/i18n/centurion_tr.ts` çevirisi ekle.
- Son kabul gerçek klavyede yapılır: aynı müzik parçası ve aynı video ile önce/sonra.
