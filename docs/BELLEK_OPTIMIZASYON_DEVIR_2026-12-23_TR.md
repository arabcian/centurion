# Bellek optimizasyonu: devir notu (2026-12-23)

Başlangıç: `9b8b8f5` (`experimental` ile `main` aynı commit'teydi). Dal: `claude/sweet-pasteur-a7oo3u`.
Önceki turlar: `PERF_BELLEK_HATA_DEVIR_2026-12-23_TR.md`, `PERF_REFACTOR_DEVIR_2026-12-21_TR.md`.

## Sonuç

Ölçüm konteynerde yapıldı: sahte Legion (AMD) kimliği, sahte tepsi servisi, Xvfb, Qt 6.4, Türkçe arayüz.
Eski ve yeni derleme üçer kez, dönüşümlü çalıştırıldı. Tablodaki değerler medyandır.

| tepside bekleyen, penceresi hiç açılmamış Centurion | önce | sonra |
|---|---|---|
| özel bellek (anonymous) | 34,6 MiB | 14,6 MiB |
| RSS | 83,9 MiB | 66,2 MiB |
| açılışta harcanan CPU | 240 ms | 130 ms |
| pencerenin ilk açılışı (istekten ilk çizime) | 46 ms | 170 ms |

- **Bedeli:** stil işi açılıştan pencerenin ilk açılışına kaydı. İlk açılış bir kereye mahsus yaklaşık 0,12 sn uzadı, sonrakiler aynı.
- Tepsiden yalnızca Hızlı Ayarlar açılırsa özel bellek 32,2 yerine 16,6 MiB (İngilizce arayüz, tek koşu).
- Pencere açıldıktan sonraki kazanç küçük: Türkçe arayüzde yaklaşık 2,5 MiB, İngilizcede ölçülebilir fark yok.

## Yapılanlar

| dosya | ne |
|---|---|
| `main.cpp` (`SheetOnFirstWindow`), `theme.cpp` | Tepside başlayınca stil sayfası ilk pencere açılırken uygulanıyor. Qt her widget için yaklaşık 10 KB stil kuralı saklıyordu. |
| `theme::applySheetTo` | Hızlı Ayarlar yalnızca kendini stilliyor, arkadaki ana pencere stilsiz kalıyor. |
| `theme.cpp` (`watchPlasma`) | Plasma renklerini izleme stil sayfasından ayrıldı; tepsi ikonu renk değişimini izlemeye devam ediyor. |
| `CMakeLists.txt` | Türkçe çeviri sıkıştırılmadan gömülüyor, yerinde okunuyor (heap'ten 2,5 MiB eksildi, program dosyası yaklaşık 2 MB büyüdü). |
| `diagsources.cpp` | Sağlık kayıtları 16 MiB'lık sınır kadar değil, dosya boyu kadar tampona okunuyor. |
| `tray.cpp` (`appIcon`) | Uygulama ikonu istenen her boyut için ayrı bir takım olarak tutulmuyor. |
| `quickpanel.cpp` | **Hata:** logo, bir pencereye yerleşmeden gösterildiği için açılışta bir an ayrı pencere oluşturuyordu. |

## Doğrulama

- ctest 190/190 (AddressSanitizer ve UBSan açık). CI'daki Python testleri 57/57. Rust kodu değişmedi, Rust testleri koşulmadı.
- Eski derlemeyle 9 ekran ve Hızlı Ayarlar paneli piksel piksel aynı (Türkçe ve İngilizce).
- Sanitizer'lı derlemede tepsi → panel → pencere → sekmeler → gizle/göster akışında bellek hatası çıkmadı.
- Qt 6.12'de derlendi (ikon değişikliğinden önceki sürüm): tepside özel bellek 15,1 MiB; tepsiden açılan pencere ile doğrudan açılan aynı.

## Açık maddeler

1. **Karar gerekiyor: pencere kapanınca stil belleğini geri vermek.** Prototipte özel bellek 36,6 → 27,0 MiB düştü. Bedeli:
   pencerenin her açılışı 10 → 150 ms, her kapanışta yaklaşık 100 ms CPU. Kodda yok. Yapılırsa: `hideEvent`'teki 2 sn'lik zamanlayıcıda
   `qApp->setStyleSheet({})`, geri açarken gösterimden önce `theme::applySheet`. Pencere bir kez stillendiği için `SheetOnFirstWindow` burada
   tetiklenmez; Hızlı Ayarlar, tepsi menüsü ve tepsiden açılan iletişim kutuları ayrıca ele alınmalı.
2. **Gerçek makinede ölçüm.** Konteynerde NVIDIA kitaplıkları, ışık donanımı, KDE eklentileri ve HiDPI ekran yok. Centurion tepsiden kapatıldıktan
   sonra `9b8b8f5` ve bu dal için `tools/perf-measure.sh <binary> <çıktı klasörü>` çalıştırılıp `summary.md` içindeki tray ve window RSS
   değerleri karşılaştırılmalı. KDE Wayland'da elle bakılacaklar: oturum açılışından sonra ilk pencere, Hızlı Ayarlar, tepsi sağ tık menüsü.
3. **Pencere açıkken bellek.** En büyük pay, gizli sayfaların da stillenmesi. Sağlık sekmesi tek başına yaklaşık 490 widget; Yedekler (106),
   Kernel Log (39), Curve Stability (37) ve Cooling (31) sayfaları açılışta kuruluyor. Bunları ilk gösterimde kurmak, iş mantığını arayüzden ayırmayı gerektiriyor
   (önceki notun 3. maddesi, onay bekliyor).
4. **Rust servisleri** (`centurion-netguard`, `centurion-intel-uv daemon`) çalıştırılıp ölçülmedi. `netguard.rs` okundu: bakılan tablolar
   sınırlı ya da düzenli boşaltılıyor.

## Denenip bırakılanlar

- `mallopt` ile sabit mmap/trim eşikleri: sekme turundan sonra RSS yaklaşık 8 MiB düştü. Ama büyük görüntü tamponları her seferinde çekirdekten
  yeniden alınır; ekran efektlerinde kare başına CPU artabilir (ölçülmedi). Pencere gizlenince zaten `malloc_trim` çalışıyor.
- `arena_max=2` ve pencere gizlenince `QPixmapCache::clear()`: ölçülebilir kazanç yok.
