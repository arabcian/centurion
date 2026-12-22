# Arayüz cilası: geliştirme planı ve sonucu (2026-12-22)

**İstek:** Experimental arayüz daha profesyonel, şık ve görünür olsun; donanımı daha az yorsun; tema sistemi gelişsin;
genel konsept bozulmasın.

**Korunan konsept:** soldaki menü, üst çubuk, kart düzeni ve palet mantığı aynı. Sayfa, özellik ve donanım işlemi
değişmedi. Classic arayüzde yalnızca vurgu rengi satırı, yeni temalar ve açık temalardaki ok/onay işareti düzeltmesi görünür.

## 1. Görünüm

| Sorun | Yapılan | Yer |
| --- | --- | --- |
| Düğme ve alanların alt kenarı koyu, kesik görünüyordu | Tek renk dolgu, dört yanda aynı ince çizgi | `theme.cpp` (Experimental bölümü) |
| Seçili sayfa işareti “(” biçimindeydi | Yuvarlak köşeli satır, ayrı vurgu çubuğu, vurgu renginde simge; Sağlık listesi de aynı | `experimentalui.h` |
| Menü altındaki kutular 22 px, kilit 32 px yüksekti | Kilit tek belirgin düğme; altındakiler sade satır | `theme.cpp` |
| Sekmeler kalın alt çizgiliydi | Sade, seçilisi hafif renkli sekmeler | `theme.cpp` |
| Canlı değerler büyük kutularda küçük kalıyordu | 10 pt → 12 pt | `theme.cpp` |
| Kaydırıcı düğmesi ovaldi | Tam daire | `theme.cpp` |
| Etkin güç profili renksizdi | Profilin kendi rengiyle aydınlanıyor | `hometab.cpp` |
| Üst çubuk düzdü | Sayfa başlığının altında sönümlenen vurgu çizgisi | `theme.cpp` |
| CPU Curve ve Scenes kartları diğer sayfalarla hizasızdı | Aynı kenar boşluğu | `ryzentab.cpp`, `scenestab.cpp` |
| Lighting’de *Effects* paneli kesik açılabiliyordu | Bölme oranı ilk dar yerleşimden kaydedilmiyor | `lightingtab.cpp` |

Menü, 1,5 ölçekte 1229×568’lik pencereye kaydırma çubuğu olmadan sığar.

## 2. Tema sistemi

- **Vurgu rengi:** her temayla kullanılabilir; sekiz hazır renk veya serbest seçim. Her temada bütün yüzeylerde en az
  4,5:1 karşıtlığa ulaşana kadar koyultulur ya da açılır. Paletin kendisi değişmez.
- **Üç yeni tema:** Praetorian (siyah–altın), Carbon (nötr gri–buz mavisi), Porcelain (açık, kobalt). Toplam 66.
- **Galeri:** her tema küçük bir Centurion penceresi olarak çizilir. Çizim yalnızca görünen kartlar için yapılır.
- **Canlı tema değişimi:** menü altı, kilit, marka ve tepsi simgeleri artık yeni renklere geçer.
- **Açık temalar:** oklar ve onay işareti artık okunur.

## 3. Verim

`callgrind` ile sayılan komutlar, 1844×852, Graphite, aynı sahte donanım (önce → sonra):

| İş | Önce | Sonra | Fark |
| --- | --- | --- | --- |
| Home yenilemesi ×10 | 207,0 M | 133,9 M | **−%35** |
| Home çizimi ×3 | 112,9 M | 112,2 M | −%1 |
| CPU Curve çizimi ×3 | 121,3 M | 113,3 M | −%7 |
| GPU Curve çizimi ×3 | 75,5 M | 71,7 M | −%5 |

- Asıl kazanç: yeni bir sensör değeri artık bütün sayfanın yeniden ölçülmesine yol açmıyor (`livetiles.cpp`).
- Sahne durumu zamanlayıcısı Home görünmezken tamamen durur; önce 3 saniyede bir boşuna uyanıyordu.
- Denenip bırakılan: kart geçişlerini (gradient) düz renge çevirmek. İki ölçüm turu birbiriyle çelişti (birinde daha hızlı,
  diğerinde daha yavaş); kazanç gösterilemediği için kartların görünümü korundu.
- Bilerek eklenmeyen: animasyon ve bulanıklık. İkisi de sürekli çizim ister.

Watt veya pil süresi ölçülmedi; sayılar gerçek dizüstünde değil, sanal makinede alındı.

## 4. Doğrulama

- Python testleri: 70/70 geçti.
- Ekran görüntüsü: açık ve koyu tema, Türkçe, 760×540, 1280×760, 1844×852 ve 1,5 ölçek. Classic GPU sayfası öncekiyle aynı.
- C++ testleri (ctest): 179/179 geçti; vurgu rengi için yeni test `theme_runtime_test.cpp` içinde.
- Denenmeyenler: gerçek donanım, KDE Wayland oturumu ve Qt 6.12 (burada Qt 6.4.2 kullanıldı).
