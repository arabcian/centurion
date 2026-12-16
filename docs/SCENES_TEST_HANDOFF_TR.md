# Centurion Scenes test devri

16 Aralık 2026 · experimental · geliştirme tabanı `2b523b091daf9aeee8eddb7646cd3add8c793fb4`

**Durum — Bütün satırlar bekliyor. Derleme ve test çalıştırılmadı.** Testi devralan kişi uzak dalın güncel SHA’sını, dağıtım, Qt sürümü, oturum türü, model ve GPU bilgisini rapora yazsın. Her satıra geçti / kaldı / donanım bekliyor durumunu ve ilgili kanıtı eklesin. Önce yalıtılmış yapılandırma ve sahte yardımcılarla çalışılsın. Gerçek makinede kullanıcının ayarları yedeklensin. Hata senaryoları için donanımı aşırı ısıtma veya kararsız voltaj kullanma.

## Giriş noktaları

Scenes → Scene options… içindeki Card, Layers, Devices, Actions ve Adaptive sekmeleri taslağı değiştirir. OK sonrasında ana editörde Save gerekir. Health & conflicts… kayıtlı sahneleri okur. Preview etkin birleşimi gösterir. Execution Log işlem sırası, geri okuma ve kurtarma kanıtıdır. Otomasyon için Pause scenes kapalı olmalı.

| ID | Öncelik | Uygulama | Beklenen ve kaydedilecek kanıt |
| --- | --- | --- | --- |
| B01 | P0 | Temiz Qt 6 yapılandırması, normal ve Gentoo PGO derlemesi, mevcut CTest paketi | Derleme ve bağlantı hataları yok. İlk hata, ilgili dosya ve tam derleme satırı kaydedilsin. |
| B02 | P0 | Eski v1 sahneyi aç, kaydet, kopyala, dışa ve içe aktar | Klasik alanlar kaybolmaz. Eski kısayol değişmez. Kopya kısayol almaz. Yeni seçenekler studio nesnesinde tutulur. |
| 17 | P1 | Eksik CPU, NVIDIA, AMD ve Optimizations profilleri, geçersiz ana sahne, desteklenmeyen güç profili, Custom gerektiren fan eğrisi oluştur | Health & conflicts ilgili sahne ve nedeni gösterir. İnceleme cihaz ayarı yazmaz. |
| 18 | P1 | Genel GameMode kuralını özel kuraldan önce yerleştir. Aynı süreç, farklı hedef ve yinelenen kısayol dene | Kural sırası ve gölgelenen kural belirtilir. İki ayrı süreç aynı anda çalışabilir, bütün olası eşleşmeler statik olarak belirlenemez. |
| 24A | P0 | Actions kurtarmasını aç. Önce farklı güç profili ve parlaklık uygula, sonraki adıma sahte hata ekle | Önceki profil ve aynı panelin parlaklığı geri istenir. Ana sonuç kısmi kalır. Günlükte her telafi adımı ayrı görünür. |
| 24B | P0 | Aynı akışta başka bir araç profili veya parlaklığı değiştirsin. Oyun devralma, aygıt değişimi, TLP ve okunamayan değer senaryolarını ayrı dene | Sahipliği veya başlangıç değeri belirsiz alanlara geri yazılmaz. Geri alınmayan alanlar raporlanır. |
| 25 | P0 | Sahneyi kilitle, editör, silme, kopya, içe aktarırken üzerine yazma ve yeniden başlatmayı dene | Kaynak sahne korunur. Uygulama ve kopyalama mümkündür. Kilit yereldir. Dışarıdan dosya düzenlemeye karşı erişim kontrolü sağlamaz. |
| 28 | P0 | Yardımcı başarılı dönerken profil, fan, sysfs firmware, mod, Hz, HDR, ölçek veya parlaklık değerini farklı döndür | Gerçek fark ve okuma hatası günlükte görünür. WMI ve renk kaynağı için doğrulanmış etiketi verilmez. Bekleyen NVIDIA işlemi ayrı izlenir. |
| 29 | P0 | Doğru ve yanlış PCI kimliği/yuvası, kilitli oturum, manuel Apply, Keep, Revert ve süre aşımını dene | Sadece eşleşen kartta manuel deneme. Keep öncesi kalıcı başarı yok. İptal ve zaman aşımı kuyruğu serbest bırakır. Otomatik geçiş denemeyi atlar. |
| 30 | P0 | RGB sayfasında yönetici haklarını bırak. Sabit RGB alanları Unchanged iken Scenes üzerinden Off → Resource Reactive → Audio → Screen → Off geçişlerini yap. Açılışta geri yüklenen efektle ve hızlı geçişlerle tekrarla. | Akışa polkit izin verdiğinde efekt değişir, RGB editörü kilitli kalır. Hem işlem günlüğünü hem gerçek klavye çıkışını kontrol et. |
| 30C | P0 | DAILY sahnesinde Keyboard lighting = Unchanged, Brightness 9, canlı efekt, kurtarma açık, ekran %80 ve gecikmeli NVIDIA eğrisi seç. RGB kilitliyken uygula. Aynı efektte 4, 0, 9 ile tekrarla. | Kalıcı Lighting yazımı yok. Akış tam, kısık, karanlık ve tekrar tam olur. Güç profili ve %80 korunur. Gecikmeli GPU adımı sırf RGB nedeniyle iptal edilmez. |
| 30D | P0 | Kilitli RGB oturumunda açıkça sabit profil iste. Ayrı denemede aydınlatma dışı hata ve TLP profil yönetimi kullan. | İlkinde kalıcı profil hatası görünür ama güç ve parlaklık kurtarması çalışmaz. İkincide güç kurtarmasının engellendiği ve nedeni görünür. |
| 30B | P0 | Polkit ve Wayland portal izinlerini ayrı ayrı reddet. Kilitli oturumda sabit RGB profili ile canlı efekti birlikte dene. | Akış reddi Lighting üzerinde görünür. Kayıtlı RGB yazma izni verilmez. Sahne günlüğündeki istek kabulü akışın başladığını garanti etmez. |
| 33 | P1 | Desteklenen panelde 1920x1080@60 veya listelenen başka bir mod, 1.25 ölçek, HDR ve EDID/sRGB seç. Desteksiz backend ile tekrarla | Mod bağımsız Hz alanını geçersiz kılar. Desteksiz adımlar açık hata verir. Son parlaklık ve gerçek mod kaydedilir. |
| 57 | P0 | A → B → C zincirinde A’yı güncelle. Sonra eksik bağlantı ve döngü oluştur | Yerel seçim olmayan değerler yenilenir. Döngü ve eksik sahne yazmadan reddedilir. Komutlar, kurallar ve kısayollar miras alınmaz. |
| 58 | P1 | Aynı alanı değiştiren iki katmanı ters sırala. Ekran ve aydınlatmanın farklı alanlarını birlikte kullan | Ana sahne, soldan sağa katmanlar, yerel seçim sırası geçerli. Preview ile uygulama uyuşur. |
| 59 | P0 | A aktifken B ve C üzerinde Push, iki kez Return. Harici oyun geçişi ve silinmiş hedefle tekrarla | C → B → A sırası korunur. Başka işlem sahipliği aldıysa eski yığın uygulanmaz. Uygulama yeniden açıldığında yığın boş olur. |
| 60 | P0 | Zararsız günlük komutlarıyla before, after, exit, failure ve restore sırasını kaydet. Komutsuz içe aktarmayı ve onaysız otomatik geçişi dene | Koşula uymayan komut çalışmaz. Kullanıcı komutları kabuk olmadan başlatılır. Komutun tamamlanması beklenmez. İçe aktarmada beş alan da temizlenir. |
| 61 | P0 | AC üzerinde Performance ile CPU 85 veya GPU 78 °C eşiğini sahte örneklerle 6 sn aş. Değerleri eşiklerin 6 °C altına 60 sn indir | Balanced ve başlangıç profiline dönüş. Pause, oyun, dış profil değişimi, kalibrasyon veya eksik ölçümde uygunsuz yükseltme olmaz. |
| Y01 | P0 | Ana sahneye yük hedefi seç. AC, batarya > %20, gpu_busy_percent > %65 durumunu 15 sn, ardından < %20 durumunu 60 sn sürdür | Hedefe geçiş ve önceki sahneye dönüş. Her iki sahnede açık güç profili olmalı. Askıdaki GPU sorgulanmaz. Veri yoksa yük sıfır sayılmaz. |
| 62/63 | P2 | İkon ve rengi değiştir, uzun ad, açık/koyu tema, %100 ve %150 ölçek, dar pencere dene | Kart adı, durum ve ikon okunur. Seçim, arama ve aktif sahne doğru kalır. Ekran görüntüsü ekle. |
| 66 | P1 | Kartları sürükle, arama filtresiyle tekrarla, yeniden başlat, sahne ekle ve sil | Görünmeyen kayıtlar kaybolmaz. Yerel sıra korunur. Otomasyon öncelikleri değişmez. |
| 72 | P1 | OSD açık/kapalı, 1 ve 10 sn, manuel ve harici geçiş, kısmi hata, KDE Wayland ve X11 | Odak çalınmaz, süre sonunda kapanır. Wayland konumunu compositor belirleyebilir. |
| R01 | P0 | AC çıkarma, suspend/resume, boot guard, GameMode, CO araması ve gecikmiş NVIDIA uygulamasını ayrı çalıştır | Sahne sahipliği çakışmaz. Eski bekleyen işlem yeni ayarı ezmez. Güç ve GPU durum kayıtlarını ekle. |

## Bilinen kapsam

Yeni seçenekleri Qt sahne motoru uygular. Bağımsız Rust oyun ve CLI çalıştırıcılarının studio alanlarını yorumlaması eklenmedi. AMD denemesi kullanıcı onaylıdır. Efektlerin mevcut parametreleri paylaşılır. Otomatik kurtarma güç profili ve ekran parlaklığıyla sınırlıdır. Yığın önceki kayıtlı sahneyi yeniden uygular, donanımın anlık kopyasını saklamaz. Uyarlama, sıcaklıkla güç profili seçer. FPS, fan gürültüsü ve verimlilik hedeflerini optimize etmez. Yük kuralı belirli eşiklerle çalışır ve genel bir mantıksal kural editörü içermez.

## Rapor biçimi

| ID | Durum | Commit ve ortam | Gerçek sonuç | Kanıt veya hata kaydı |
| --- | --- | --- | --- | --- |
| B01 | Bekliyor | | | |
