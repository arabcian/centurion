# Lenovo dizüstülerinde GPU güç limitleri (PSREF)

Kaynak: Lenovo PSREF, modellerin kendi "Spec" PDF'leri. Derleme tarihi: 2027-01-01. Bu belge yalnız başvuru içindir; program bu sayıları kullanmıyor, sınırı makinenin kendisinden okuyor.

- [Kısa sonuç](#kısa-sonuç)
- [Program bugün sınırları nereden alıyor](#program-bugün-sınırları-nereden-alıyor)
- [TGP ile cTGP aynı sayı değil](#tgp-ile-ctgp-aynı-sayı-değil)
- [Legion](#legion) · [LOQ](#loq) · [IdeaPad Gaming](#ideapad-gaming) · [ThinkBook](#thinkbook)
- [Belgenin sınırları](#belgenin-sınırları)

## Kısa sonuç

Aynı GPU her modelde aynı gücü almıyor. Üst sınır GPU adına değil modele göre tutulmalı. PSREF'teki en yüksek TGP, watt:

| GPU (Laptop) | Legion | LOQ | IdeaPad Gaming | ThinkBook |
|---|---|---|---|---|
| RTX 5090, 5080 | 175 | | | |
| RTX 5070 Ti | 140 | | | |
| RTX 5070 | 115 | 115 | | 115 |
| RTX 5060 | 115 (16IAX10: 105) | 65–115 | | 115 |
| RTX 5050 | 115 | 65–115 | | |
| RTX 4090, 4080 | 175 | | | |
| RTX 4070 | 115–140 | 115 | | |
| RTX 4060 | 105–140 | 105–115 | | 115 |
| RTX 4050 | 100–140 | 65–105 | 85 | 95–115 |
| RTX 3080 Ti / 3080 | 175 / 165 | | | |
| RTX 3070 Ti | 140–150 | | | |
| RTX 3070 | 100–150 | | | |
| RTX 3060 | 100–140 | | 90–105 | 75–80 |
| RTX 3050 Ti | 90–95 | | 85–90 | 50–65 |
| RTX 3050 | 95 | 65–95 | 85–90 | 50–65 |
| RTX 2050 | | 65–70 | 70 | 50–70 |

Başta hatırlanan değerlerle karşılaştırma:

- **RTX 5060 ve 5070 140 W değil, 115 W.** PSREF'te 50 serisinden 140 W alan tek kart RTX 5070 Ti. RTX 5050 de 115 W.
- **RTX 4060 ve 4070'te 140 W doğru**, ama bazı modellerde 105–130 W'a iner (Legion 7 16IRX9, Legion 5 15APH9, Slim 5 ve Slim 7'nin çoğu).
- **RTX 3060 ve 3070:** 2022 modellerinde 140 ve 140–150 W, 2021 modellerinde 130 ve 130–140 W, Legion S7'de 100 W.

## Program bugün sınırları nereden alıyor

Kodda bakılan yer: `crates/centurion-helpers/src/legion_wmi.rs` ve `gui/src/fwattrtab.cpp` (2027.1.0 sonrası).

| Ayar | Çekirdeğin verdiği aralık | Programın kullandığı aralık | Donanımdan mı? |
|---|---|---|---|
| `gpu_nv_ctgp` (cTGP) | yok (min = max = 0) | 5 W … BIOS'un `LENOVO_DISCRETE_DATA` listesindeki en yüksek değer, `nvidia-smi` Max Power Limit − Dynamic Boost tavanını aşmadan. Liste yoksa 5 W … Max Power Limit − 25 W, en çok 150 W | Evet. Liste yoksa üst sınır NVIDIA sürücüsünden; GPU uyurken önbellekten |
| `gpu_nv_ppab` (Dynamic Boost tavanı) | yok | 0 W … BIOS'un listesindeki en yüksek değer; liste yoksa 1–25 W | Evet. Liste yoksa sabit |
| `gpu_nv_cpu_boost` (Dynamic Boost tabanı) | yok | 0 W … BIOS'un listesindeki en yüksek değer (16IRX8 hariç, orada yazılmaz); liste yoksa 1–25 W | Evet. Liste yoksa sabit |
| `ppt_pl1_tau`, `cpu_temp`, `gpu_temp` | modele göre | çekirdek aralık vermiyorsa ve BIOS listeliyorsa `acpi_call` ile yazılır | Evet: BIOS'un kendi listeleri (`LENOVO_DISCRETE_DATA`, `LENOVO_CAPABILITY_DATA_01`) |
| `ppt_cpu_cl`, `gpu_nv_ac_offset` | modele göre | yalnız Legion Pro 5 16IRX8'de `acpi_call` ile yazılır | Evet: BIOS'un kendi listeleri (`LENOVO_DISCRETE_DATA`, `LENOVO_CAPABILITY_DATA_01`) |

Liste varsa yalnız üst sınırı verir, çünkü içindeki değerler Lenovo'nun kendi adımlarıdır: cTGP 5 W'tan, Dynamic Boost 0 W'tan başlayarak 1 W adımlarla
yazılır ve her yazma geri okunur. 2027.1.0'a kadar liste yalnız 16IRX8'de okunuyordu, öteki modellerde Dynamic Boost sabit 1–25 W'tı ve cTGP'nin
üst sınırı hep 25 W çıkarılarak bulunuyordu. Hangi modellerin BIOS'unda listenin dolu olduğu henüz bilinmiyor.
Çekirdeğin düzgün aralık verdiği ayarlar (`ppt_pl1_spl` gibi) bundan etkilenmez, onların sınırı donanımdan gelir.

## TGP ile cTGP aynı sayı değil

Sayılar, PSREF'teki TGP'nin Dynamic Boost dahil en yüksek güç olduğunu gösteriyor. Programdaki `gpu_nv_ctgp` ise Dynamic Boost hariç taban güçtür. NVIDIA'nın
[karşılaştırma sayfası](https://www.nvidia.com/en-us/geforce/laptops/compare/) tabanın üst ucunu "GPU Subsystem Power" adıyla verir. Aradaki fark:

| GPU (Laptop) | NVIDIA taban aralığı | PSREF'te görülen en yüksek TGP | Fark (Dynamic Boost payı) |
|---|---|---|---|
| RTX 5090 | 95–150 W | 175 W | 25 W |
| RTX 5080 | 80–150 W | 175 W | 25 W |
| RTX 5070 Ti | 60–115 W | 140 W | 25 W |
| RTX 5070 | 50–100 W | 115 W | **15 W** |
| RTX 5060 | 45–100 W | 115 W | **15 W** |
| RTX 5050 | 35–100 W | 115 W | **15 W** |
| RTX 4090 | 80–150 W | 175 W | 25 W |
| RTX 4080 | 60–150 W | 175 W | 25 W |
| RTX 4070, 4060, 4050 | 35–115 W | 140 W | 25 W |

Fark sütunu iki kaynağın çıkarmasıdır, ikisi de bu sayıyı açıkça yazmaz. Destekleyen üç bulgu:

- PSREF, ThinkBook 16p G2 ACH için "Total graphics power is up to 75W with Dynamic Boost 2.0" der.
- Koddaki RTX 5080 notu aynı hesabı verir: 175 − 25 = 150 W.
- 16IRX8 testlerindeki cTGP listesi 115 W'ta biter; PSREF o modele 140 W yazar: 140 − 25 = 115 W.

**Programa etkisi (donanımda denenmedi):** Program, BIOS'un listelediği en yüksek Dynamic Boost değerini çıkarır. RTX 5050, 5060 ve 5070'te liste 15 W'ta
bitiyorsa cTGP üst sınırı 100 W olur. Liste yoksa sabit 25 W çıkarılır ve sınır 90 W'ta kalır.

## Legion

Model adı, DMI'daki `product_version` ile aynıdır ("Legion Pro 5 16IRX8"). Sayılar watt. "—": PSREF değer yazmıyor. Adaptör sütunu PSREF'in o model için
saydığı bütün adaptörlerdir; hangi GPU'nun hangisiyle geldiği yazmaz.

### 2026 (Gen 11)

| Model | GPU: TGP (W) | Adaptör (W) |
|---|---|---|
| Legion 5 15IPH11 | RTX 5050: 115 · RTX 5060: 115 | 245 |
| Legion 5 15AGP11 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070 12 GB: 115 | 245 |
| Legion 5 15AHP11 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070 8 GB: 115 | 245 |
| Legion 5 15IAX11 | RTX 5060: 115 · RTX 5070 12 GB: 115 | 245 |
| Legion 7 16AGP11 | RTX 5060: 115 · RTX 5070 12 GB: 115 | 245 |
| Legion 7 15ASH11 | Radeon 8060S (tümleşik): — | 180 |

### 2025 (Gen 10)

| Model | GPU: TGP (W) | Adaptör (W) |
|---|---|---|
| Legion 5 15IRX10 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070: 115 | 170, 245 |
| Legion 5 15IAX10 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070: 115 | 245 |
| Legion 5 15AHP10 | RTX 5050: 115 · RTX 5060: 115 | 170, 245 |
| Legion 5 15AKP10 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070: 115 | 245 |
| Legion 5 16IAX10 | RTX 5060: **105** | 245 |
| Legion Pro 5 16IRX10 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070 8/12 GB: 115 | 245 |
| Legion Pro 5 16IAX10 | RTX 5060: 115 · RTX 5070 8/12 GB: 115 | 245 |
| Legion Pro 5 16IAX10H | RTX 5070 Ti: 140 | 300 |
| Legion Pro 5 16ADR10 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070 8/12 GB: 115 | 245 |
| Legion Pro 5 16AFR10 | RTX 5060: 115 · RTX 5070 8/12 GB: 115 | 245 |
| Legion 7 16IAX10 | RTX 5060: 115 · RTX 5070 8/12 GB: 115 | 245 |
| Legion Pro 7 16IAX10H | RTX 5070 Ti: 140 · RTX 5080: 175 · RTX 5090: 175 | 400 |
| Legion Pro 7 16AFR10H | RTX 5070 Ti: 140 · RTX 5080: 175 | 300, 400 |
| Legion 9 18IAX10 | RTX 5080: 175 · RTX 5090: 175 | 400 |

### 2024 (Gen 9)

| Model | GPU: TGP (W) | Adaptör (W) |
|---|---|---|
| Legion 5 15IRX9 | RTX 4060: 140 | 230 |
| Legion 5 16IRX9 | RTX 4050: 140 · RTX 4060: 140 · RTX 4070: 140 | 230, 300 |
| Legion 5 15APH9 | RTX 4060: **125** | 230 |
| Legion Slim 5 16AHP9 | RTX 4050: **100** · RTX 4060: 140 · RTX 4070: 140 | 170, 230 |
| Legion Slim 5 16ARP9 | RTX 4060: **125** · RTX 4070: 140 | 170, 230 |
| Legion Pro 5 16IRX9 | RTX 4050: 140 · RTX 4060: 140 · RTX 4070: 140 | 300 |
| Legion 7 16IRX9 | RTX 4060: **130** · RTX 4070: **130** | 230 |
| Legion Pro 7 16IRX9H | RTX 4080: 175 · RTX 4090: 175 | 330 |
| Legion 9 16IRX9 | RTX 4080: 175 · RTX 4090: 175 | 140, 330 |

### 2023 (Gen 8)

| Model | GPU: TGP (W) | Adaptör (W) |
|---|---|---|
| Legion 5 15ARP8 | RTX 4060: 140 | 230 |
| Legion Slim 5 14APH8 | RTX 3050 6 GB: 95 · RTX 4050: **105** · RTX 4060: **105** | 170 |
| Legion Slim 5 16APH8 | RTX 4050: **100** · RTX 4060: 140 · RTX 4070: 140 | 170, 230 |
| Legion Slim 5 16IRH8 | RTX 3050 6 GB: 95 · RTX 4050: **100** · RTX 4060: **125** · RTX 4070: 140 | 170, 230 |
| Legion Slim 7 16APH8 | RTX 4060: **115** | 230 |
| Legion Slim 7 16IRH8 | RTX 4050: **115** · RTX 4060: **115** · RTX 4070: **115** | 230 |
| Legion Pro 5 16IRX8 | RTX 4050: 140 · RTX 4060: 140 · RTX 4070: 140 | 230, 300 |
| Legion Pro 5 16ARX8 | RTX 4050: 140 · RTX 4060: 140 · RTX 4070: 140 | 230, 300 |
| Legion Pro 7 16IRX8 | RTX 4070: 140 | 300 |
| Legion Pro 7 16IRX8H | RTX 4080: 175 · RTX 4090: 175 | 330 |
| Legion Pro 7 16ARX8H | RTX 4080: 175 · RTX 4090: 175 | 330 |
| Legion 9 16IRX8 | RTX 4080: 175 · RTX 4090: 175 | 140, 330 |

### 2022 (Gen 7)

| Model | GPU: TGP (W) | Adaptör (W) |
|---|---|---|
| Legion 5 15IAH7 | RTX 3050: 95 · RTX 3050 Ti: 95 | 230 |
| Legion 5 15IAH7H | RTX 3060: 140 · RTX 3070: 140 · RTX 3070 Ti: 140 | 230, 300 |
| Legion 5 15ARH7 | RTX 3050: 95 · RTX 3050 Ti: 95 | 230 |
| Legion 5 15ARH7H | RTX 3060: 140 · RTX 3070: 140 · RTX 3070 Ti: 140 | 230, 300 |
| Legion 5 Pro 16IAH7 | RTX 3050 Ti: 95 | 230 |
| Legion 5 Pro 16IAH7H | RTX 3060: 140 · RTX 3070: 150 · RTX 3070 Ti: 150 | 300 |
| Legion 5 Pro 16ARH7 | RTX 3050 Ti: 95 | 230 |
| Legion 5 Pro 16ARH7H | RTX 3060: 140 · RTX 3070: 150 · RTX 3070 Ti: 150 | 230, 300 |
| Legion 7 16IAX7 | RTX 3070 Ti: 150 · RTX 3080 Ti: 175 | 300 |
| Legion 7 16ARHA7 | Radeon RX 6700M: — · RX 6850M XT: — | 230, 300 |
| Legion S7 16IAH7 | RTX 3050 Ti: 95 · RTX 3060: **100** · RTX 3070: **100** | 170, 230 |
| Legion S7 16ARHA7 | Radeon RX 6600S: — · RX 6800S: — | 170, 230 |

### 2021 (Gen 6)

| Model | GPU: TGP (W) | Adaptör (W) |
|---|---|---|
| Legion 5 15ACH6, 15ITH6 | GTX 1650: — · RTX 3050: 95 · RTX 3050 Ti: 95 | 230 |
| Legion 5 17ACH6 | GTX 1650: — · RTX 3050: 95 | 230 |
| Legion 5 17ITH6 | RTX 3050: 95 · RTX 3050 Ti: 95 | 230 |
| Legion 5 15ACH6H, 17ACH6H, 15ITH6H | RTX 3060: 130 · RTX 3070: 130 | 230, 300 |
| Legion 5 17ITH6H | RTX 3060: 130 | 230, 300 |
| Legion 5 15ACH6A | Radeon RX 6600M: — | 230, 300 |
| Legion 5 Pro 16ACH6 | RTX 3050: 95 · RTX 3050 Ti: 90 | 230 |
| Legion 5 Pro 16ITH6 | RTX 3050: 95 · RTX 3050 Ti: 95 | 230 |
| Legion 5 Pro 16ACH6H, 16ITH6H | RTX 3060: 130 · RTX 3070: 140 | 230, 300 |
| Legion 7 16ACHg6, 16ITHg6 | RTX 3060: 130 · RTX 3070: 140 · RTX 3080: 165 | 300 |
| Legion S7 15ACH6 | RTX 3050 Ti: 90 · RTX 3060: **100** | 170, 230 |

### 2020 (Gen 5)

PSREF bu yılın sayfalarında TGP yazmıyor.

| Model | GPU | Adaptör (W) |
|---|---|---|
| Lenovo Legion 5 15IMH05H | GTX 1660 Ti · RTX 2060 | 230 |
| Lenovo Legion 7 15IMH05 | GTX 1660 Ti · RTX 2060 · RTX 2070 Max-Q · RTX 2070 SUPER Max-Q · RTX 2080 SUPER Max-Q | 230 |
| Lenovo Legion 7 15IMHg05 | RTX 2060 · RTX 2070 Max-Q · RTX 2070 SUPER Max-Q · RTX 2080 SUPER Max-Q | 230 |
| Lenovo Legion S7 15IMH5 | GTX 1650 Ti · GTX 1660 Ti Max-Q · RTX 2060 Max-Q | 170, 230 |

## LOQ

LOQ 15IRX9, 15AHP9 ve 15ARP9 sayfalarında şu not var: "The actual TGP may depend on system configuration. System configured with 170W power adapter,
TGP will be 105W. System configured with 230W power adapter, TGP will be 115W." Aynı model ve GPU'da bile sınır adaptöre göre değişiyor.

| Model | Yıl | GPU: TGP (W) | Adaptör (W) |
|---|---|---|---|
| LOQ 15IPH11 | 2026 | RTX 5050: 115 · RTX 5060: 115 (1) | 245 |
| LOQ 15AHP11 | 2026 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070 8 GB: 115 | 245 |
| LOQ Essential 15IRX11, 15ARP11 | 2026 | RTX 5050: 65 · RTX 5060: 65 | 135 |
| LOQ 15IRX10 | 2025 | RTX 5050: 100 · RTX 5060: 100 · RTX 5070 8/12 GB: 115 | 170, 245 |
| LOQ 17IRX10 | 2025 | RTX 5050: 115 · RTX 5060: 115 · RTX 5070 8/12 GB: 115 | 245 |
| LOQ 15AHP10 | 2025 | RTX 5050: 100 · RTX 5060: 100 | 170, 245 |
| LOQ 15ARP10E | 2025 | RTX 3050 6 GB: 65 · RTX 3050A: 65 · RTX 4050: 65 | 135 |
| LOQ 15IRX9 | 2024 | RTX 3050 6 GB: 95 · RTX 3050A: 65 · RTX 4050: 105 · RTX 4060: 105/115 (2) | 170, 230 |
| LOQ 15AHP9 | 2024 | RTX 3050 4/6 GB: 95 · RTX 4050: 105 · RTX 4060: 105/115 (2) | 170, 230 |
| LOQ 15ARP9 | 2024 | RTX 3050 6 GB: 95 · RTX 3050A: 65 · RTX 4050: 105 · RTX 4060: 105 · RTX 4070: 115 (2) | 135, 170, 230 |
| LOQ 15IAX9 | 2024 | RTX 2050: 65 · RTX 3050 6 GB: 95 · RTX 4050: 105 · RTX 4060: 105 | 135, 170 |
| LOQ 15IAX9E | 2024 | RTX 2050: 65 · RTX 3050 6 GB: 65 · RTX 3050A: 65 · RTX 4050: 65 | 135 |
| LOQ 15IAX9I | 2024 | Intel Arc A530M: — | 170 |
| LOQ 15IRH8, 16IRH8 | 2023 | RTX 2050: 70 · RTX 3050 6 GB: 95 · RTX 4050: 95 · RTX 4060: 115 | 135, 170, 230 |
| LOQ 15APH8, 16APH8 | 2023 | RTX 3050 6 GB: 95 · RTX 4050: 95 · RTX 4060: 115 | 135, 170, 230 |

1. PSREF burada 115 W'ın yanına 1500 ve 1455 MHz boost yazıyor; bu saatler LOQ Essential 15IRX11'de 65 W ile geçiyor. İki sayıdan biri hatalı
   olabilir.
2. PSREF'in tablosunda yazan değer RTX 4060 için 115 W; 105 W, 170 W adaptörle gelen yapılandırmadır.

## IdeaPad Gaming

| Model | Yıl | GPU: TGP (W) | Adaptör (W) |
|---|---|---|---|
| IdeaPad Gaming 3 15IAH7, 16IAH7 | 2022 | RTX 3050: 85 · RTX 3050 Ti: 85 · RTX 3060: 105 | 135, 170, 230 |
| IdeaPad Gaming 3 15ARH7 | 2022 | RTX 2050: 70 · RTX 3050 4/6 GB: 85 · RTX 3050 Ti: 85 · RTX 4050: 85 | 135, 170 |
| IdeaPad Gaming 3 16ARH7 | 2022 | RTX 3050: 85 · RTX 3050 Ti: 85 | 135, 170 |
| IdeaPad Gaming 3 15ACH6 | 2021 | GTX 1650: — · RTX 2050: — · RTX 3050: 85 · RTX 3050 Ti: 85 · RTX 3060: 90 | 135, 170 |
| IdeaPad Gaming 3 15IHU6 | 2021 | GTX 1650: — · RTX 2050: — · RTX 3050: 90 · RTX 3050 Ti: 90 | 135, 170 |
| IdeaPad Gaming 3 15ARH05, 15IMH05 | 2020 | GTX 1650: — · GTX 1650 Ti: — | 135 |

## ThinkBook

PSREF'te bulunan, ayrı NVIDIA GPU seçeneği olan modeller.

| Model | GPU: TGP (W) | Adaptör (W) |
|---|---|---|
| ThinkBook 16p G6 IAX | RTX 5060: 115 · RTX 5070 8/12 GB: 115 | 300 |
| ThinkBook 16p G6 ADR | RTX 5060: 115 | 300 |
| ThinkBook 16p G5 IRX | RTX 4050: 95 · RTX 4060: 115 | 230, 300 |
| ThinkBook 16p G4 IRH | RTX 4050: 115 · RTX 4060: 115 | 230 |
| ThinkBook 16p G3 ARH | RTX 3060: 80 | 170, 230 |
| ThinkBook 16p NX ARH | RTX 3050: 65 · RTX 3050 Ti: 65 | 135 |
| ThinkBook 16p G2 ACH | RTX 3060: 75 | 230 |
| ThinkBook 15p G2 ITH | GTX 1650: 50 · RTX 3050: 50 · RTX 3050 Ti: 50 | 135 |
| ThinkBook 15p IMH | GTX 1650 Max-Q: — · GTX 1650 Ti Max-Q: — | 135 |
| ThinkBook 16 G4+ ARA | RTX 2050: 70 | 100 |
| ThinkBook 14 G4+ ARA | RTX 2050: 60 | 100 |
| ThinkBook 14 G4+ IAP, 16 G4+ IAP | RTX 2050: 50 | 65, 100 |
| ThinkBook 14 G4 IAP, 15 G4 IAP | MX550: — | 65 |
| ThinkBook 14 G2 ITL, 15 G2 ITL | MX450: — | 65 |

## Belgenin sınırları

- PSREF bir modelin satılabildiği en yüksek TGP'yi yazar. Elindeki makinenin sınırını kesin olarak ancak `nvidia-smi -q -d POWER` ve BIOS listeleri söyler.
- PSREF işlemcinin güç sınırlarını (PL1, PL2) ve Dynamic Boost payını yazmaz. AMD Radeon ve Intel Arc için TGP de yazmaz.
- Model listesi PSREF aramasıyla çıkarıldı, tam olduğu güvence altında değil. Çin'e özel adlar (Legion Y7000P, Y9000P, R9000P gibi) aranmadı.
- Sayfalar otomatik okundu, bazıları en çok birkaç ay önceki kopyalardan. Ortalamadan sapan dört model (Legion 5 16IAX10, Legion 5 15APH9,
  Legion Slim 5 16APH8, ThinkBook 16p G5 IRX) ikinci kez okundu ve aynı çıktı; ötekiler bir kez okundu.
- PSREF kendi içinde de değişiyor: Legion Slim 5 16APH8'in eski HTML sayfası RTX 4060 için 100 W, 5 Şubat 2024 tarihli PDF'i 140 W yazıyor. Tabloda
  PDF'teki değer var.
- Yeni kaynak için adres kalıbı: `https://psref.lenovo.com/syspool/Sys/PDF/<Aile>/<Model>/<Model>_Spec.pdf`, aile `Legion`, `LOQ`, `IdeaPad` ya da
  `ThinkBook`, modelde boşluk yerine `_`, "G4+" yerine `G4plus`. Örnek:
  [Legion Pro 5 16IRX8](https://psref.lenovo.com/syspool/Sys/PDF/Legion/Legion_Pro_5_16IRX8/Legion_Pro_5_16IRX8_Spec.pdf). 2020 ve bazı 2021
  modellerinde ad `Lenovo_Legion_` ile başlar.
