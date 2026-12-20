# Centurion experimental · Claude test devri

Önce güncel experimental SHA’sını kaydet. Değişikliklerin tabanı `3166ca27f8efb2f5828d64fa392d02acc3b25f16`.
Testler Claude’a bırakıldı. Bu katalog fiziksel cihaz doğrulaması içermez.

## Kaynak ve kapsam

- LLT [Compatibility.cs](https://github.com/LenovoLegionToolkit-Team/LenovoLegionToolkit/blob/20af9c852f91128f7fc7c3d43d6410feef51e89a/LenovoLegionToolkit.Lib/Utils/Compatibility.cs) ve [Spectrum denetleyicisi](https://github.com/LenovoLegionToolkit-Team/LenovoLegionToolkit/blob/20af9c852f91128f7fc7c3d43d6410feef51e89a/LenovoLegionToolkit.Lib/Controllers/SpectrumKeyboardBacklightController.cs). Paylaşılan ZIP açılamadığı için dev dalı kullanıldı. ZIP erişilebilir olduğunda önce bu iki dosyayı karşılaştır.
- [Lenovo Support](https://pcsupport.lenovo.com/) ürün kayıtları ve [LenovoLegionLinux donanım notları](https://github.com/johnfanv2/LenovoLegionLinux/blob/main/docs/FEATURES_AND_TESTING.md). Windows WMI yöntemlerini Linux üzerinde doğrudan çalıştırma.
- 50 → 103 oyun cihazı tipi, 14 → 32 ek tip. 135 kimliğin biri Legion Go. Bazı modeller zaten aile ve platform koduyla tanınıyordu. Kayıt sayısını yeni veya eksiksiz desteklenen cihaz sayısı olarak raporlama.

## Test sırası

| Öncelik | İşlem | Beklenen |
|---|---|---|
| P0 | `cargo test --workspace` ve GUI için `cmake -S gui -B build/gui -DCENTURION_BUILD_TESTS=ON`, `cmake --build build/gui -j2`, `ctest --test-dir build/gui --output-on-failure` | Hata ve atlamaları komut, SHA ve günlükle kaydet. CI seçeneklerini de kontrol et. |
| P0 | DMI fixture ile her kayıt için MT, küçük harfli 10 karakter MTM, boş alanlar, hatalı uzunluk, yabancı üretici ve çelişen aile dene | 4/10 karakter eşleşmesi, yanlış üretici reddi, çelişkide yazma kapalı. 83RU yalnız başına BIOS/OC izni vermemeli. |
| P0 | WMI blokları olmayan ek modeller ve yalnız tipten tanınan oyun cihazları | Sabit ACPI adresine geri dönüş olmamalı. Desteklenmeyen panel ve RGB komutlarını gönderme. |
| P1 | `legion-profile-helper --machine-policy` ile Home → Device info karşılaştır | 82N6 Gen 6 RGB engeli, 83Q8 Gen 11 panel kısıtı, 82K2 ters Fn Lock, 83JE normal Fn Lock. Eski yardımcıyla GUI uyumluluğunu kontrol et. |
| P1 | 83JE, 83RU, 83AG, 82JU klavye envanterini gerçek HID ile karşılaştır | Sırasıyla 24 bölge, tuş başına, alternatif düzen, panel istisnası ipucu. İpucu tek başına özellik açmamalı. |
| P1 | 81SX, 82B1, 82JU, 82RF, 82XV, 83GS, 83JE, 83Q8 | Y540 nesli bilinmiyor, diğerleri sırasıyla 5–11. Seri numarası nesil olarak okunmamalı. |
| P2 | Her yeni cihazda profil, fan, pil, GPU, klavye ve ekran özelliklerini ayrı değerlendir | Durumu okunabiliyor, yazma doğrulandı, sunulmuyor veya belirsiz olarak kaydet. Donanım olmadan yazma başarısı bildirme. |

## Yeni çıktılar

Her cihaz için `bash lpm-collect.sh --share -o DIRECTORY` çıktısını ayrı tut. MT, model, BIOS/EC, çekirdek, WMI GUID, bağlı sürücü, platform profilleri, hwmon, firmware-attributes aralıkları ve HID kimliklerini karşılaştır. Kişisel bilgileri ayıkla. Eksik veri için tahmini fan adresi veya güç limiti ekleme. Aynı BIOS önekini paylaşan farklı kasaları ayrı değerlendir. Sonuç tablosunda SHA, model, BIOS, özellik, kanıt, beklenen, gerçekleşen ve açık işi belirt.
