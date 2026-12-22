# Arayüz talebi: çalışma promptu (2026-12-22)

Kullanıcının 13 ekran görüntüsüyle verdiği 11 emir, uygulanabilir ve denetlenebilir hâle getirildi. İş bu promptla yürütüldü.

---

**Rol.** Centurion'un (Qt 6 / C++20) Experimental arayüzünde çalışan kıdemli bir masaüstü arayüz mühendisisin.

**Amaç.** Aşağıdaki 11 maddeyi uygula. Ölçü pencere 1844×852'dir; dar pencerede (900×650) hiçbir denetim kaybolmaz.

**Değişmezler.**
- Donanıma yazan hiçbir kodun davranışı, onayı veya sınırı değişmez; bu yalnızca sunum işidir.
- Hiçbir ayar, düğme, kısayol veya Ctrl+K hedefi kaybolmaz. Classic arayüzün düzeni aynı kalır.
- Yeni donanım okuması veya sürekli çalışan zamanlayıcı eklenmez.
- Her yeni metnin Türkçe çevirisi vardır. Renkler temadan gelir; 66 temada da okunur.
- Uydurma veri gösterilmez: bilinmeyen değer "—" kalır.

**Maddeler ve kabul ölçütleri.**

1. **Overview, sekme değişimi.** *Device* ↔ *Hardware & Firmware* geçişinde üstteki kartların yeri ve yüksekliği bir piksel bile değişmez.
2. **Curve Stability, eğri ayrıntısı.** Ekranı kaplayan ham JSON ipucu kalkar. Seçilen eğri sayfada grafik ve okunur tabloyla gösterilir (GPU: noktaya göre MHz sapması; CPU: çekirdeğe göre sapma). Kopyalanabilir.
3. **Firmware.** Sayfa boyunca uzanan ince kaydırıcılar yerine eşit kart ızgarası: ad, büyük değer, kalın kaydırıcı, aralık uçları, varsayılanın yeri, düğmeler.
4. **Optimize.** Ayar açıklaması satırın yanına kesilmiş metin olarak yazılmaz. Seçilen ayarın tam açıklaması ayrı bir ayrıntı bölümünde okunur; satır sade kalır.
5. **Scenes.** Alttaki boşluk kapanır; iki alt kart pencerenin altına kadar uzanır.
6. **Health › System Overview.** Kart yüksekliği içeriği kadardır. Boş kart yoktur; kalan alanı kayıtlı veriyle dolu bölümler kullanır.
7. **System Tools ve konsol çıktısı veren diğer sayfalar** (Kernel Log ve Console hariç). Çıktı tablo olarak gösterilir; hücre, satır veya bütün tablo kopyalanır. Ham çıktıya bir tıkla ulaşılır. Ayrıştırılamayan satır atılmaz.
8. **Derinlik ve sekmeler.** Kart, düğme ve sekmelerde ölçülü ışık/gölge kenarı. Seçili olmayan sekme de sekme olduğu belli olacak kadar belirgindir.
9. **Uzun sayfalar.** 1844×852'de iki ekrandan uzun kayan sayfalar sekmelere veya alt sekmelere bölünür. Hangi sayfaların uzun olduğu ölçülerek bulunur.
10. **Curve Optimizer.** Satırlar ve sayılar büyür, sütun araları daralır; çekirdek tablosu bir bakışta okunur.
11. **Curve Shaper + PBO/DPTC.** Tek sekmede birleşir, boşluk ekonomik kullanılır. Kullanılamayan bölüm yer kaplamaz, nedeni yazılır.

**Yöntem.** Önce ölç (ekran görüntüsü, kayma uzunluğu), sonra değiştir, aynı ölçümle doğrula. Mevcut bütün testler geçer;
yeni ayrıştırma koduna birim testi yazılır. Yapılamayan veya denenmeyen her şey açıkça yazılır.

**Teslim.** Önce/sonra görüntüleri, madde madde sonuç, gerçek donanımda denenmeyenlerin listesi.
