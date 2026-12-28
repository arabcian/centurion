# GPU stres testi: gerçek kart ölçümleri (2026-12-26)

RTX 5080 Laptop GPU (0000:01:00.0), sürücü 621.73.07, güç sınırı 125 W (en fazla 175 W), adaptör takılı. Kurulu sürüm 727e803 (46dab48'i içerir, PR 63 ve sonrasını **içermez**). Her satır tek koşudur. Ham günlükler yalnız test edilen bilgisayarda: `/var/tmp/gpustress-gaming.xWZiKz` ve `/var/tmp/gpustress-stock.zWQznJ`.

- **GAMING eğrisi:** 900 mV'ta 2812 MHz (stok 2452, +360), üstü düz; bellek offset'i 0.
- **Stok:** günlükteki son `gpu_curve` kaydı `reset`; NVML'de çekirdek ve bellek offset'i 0.
- CPU Curve Optimizer iki koşuda da aynıydı (EXPERIMENTAL profili).

## Karma test, 300 s

| | GAMING | Stok |
|---|---|---|
| Çıkış | 1, fail | 0, pass |
| Hata | 34, hepsi `classic` (11 geçiş) | 0 |
| İlk hata | 188,5 s; `classic`'in 114,4. GPU saniyesi | yok |
| Geçiş (classic / droop / exact / step) | 1840 / 712 / 311 / 206 | 1722 / 725 / 309 / 197 |
| GPU süresi, s (aynı sıra) | 178,9 / 58,7 / 29,7 / 9,1 | 178,8 / 58,2 / 30,1 / 9,7 |
| Güç ort. / en çok, W | 128,9 / 170,0 | 132,3 / 170,1 |
| Çekirdek saati ort., MHz | 2390 | 2272 |
| En yüksek sıcaklık, °C | 74,5 | 73,7 |
| En uzun gönderim, ms | 119,3 | 134,5 |

GAMING hata zamanları, s (kelime sayısı): 188,517 (4), 189,033 (1), 190,428 (4), 196,639 (2), 211,383 (4), 215,859 (4), 223,768 (4), 223,870 (4), 250,841 (1), 254,487 (4), 258,840 (2). Adresler çoğunlukla dörder kelime aralıklı dörtlü gruplar. İlk hata sırasında saat 2467–2527 MHz, sıcaklık 71 °C idi.

## Tekli yükler, 60 s, GAMING eğrisi

Hepsi çıkış 0, 0 hata, `coverage_complete` true.

| Yük | Güç ort. / en çok, W | Saat ort., MHz | En çok °C | En uzun gönderim, ms | Geçiş | Toplam FMA | rounds |
|---|---|---|---|---|---|---|---|
| classic | 139,1 / 145,1 | 2527 | 72,5 | 118,8 | 907 | sayılmıyor | - |
| power-1 | 128,4 / 162,2 | 2323 | 70,5 | 190,7 | 554 | 4,509e14 | 97033 |
| power-2 | 141,2 / 156,3 | 2506 | 70,8 | 100,1 | 1067 | 4,563e14 | 25491 |
| power-4 | 137,3 / 147,4 | 2563 | 70,6 | 618,2 | 6802 | 3,165e14 | 1255 |
| power-mem64 | 139,6 / 142,0 | 2304 | 63,7 | 200,3 | 601 | 3,735e13 | 1852 |
| power-mem256 | 139,9 / 150,3 | 2047 | 66,6 | 533,6 | 3556 | 1,317e14 | 906 |
| droop-fma-control | 137,8 / 140,6 | 2658 | 73,1 | 112,2 | 596 | 1,200e14 | 1500 |
| droop-fma-barrier | 138,8 / 143,4 | 2650 | 73,4 | 118,1 | 578 | 1,204e14 | 1552 |
| droop-fma | 139,1 / 143,5 | 1818 | 67,2 | 158,8 | 557 | 6,661e13 | 891 |

## Ne söylüyor, ne söylemiyor

- Aynı test stokta temiz, GAMING'de hatalı: eğri büyük olasılıkla kararsız. Koşullar birer kez ölçüldü, kesin kanıt değildir. Bellek offset'i 0 olduğundan bellek hız aşırtması bu hataların sebebi olamaz.
- 60 saniye kısa: `classic` tek başına 60 s temiz geçti, karma testte 114 GPU saniyesi sonra hata verdi.
- Yeni yüklerin `classic`'ten iyi olduğunu gösteren sonuç yok. Çoğu güç sınırına dayandığı için watt karşılaştırması aday seçtirmez.
- `power-4` ve `power-mem256` yavaş bir gönderimden sonra küçülmüş yükle ölçüldü; diğerleriyle karşılaştırılamaz. Kod PR 63'te düzeltildi, kartta yeniden ölçülmedi.
- `power-1` sırasında 9 örnek boyunca kart 1440 MHz ve yaklaşık 57 W'a indi; nedeni bilinmiyor, ortalamaları düşürüyor. Uzun gönderimlerin (618, 534 ms ve önceki 1292 ms) nedeni de bilinmiyor.

## Açık kalanlar

- PR 63 ve sonrasında gelen yükler, VRAM profilleri ve telemetri gerçek kartta bu konuda hiç çalıştırılmadı.
- Düzeltilmiş GAMING eğrisiyle en az 15 dakikalık karma test (öneri: eğrinin tamamını 45 MHz düşürerek başla; tahmindir).
- Çekirdek ve bellek offset'ini ayrı ayrı sıfırlayan ayırma testleri (+390 / +3000 koşusu için).
- AMD ve Intel ekran kartları.
