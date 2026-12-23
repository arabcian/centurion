# Performans, bellek ve hata turu: devir notu (2026-12-23)

Başlangıç: `d3dab1a`. İş: `b051325` (dal `claude/exciting-fermi-fjfwo6`). Önceki tur: `PERF_REFACTOR_DEVIR_2026-12-21_TR.md`.

## Yapılanlar

| ne | önce | sonra |
|---|---|---|
| Home açık ve sıcaklık sabitken 40 sn'lik iş (callgrind) | 118,4 M komut | 11,3 M komut |
| Her sensör okumasından önce ve sonra yapılan "aynı sensör mü" denetimi | 13,5 µs | 2,8 µs |
| Pencere kurulumu (`MainWindow` kurucusu) | 374 M komut | 337 M komut |
| İlk çizimdeki RSS (konteyner) | 75,5 MiB | 73,4 MiB |

- Sıcaklık kadranı (`livetiles::CrestDial`) yalnızca görüntüsü değişince çiziliyor. Sıcaklık oynadıkça kazanç azalır.
- Tema önizlemeleri (66 resim) her açılışta değil, liste ilk kullanıldığında çiziliyor.
- Sağlık raporlarında düzenli ifadeler bir kez derleniyor; HC06 kayıtları her onarım için yeniden taramıyor.
- **Düzeltilen hata:** `diagsrc::pciName` önbelleği, rapor iş parçacıkları ile pencere arasında kilitsiz paylaşılıyordu ve
  Centurion'u çökertebiliyordu. Yeni test kilit olmadan her seferinde düşüyor.
- Açılış süresinde ölçülebilir fark yok (12'şer dönüşümlü koşu, ilk çizim medyanı 277 ve 288 ms; fark gürültü içinde).

## Açık maddeler

1. **Gerçek makinede ölçüm.** Konteynerde hwmon, NVIDIA ve ışık donanımı yok. Centurion tepsiden kapatıldıktan sonra
   `d3dab1a` ve `b051325` derlemeleri için ayrı ayrı `tools/perf-measure.sh <binary> <çıktı klasörü>` çalıştırılıp
   `summary.md` dosyalarındaki boşta CPU (window, tray) ve RSS karşılaştırılmalı.
2. **Scenes sekmesinin ilk açılışı.** Kurucunun yarısı (60 M komutun 32 M'si) `QSplitter::setSizes` içinde, stil sayfası
   uygulanmadan yapılan ölçüm. Yalnızca ilk açılışta bir kez ödeniyor; düzeltmek yerleşimi etkileyebileceği için dokunulmadı.
3. **ThreadSanitizer koşulmadı.** Dağıtımın Qt'si TSan ile derlenmediği için sonuçlar yanlış uyarılarla dolar. Yerine,
   işlev içi değiştirilebilir `static` değişkenler elle tarandı; `pciName` dışında kilitsiz paylaşılan bulunmadı.

## Denenip bırakılanlar

- `QScrollArea::setWidget` öncesinde sayfaya boyut vermek (Intel ve Yedekler sayfaları): ölçümde kazanç vermedi, geri alındı.
