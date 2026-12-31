# Centurion'a başlangıç

Bu rehber, Centurion'u ilk kez kullananlar içindir. Kurulumdan ilk sahnenize kadar gereken adımları sırayla anlatır. Yaklaşık 30 dakika sürer. Her sayfanın ayrıntısı [el kitabındadır](HANDBOOK.md) (İngilizce). English: [TUTORIAL.md](TUTORIAL.md)

**Başlamadan önce bilmeniz gereken üç kural**

1. Her seferinde tek bir ayarı değiştirin ve sonucu deneyin.
2. Kararlı olduğundan emin olmadığınız hiçbir ayarı açılışta uygulatmayın.
3. Bir sorun çıkarsa terminalde `centurion-safe-mode` komutunu çalıştırın. Ayarları güvenli değerlere döndürür.

## 1. Kurulum

1. [Sürümler sayfasından](https://github.com/arabcian/centurion/releases) dağıtımınıza uygun paketi indirin. Kurulum komutu sürüm notlarındadır. Gentoo ve diğer dağıtımlar için [README](../README.md#install) belgesini izleyin.
2. Oturumu kapatıp yeniden açın.
3. Uygulama menüsünden **Centurion**'u başlatın.

Centurion sistem tepsisinde çalışır. Pencereyi kapatmak programı sonlandırmaz; sonlandırmak için tepsi menüsünden **Çık** seçeneğini kullanın.

## 2. Kurulum sihirbazı

Pencere ilk kez açıldığında sihirbaz başlar. Her adım atlanabilir. İlk kurulumda şu üç adım yeterlidir:

| Adım | Yapılması önerilen |
|---|---|
| **Makineniz** | Modelinizin doğru tanındığını kontrol edin. |
| **Önyükleme hizmetleri** | Yalnızca `centurion-boot-guard` hizmetini seçin ve gösterilen komutu terminalde çalıştırın. Bu hizmet, çökmeyle sonuçlanan bir açılışın ardından otomatik ayarları duraklatır. |
| **Yedekler** | **Yapılandırmayı şimdi yedekle** düğmesine basın. |

**Bitir** ile sihirbazı tamamlayın. Sihirbazı daha sonra Genel bakış sayfasındaki **Kurulum sihirbazı…** düğmesiyle yeniden açabilirsiniz.

## 3. Pencereyi tanıyın

Üstteki çubukta yalnızca bilgisayarınızın desteklediği sayfalar görünür. Simgenin üzerine gelindiğinde sayfanın adı gösterilir.

| Sayfa | Kullanım amacı |
|---|---|
| **Genel bakış** | Sıcaklıklar, fanlar, güç profili ve pil |
| **Sahneler** | Birden çok ayarı tek adla saklama ve birlikte uygulama |
| **Donanım yazılımı** | İşlemci ve ekran kartı güç sınırları |
| **Ryzen / Intel, NVIDIA / AMD GPU** | Undervolt ve eğri ayarları (ileri düzey) |
| **Optimizasyon** | Linux çekirdeği ve sistem ayarları |
| **Aydınlatma** | Klavye ışıkları |
| **Sağlık** | Tanılama, testler ve yedekler |

Pencere **Kilitli** durumda açılır. Değerleri görebilirsiniz; yeni donanım ve çekirdek değerleri yazmak için kilit düğmesine basıp PIN girmeniz gerekir.

## 4. İlk güvenli ayar: güç profili

1. **Genel bakış** sayfasını açın.
2. Sıcaklıkların ve fan devirlerinin göründüğünü kontrol edin.
3. Bir güç profili seçin. Değişiklik hemen uygulanır.

| Profil | Uygun kullanım |
|---|---|
| **Sessiz** | Ofis işleri, düşük fan sesi |
| **Dengeli** | Günlük kullanım |
| **Performans** | Oyun ve ağır iş yükü |
| **Özel** | Güç sınırlarını ve fan eğrisini kendiniz belirlemek istediğinizde |

Fanları başlangıçta **Otomatik** konumunda bırakın.

## 5. İlk sahneniz

Sahne, bilgisayarın birden çok ayarını tek bir ad altında toplar. Örneğin "Oyun" sahnesi performans profilini ve klavye ışığını birlikte uygulayabilir.

1. **Sahneler** sayfasında yeni bir sahne oluşturun ve ad verin.
2. **Mevcut durumu yakala** düğmesine basın.
3. Değiştirmek istediğiniz satırları ayarlayın; diğerlerini olduğu gibi bırakın.
4. **Kaydet**, ardından **Uygula** düğmesine basın.

Prizde ve pilde farklı sahne kullanmak için iki sahne oluşturup **Sahneleri güç kaynağıyla değiştir** seçeneğini işaretleyin. Sahneleri tepsi menüsünden de seçebilirsiniz.

## 6. Sistemi optimize etme

En kolay yol, önerileri Centurion'un hesaplamasıdır.

1. **Optimizasyon → Otomatik ayar** görünümünü açın ve bir hedef seçin.
2. **Öneri hesapla** düğmesine basın. Bu adım yalnızca okur, hiçbir şey yazmaz.
3. Önerileri ve gerekçelerini inceleyin. İstemediğiniz değişikliği dışarıda bırakın.
4. **Uygula** düğmesine basın.
5. Riskli ayarlar 20 saniye denenir. Görüntü, ses ve fare düzgün çalışıyorsa **Tut** düğmesine basın. Basmazsanız eski değerler geri gelir.

Geri almak için **Son değişikliği geri al**, tüm değişiklikleri kaldırmak için **Stoka dön** seçeneğini kullanın. Bir ayar uygulanamadıysa **Nedenini göster** gerekçeyi açıklar.

## 7. Klavye ışıkları

1. **Aydınlatma** sayfasını açın.
2. Bir profil seçin, tuşları işaretleyin ve **Seçimi boya** ile renk verin.
3. **Profile uygula** düğmesine basın.

Sesi veya ekranı izleyen hareketli efektler **Canlı efektler** bölümündedir.

## 8. Bilgisayarın durumunu izleme

**Sağlık → Sistem özeti** her alan için bir kart gösterir: yeşil sorunsuz, sarı izlenmeli, kırmızı ilgilenilmeli, gri veri yok anlamına gelir. Bir ayar değişikliğinden sonra **Olaylar ve uyarılar** sayfasında yeni hata olup olmadığını kontrol edin.

## 9. Undervolt: isteğe bağlı, ileri düzey

Undervolt, sıcaklığı ve gürültüyü azaltabilir. Fazla düşük bir değer ise bilgisayarı dondurabilir. Birkaç gün sorunsuz kullanımdan önce denemeyin ve her denemeden önce çalışmalarınızı kaydedin.

1. Küçük bir adımla başlayın. NVIDIA kartlarda **Undervolt planlayıcı…** size uygun bir başlangıç noktası önerir.
2. **Uygula** düğmesine basın ve **Sağlık → Eğri kararlılığı** sayfasındaki testi çalıştırın.
3. Test başarılıysa birkaç gün normal kullanımda deneyin, ardından profili kaydedin.
4. Donma veya hata görürseniz daha küçük bir değere dönün.

Başarılı bir test kanıt niteliği taşır, ancak kararlılığı garanti etmez. BIOS bellek zamanlamalarını bu aşamada değiştirmeyin; yanlış bir değer bilgisayarın açılmasını engelleyebilir.

## 10. Sorun giderme

| Durum | Çözüm |
|---|---|
| Optimizasyondan sonra beklenmeyen davranış | **Optimizasyon → Stoka dön** |
| Sorunun kaynağı bilinmiyor | Terminalde `centurion-safe-mode` veya tepsi menüsünde **Acil durum güvenli modu…** |
| NVIDIA eğrisinden sonra görüntü bozulması | NVIDIA sayfasında **Tümünü sıfırla** veya `sudo nvcurve reset-all` |
| Açılışta çökme | Açılış koruması ön ayarları duraklatır. Sorunlu ayarı düzeltin, ardından Genel bakış sayfasında **Açılış ön ayarlarını sürdür** düğmesine basın |
| Bir sayfa veya düğme görünmüyor | Donanımınız veya çekirdeğiniz bu özelliği bildirmiyor. [Gereksinimlere](../README.md#requirements) bakın |

`centurion-safe-mode` etkin açılış hizmetlerini kapatmaz. Bu hizmetlerin uyguladığı ayarlar yeniden başlatmadan sonra geri gelir.

Sorun sürerse [test raporu açın](https://github.com/arabcian/centurion/issues/new?template=test-report.yml). **Sağlık → Sistem özeti → Tanılama raporu oluştur…** gerekli bilgileri toplar; dosyayı paylaşmadan önce içeriğini inceleyin.
