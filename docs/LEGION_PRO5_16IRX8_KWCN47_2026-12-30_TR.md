# Legion Pro 5 16IRX8 (82WK), BIOS KWCN47WW: özellik tablosu ve cihaz testi

Kaynak: bir cihazdan toplanan `lpm-hardware` arşivi (kernel 6.18.48, i7-13700HX, RTX 4070 Laptop) ve `dmidecode` çıktısı.
Arşivde ACPI tabloları yok. DSDT, Lenovo'nun `kwcn47ww.exe` paketinden okundu: 586610 bayt, arşivdeki cihazın DSDT'siyle aynı boyut.
**Buradaki hiçbir şey gerçek cihazda denenmedi.**

KWCN47WW ile KWCN54WW'nin DSDT'lerinde Lenovo'nun bütün firmware metotlarını taşıyan `\_SB.GZFD` aygıtı satır satır aynıdır. Bu yüzden iki
sürüm aynı kuralları kullanır (`machine::kwcn_firmware`). Başka bir KWCN sürümünde firmware metotları fan eğrisi dışında salt okunurdur
(`machine::unread_firmware`).

## Özellikler

| Özellik (16AFR10H'de var) | Bu modelde | Veri kaynağı | Koddaki yeri |
|---|---|---|---|
| Model tanıma | Destekleniyor. 82WK + "Legion Pro 5 16IRX8" | `dmi.txt` | `machine.rs`: `MACHINE_TYPES`, `mapped_at`, `unread_firmware` |
| WMI bloklarını bulma | Farklı: bu kernel her aygıtı numaralıyor (`DC2A8805-…-8`). Düzeltildi | `wmi.txt`, `kernel.txt` (`ACPI_WMI_LEGACY_DEVICE_NAMES` kapalı) | `fan_table.rs`: `wmi_guid`, `wmi_matches`, `wmi_node` |
| Güç profilleri, Custom | Destekleniyor. Farklı: `performance`, bu kernelde Extreme modudur (aşağıda) | `platform-profile.txt` | `legion-profile-helper.rs`: `set_profile` |
| CPU PL1 | Açık, 30-135 W, varsayılan 70, yalnız Custom. Firmware metoduyla (aşağıda) | DSDT, `firmware-attributes.txt` | `legion_wmi.rs`: `kernel_id_misses`, `apply_locked` |
| CPU PL2 | Açık, 55-190 W, varsayılan 119, yalnız Custom. Aynı yolla | DSDT, `firmware-attributes.txt` | aynı |
| CPU PL3 | Kapalı: kernel aralığı 0-0 | `firmware-attributes.txt` | aynı |
| PL1 tau | Açık, BIOS'un listelediği 13 adım (20-160 s), yalnız Custom | DSDT | `legion_wmi.rs`: `allowed_values` |
| CPU sıcaklık sınırı (`cpu_temp`) | Açık, yalnız Custom. Aralık BIOS'un listesinden (v54: 85-100 °C). `cpu.tcc_offset` ve Intel Undervolt ile aynı yazmaç | DSDT, WQA5 | `legion_wmi.rs`: `KWCN_LIMITS`, `firmware_range` |
| CPU ve GPU birlikte yüklüyken CPU sınırı (`ppt_cpu_cl`) | Açık, yalnız Custom. Aralık BIOS'un listesinden (v54: 15-110 W) | DSDT, WQA5 | aynı |
| cTGP, Dynamic Boost tavanı | Açık, 1 W adımlarla (cTGP 5 W'tan, Boost 0 W'tan) BIOS'un takılı GPU için listelediği en yüksek değere kadar, yalnız Custom | DSDT | `legion_wmi.rs`: `allowed_values`, `power_wmae_access` |
| Dynamic Boost tabanı | Kapalı: BIOS tabanı yazdıktan sonra 0 yapıyor | DSDT | aynı |
| GPU sıcaklık sınırı (`gpu_temp`) | Açık, yalnız Custom ve GPU açıkken. Aralık BIOS'un listesinden (v54: 75-87 °C) | DSDT, WQA5 | `legion_wmi.rs`: `KWCN_LIMITS` |
| Toplam güç payı (`gpu_nv_ac_offset`) | Açık, yalnız Custom, GPU açık ve tam güçlü adaptör takılıyken. Aralık BIOS'un listesinden (v54: 10-110 W) | DSDT, WQA5 | `legion_wmi.rs`: `KWCN_LIMITS`, `needs_full_adapter` |
| Fan eğrisi | Açık: her KWCN BIOS'unda, yalnız Custom modda, LLT'nin çağrılarıyla | `wmi.txt` (`92549549`), LLT, LenovoLegionLinux | `fan_table.rs`: `write_gate`, `table_bytes`, `write_levels` |
| Fan hızı | hwmon'da fan yok. Yalnız BIOS'un yetenek listesi izin verirse okunur | `hwmon.txt`, `wmi.txt` | `legion_wmi.rs`: `ec_fans` |
| Fan tam hız | Açık | DSDT (`0x04020000`) | `legion_wmi.rs`: `fullspeed_probe` |
| CPU, SSD, RAM, Wi-Fi sıcaklıkları | Destekleniyor (coretemp, nvme, spd5118, iwlwifi) | `hwmon.txt` | ortak hwmon kodu, değişmedi |
| iGPU modu, Over Drive | Açık: BIOS destek bildirirse | DSDT (WMAA) | `legion_wmi.rs`: `set_igpu_mode`, `set_panel_od` |
| GPU modu (MUX) | Kapalı: BIOS destek sorusuna 1 yerine 2 yanıtı veriyor, 2'nin anlamı doğrulanmadı (LLT 0'dan büyük her yanıtı destek sayar) | DSDT (WMAA 0x28) | `legion_wmi.rs`: `set_gpu_mode` |
| Anında açılış, kapakla açılış, Win ve dokunmatik kilidi | Açık: yalnız BIOS'un yetenek listesinde olanlar gösterilir | DSDT | `legion_wmi.rs`: `wmae_toggle_set` |
| Logo ışığı, beyaz klavye ışığı seviyesi | Açık: BIOS o ışığı bildiriyorsa | DSDT (WMAF) | `legion_wmi.rs`: `light_offered` |
| Klavye RGB | ITE 048D:C985 ve 048D:C103 var, rapor boyu arşivde yok. Çalışırken HID tanımından belirlenir | `lspci.txt`, `hid-report-descriptors.tsv` | `centurion-spectrum`: `is_spectrum_candidate`, `zone4` |
| Şarj türü | Destekleniyor: Standard, Long_Life | `charge.txt` | `legion-profile-helper.rs`: `charge_type` |
| Fn kilidi, kamera, USB şarjı | Kernel dosyaları var, değerleri arşivde yok. Ortak kod kullanılır | `interfaces.tsv` (VPC2004:00) | `legion-profile-helper.rs`: `IDEAPAD_KEYS` |
| Pil kapasitesi, döngü | Destekleniyor: 72,4 / 80 Wh, 108 döngü | `charge.txt` | ortak pil kodu, değişmedi |
| Açılış logosu | Yalnız UEFI değişkeni varsa. Arşivde bilgisi yok | yok | `bootlogo.rs`: `set` |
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

## PL1 ve PL2

Bu belgenin ilk hâli PL1 ve PL2'nin kernel üzerinden yazılabildiğini söylüyordu; bu yanlıştı. BIOS, PL1'i `0x01020000`, PL2'yi `0x01010000`
numarasıyla tanır. Kernel 6.18 numaraya güç modunu da ekler (Custom'da `0x0102FF00`, `0x0101FF00`); BIOS bunu tanımaz, okuma 0 döner, yazma
hata vermeden kaybolur. Centurion bu yüzden LLT gibi doğru numarayı kullanır, aralığı kernelden alır, yazdığını geri okur ve tutmazsa eski
değeri geri yazar. Okunan değer 0 ise hiçbir şey yazmaz.

## Doğrulanamayan noktalar

- Dört yeni sınırın (`ppt_cpu_cl`, `cpu_temp`, `gpu_temp`, `gpu_nv_ac_offset`) numaraları ve aralık listesi KWCN54WW'nin tablolarından okundu. KWCN47WW'de
  aynı olduğu, iki DSDT'nin karşılaştırmasına dayanır.
- KWCN47WW'nin fan tablosunu kabul edip fanlara uyguladığı. Geri okuma yalnız tablonun saklandığını gösterir; fanların uyduğunu 7. adım gösterir.
- Yazılan sınırların CPU ve GPU'ya gerçekten uygulandığı. DSDT değerin EC'ye verildiğini gösterir, EC'nin ne yaptığını göstermez.
- `performance` profili. Kernel 6.18'in `lenovo-wmi-gamezone` sürücüsü, `balanced-performance` seçeneği varsa `performance`'ı Extreme moduna çevirir;
  normal Performance modu `balanced-performance`'tır. Centurion ikisini anlamlarıyla (Extreme ve Performance) gösterir, kernele kernelin adını yazar. Extreme'in bu modelde güvenli olduğu doğrulanmadı.

## Cihaz testi

Önce salt okunur:

1. Ana sayfa > "Device info…": model 82WK, BIOS KWCN47WW ve WMI blokları görünmeli; "read-only" notu görünmemeli.
2. Fan eğrisi penceresini açın: 10 seviye okunmalı. "Still empty" derse Custom'a geçip yeniden okuyun. Custom dışında kaydetmek reddedilmeli.
3. `acpi_call` yüklüyken Firmware sekmesi: PL1 ve PL2 0'dan büyük olmalı (varsayılanlar 70 ve 119 W), PL3 yazılamamalı. PL1 veya PL2 0 ise
   ya da okunamıyorsa 6. adımı atlayın.

Sonra yazma, adaptör takılıyken ve sıcaklığı izleyerek:

4. `low-power` ile `balanced` arasında geçin, geri okunan profil aynı olmalı.
5. Custom'a geçin, okunan bütün değerleri not edin.
6. PL1'i 5 W düşürün, geri okunan değer aynı olmalı; sonra eski değeri yazın. PL2, cTGP ve Dynamic Boost için de birer adım düşürüp geri alın.
   Yeni dört sınır için: gösterilen aralık yukarıdaki v54 değerlerine benzemeli, sonra her birini bir adım düşürüp geri alın. Toplam güç payını yükseltmeyin.
7. Fan eğrisi, Custom'da: okunan eğriyi not edin, yalnız son adımı bir seviye yükseltip kaydedin ve yeniden okuyun. Sonra bütün adımları 9 yapın:
   fanlar 30 saniye içinde yaklaşık 4400/4600 RPM'e çıkmalı. Çıkmazsa notunuzdaki eğriyi geri yazın. Fan tam hızı da açıp kapatın.
8. Şarj türünü Long_Life yapıp Standard'a geri alın.
9. `balanced-performance`'ı deneyin. `performance`'ı (Extreme) en sona bırakın; ilk denemede fan hızı ve sıcaklığı izleyin.
10. Over Drive ve anahtarları birer birer açıp kapatın. iGPU modunu en son deneyin.
