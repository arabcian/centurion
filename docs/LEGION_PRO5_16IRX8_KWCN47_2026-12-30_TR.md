# Legion Pro 5 16IRX8 (82WK), BIOS KWCN47WW: özellik tablosu ve cihaz testi

Kaynak: bir cihazdan toplanan `lpm-hardware` arşivi (kernel 6.18.48, i7-13700HX, RTX 4070 Laptop) ve `dmidecode` çıktısı.
Arşivde ACPI tabloları yok: `privacy.txt` "disassembly failed" diyor. **Buradaki hiçbir şey gerçek cihazda denenmedi.**

Kural: çekirdeğin kendi arayüzü ve arşivdeki aralık varsa yazılır. BIOS'un kendi ACPI metotlarına, KWCN47WW'nin DSDT'si okunana kadar
yazılmaz; değerler yine okunur ve gösterilir (`machine::unread_firmware`). DSDT'si okunmuş tek sürüm KWCN54WW'dir.
Tek istisna fan eğrisidir: aşağıdaki "Fan eğrisi" bölümüne bakın.

## Özellikler

| Özellik (16AFR10H'de var) | Bu modelde | Veri kaynağı | Koddaki yeri |
|---|---|---|---|
| Model tanıma | Destekleniyor. 82WK + "Legion Pro 5 16IRX8" | `dmi.txt` | `machine.rs`: `MACHINE_TYPES`, `mapped_at`, `unread_firmware` |
| WMI bloklarını bulma | Farklı: bu kernel her aygıtı numaralıyor (`DC2A8805-…-8`). Düzeltildi | `wmi.txt`, `kernel.txt` (`ACPI_WMI_LEGACY_DEVICE_NAMES` kapalı) | `fan_table.rs`: `wmi_guid`, `wmi_matches`, `wmi_node` |
| Güç profilleri, Custom | Destekleniyor. Farklı: `performance`, bu kernelde Extreme modudur (aşağıda) | `platform-profile.txt` | `legion-profile-helper.rs`: `set_profile` |
| CPU PL1 | Destekleniyor, 30-135 W, varsayılan 70, yalnız Custom | `firmware-attributes.txt` | `legion_wmi.rs`: `apply_locked`, `sysfs_write` |
| CPU PL2 | Destekleniyor, 55-190 W, varsayılan 119, yalnız Custom | `firmware-attributes.txt` | aynı |
| CPU PL3 | Kapalı: kernel aralığı 0-0 | `firmware-attributes.txt` | aynı |
| CPU sıcaklık sınırı, PL1 tau | Kernel özniteliği yok. Kapalı | `firmware-attributes.txt` | `legion_wmi.rs`: `FEATURES`, `allowed_values` |
| cTGP, Dynamic Boost, GPU sıcaklık sınırı | Kernel özniteliği yok. cTGP ve Dynamic Boost salt okunur, GPU sıcaklığı kapalı | `firmware-attributes.txt`, `wmi.txt` | `legion_wmi.rs`: `status`, `acpi_raw` |
| Fan eğrisi | Açık: her KWCN BIOS'unda, yalnız Custom modda, LLT'nin çağrılarıyla | `wmi.txt` (`92549549`), LLT, LenovoLegionLinux | `fan_table.rs`: `write_gate`, `table_bytes`, `write_levels` |
| Fan hızı | hwmon'da fan yok. Yalnız BIOS'un yetenek listesi izin verirse okunur | `hwmon.txt`, `wmi.txt` | `legion_wmi.rs`: `ec_fans` |
| Fan tam hız | Doğrulanamıyor. Salt okunur | `wmi.txt` | `legion_wmi.rs`: `fullspeed_probe` |
| CPU, SSD, RAM, Wi-Fi sıcaklıkları | Destekleniyor (coretemp, nvme, spd5118, iwlwifi) | `hwmon.txt` | ortak hwmon kodu, değişmedi |
| GPU modu (MUX), iGPU modu, Over Drive | Doğrulanamıyor. Salt okunur; NVIDIA sürücüsü boşuna kaldırılmaz | `wmi.txt` | `legion_wmi.rs`: `set_gpu_mode`, `set_igpu_mode`, `set_panel_od` |
| Anında açılış, Fn+Q'da Custom, Win ve dokunmatik kilidi | Doğrulanamıyor. Salt okunur | `wmi.txt` | `legion_wmi.rs`: `wmae_toggle_set` |
| Logo ışığı, beyaz klavye ışığı seviyesi | Kapalı, yalnız KWCN54WW'de açık | `wmi.txt` | `legion_wmi.rs`: `light_offered` |
| Klavye RGB | ITE 048D:C985 ve 048D:C103 var, rapor boyu arşivde yok. Çalışırken HID tanımından belirlenir | `lspci.txt`, `hid-report-descriptors.tsv` | `centurion-spectrum`: `is_spectrum_candidate`, `zone4` |
| Şarj türü | Destekleniyor: Standard, Long_Life | `charge.txt` | `legion-profile-helper.rs`: `charge_type` |
| Fn kilidi, kamera, USB şarjı | Kernel dosyaları var, değerleri arşivde yok. Ortak kod kullanılır | `interfaces.tsv` (VPC2004:00) | `legion-profile-helper.rs`: `IDEAPAD_KEYS` |
| Pil kapasitesi, döngü | Destekleniyor: 72,4 / 80 Wh, 108 döngü | `charge.txt` | ortak pil kodu, değişmedi |
| Açılış logosu | UEFI değişkeni arşivde yok. Yazma kapalı | yok | `legion-firmware-helper.rs`: `boot_logo_set` |
| Ryzen CO/PBO, SMU, AMD CPU OC, BIOS bellek zamanlaması | Yok: Intel işlemci | `cpu.txt` | yalnız 83RU + SMCN19/20WW |
| Balanced/Performance alt seviyeleri | Kapalı, yalnız SMCN19/20WW'de var | yok | `legion_wmi.rs`: `mapped_dsdt` |

Bu modele özgü olanlar (Centurion'un ortak Intel kodu kullanılır, değişmedi):

| Özellik | Veri | Durum |
|---|---|---|
| RAPL, iki arayüz (MSR ve MMIO) | MSR PL1 140 W / PL2 190 W, MMIO PL1 55 W / PL2 190 W (`interfaces.tsv`) | İkisi de tanınıyor |
| Intel undervolt | MSR 0x150 okunmamış (`cpu.txt`) | Kilitli olup olmadığı bilinmiyor |
| P ve E çekirdekleri | 8 P (16 iş parçacığı) + 8 E, mikrokod 0x3e | Tanınıyor |

## Fan eğrisi

| Konu | LLT | Centurion, bu modelde |
|---|---|---|
| Model ve BIOS | 82WK için BIOS sınırı yok (`Compatibility.cs`); Custom modu ve fan sürümünü firmware bildirir | 82WK + "Legion Pro 5 16IRX8" + `KWCNnnWW` |
| Okuma | `LENOVO_FAN_METHOD.Fan_Get_Table(1, 1)` (metot 5) | `\_SB.GZFD.WMAB 0 0x05 b0101` |
| Yazma | `Fan_Set_Table` (metot 6), 64 bayt: `01 00 0A000000` + 10 adet u16 seviye | aynı 64 bayt |
| Seviyeler | 1-10, en az 1,1,1,1,1,1,1,1,3,5 | 1-10, azalamaz, son üç adım en az 3, 5, 7 |
| Doğrulama | 100 ms arayla iki okuma, 3 deneme | aynı iki okuma; tutmazsa eski tablo geri yazılır |
| Custom modu | Yalnız Custom'da uygulanır | Custom değilse yazma reddedilir |

LenovoLegionLinux aynı yöntemi bir 82WK'da, BIOS KWCN54WW ile ölçmüş: seviye 9 = 4400/4600 RPM, seviye 10 = 5400/5400 RPM.
KWCN47WW ile yapılmış bir ölçüm bulunamadı. KWCN42WW'de fan eğrisinin çalışmadığını yazan eski bir kayıt var (LenovoLegionLinux #206);
geliştiriciler bunu o sürümün seviye yerine yüzde yazmasına bağlıyor.

## Doğrulanamayan noktalar

- KWCN47WW'nin fan tablosunu kabul edip fanlara uyguladığı. Geri okuma yalnız tablonun saklandığını gösterir; fanların uyduğunu 7. adım gösterir.
- KWCN47WW'nin ACPI metotlarının ne yaptığı. WMI blokları listeleniyor, davranışları bilinmiyor.
- PL1 ve PL2'nin Custom modundaki değeri. Arşiv `low-power` profilinde alınmış, kernel orada 0 döndürüyor. Custom'da da 0 gelirse Centurion yazmayı reddeder.
- `performance` profili. Kernel 6.18'in `lenovo-wmi-gamezone` sürücüsü, `balanced-performance` seçeneği varsa `performance`'ı Extreme moduna çevirir;
  normal Performance modu `balanced-performance`'tır. Centurion ikisini kernelin adlarıyla gösterir. Extreme'in bu modelde güvenli olduğu doğrulanmadı.

## Cihaz testi

Önce salt okunur:

1. Ana sayfa > "Device info…": model 82WK, BIOS KWCN47WW, "read-only on BIOS KWCN47WW" notu ve WMI blokları görünmeli.
2. Fan eğrisi penceresini açın: 10 seviye okunmalı. "Still empty" derse Custom'a geçip yeniden okuyun. Custom dışında kaydetmek reddedilmeli.
3. Firmware sekmesi: PL1 30-135, PL2 55-190 görünmeli; PL3 yazılamamalı.

Sonra yazma, adaptör takılıyken ve sıcaklığı izleyerek:

4. `low-power` ile `balanced` arasında geçin, geri okunan profil aynı olmalı.
5. Custom'a geçin. PL1 ve PL2 0 görünüyorsa durun.
6. PL2'yi 119, PL1'i 70 W yapın, sonra PL1'i 65 W'a indirip geri alın. Her adımda okunan değer yazılanla aynı olmalı.
7. Fan eğrisi, Custom'da: okunan eğriyi not edin, yalnız son adımı bir seviye yükseltip kaydedin ve yeniden okuyun. Sonra bütün adımları 9 yapın:
   fanlar 30 saniye içinde yaklaşık 4400/4600 RPM'e çıkmalı. Çıkmazsa notunuzdaki eğriyi geri yazın.
8. Şarj türünü Long_Life yapıp Standard'a geri alın.
9. `balanced-performance`'ı deneyin. `performance`'ı (Extreme) en sona bırakın; ilk denemede fan hızı ve sıcaklığı izleyin.

Kalan yazmaları açmak için DSDT gerekir: `sudo cat /sys/firmware/acpi/tables/DSDT > dsdt.aml`
