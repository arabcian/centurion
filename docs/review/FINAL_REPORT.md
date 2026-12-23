# Centurion kod incelemesi — son rapor (2026-11-28)

Dal: `experimental`. Ayrıntılı bulgular, okunan dosyalar ve satır aralıkları `REVIEW_LOG.md`'de; açık konular `HANDOVER.md`
bölüm 4'te. Bu rapor üç oturumun özetidir.

## 1. Kapsam ve derinlik

| Aşama | Kapsam | Derinlik |
|---|---|---|
| 1–8 | centurion-helpers (ortak altyapı, tune, nvcurve, Intel UV, Ryzen/WMI/fwattr, amdgpu/dgpu/nvreg/fan/ışık, autotune, kalibrasyon, bench/stability/gamemode/boot, yedek/sysadmin, ağ) | Kod kısımları satır satır; ölçüm / istatistik katsayıları ve donanım yazma sırası alan kararı olarak değerlendirilmedi |
| 9 | teşhis / sağlık modülleri | Satır satır |
| 10 | cpustress, gpustress | Satır satır (cowork risk kalıplarıyla) |
| 11 | GUI çekirdek (privileged, main, mainwindow, dbusapi, unlock, telemetri …) | Satır satır, yerleşim kodu tarandı |
| 12a–14 | Donanım sekmeleri, sistem / ağ / yedek sayfaları, sağlık / teşhis sayfaları | Mantık, helper çağrıları, süreçler ve dosya yazımları satır satır; yerleşim kodu tarandı |
| 15 | Kalan 73 GUI dosyası (~19.7k satır) | Oturum 3: risk kalıplarıyla tarandı. Oturum 4: helper / süreç / dosya yazan (G1), sistem G/Ç'si yapan ve dış veri ayrıştıran dosyalar satır satır (~10,8k satır); kalan görünüm / rapor kodu (~8,9k satır, 25 dosya) yalnızca hedefli taramayla (REVIEW_LOG Aşama 15 derin) |

## 2. Uygulanan değişiklikler

Hepsi önce/sonra tüm doğrulamalar yeşilken, ayrı commit'lerle. "Onaylı" = kırmızı çizgi alanı, kullanıcı onayıyla.

| # | Commit | Değişiklik |
|---|---|---|
| F1.1 | 5927aaf içinde (geçmiş yeniden yazıldı) | distro sorgusu zaman aşımında `kill_reap`, takılan okuyucu join edilmiyor |
| F1.2 | `7103c33` | outcomes.json kilitli oku-değiştir-yaz |
| F1.3–F1.7 | `aaa6f01` `9f8cb18` `d9f5ca5` `a590cdf` `538f2b9` | unlock sağlamlaştırmaları, distro `trusted_path`, `FdLock` ödünç alma (onaylı) |
| F2.1–F2.4 | `fc31e8b` `712d795` `553837d` `bdde6b6` | irqbalance taraması, baseline takma adları, guard'ın yeni süreç olarak başlatılması, `close_range` (F2.2–F2.4 onaylı) |
| F3.1–F3.4 | `c249cca` `e5d63d6` `81d7f55` `5255ff0` | nvcurve süreç/boru, ortak kalibrasyon tutucu, sınırlı yapılandırma okuma, ortak günlük (onaylı) |
| F4.1–F4.3 | `34bbec0` `9a9b843` `1e85319` | Intel UV izleme akışı watchdog'u, stok kaydı kilidi, güvenilir cpustress (onaylı) |
| F5.1, F5.4 | `f571647` `08fcbd2` | firmware helper kalibrasyon tutucusu, renk ayrıştırma (onaylı) |
| F6.1 | `271b502` | autotune doc yorumları |
| F6.3, F6.5 | `b662048` `43bee2a` | autotune `--save` süreç başına geçici dosya; calibrate `--oat` `cal.save()` (onaylı) |
| F6.9, F6.10 | `a6f2d67` `dfb8f08` | stability tek kilit; bozuk bootguard durumu ön ayarları duraklatır (onaylı) |
| F7.1–F7.3, F7.5 | `5da27bd` `fe6e3e3` `c1d248b` `ccc0bcf` `b9c7027` | sysctl / udev yasak listeleri, udev ad çözme, geri yüklenen açılış dosyalarının denetimi (onaylı) |
| F8.1, F8.3 | `63d5077` `14b08ad` | trafik defteri geri okuma, sayım hatasında kural yeniden yükleme (F8.3 onaylı) |
| F9.4 | `06941f4` | health_nvme nvme-cli'yi yalnızca `trusted_path`'ten (onaylı) |
| UI-1 | `5469208` | Experimental: renkli / nötr gezinme ikonu tercihi (kullanıcı isteği) |
| F14.1 | `dbfafa1` | S18: çekirdek yapılandırması (zcat) GUI iş parçacığı dışında okunuyor (oturum 4, ayrı görev) |
| F12.1 | `62947de` | Optimizations / CPU Curve / Intel UV mesaj kutuları ve durum satırları `tr()` + Türkçe TS (oturum 4, ayrı görev) |
| F15.4 | `5d14a10` | memtestbox: BIOS zamanlamaları okunurken boyut / süre seçimi kilitli (oturum 4) |

İnceleme dışı GUI işleri (oturum 2, kullanıcı isteği): `4dd0c89`, `bfb3ee9`, `c0d4d3f` (HANDOVER 3b).

## 3. Bekleyen onaylar

- **F15.2** (`cpustressbox.cpp:280`, kırmızı çizgi 2): "CO validation" ön ayarının bazı değerleri yazılamazsa GUI açılan oyun oturumunu tutulmuyor sayıyor; test bitince `release` gitmiyor, ayar Centurion kapanana dek kısmen uygulanmış kalıyor ve not yanlış ("bir oyun tutuyor"). Önerilen GUI düzeltmesi REVIEW_LOG'da. Sonradan düzeltildi (`cpustress::presetApply`).

Önceki oturumların kırmızı çizgi soruları cevaplandı. Değişiklik önerilmeden kapanan bilgi bulguları REVIEW_LOG "Bulgular"
tablolarında (F2.5, F3.5, F4.4, F5.2, F5.3, F5.5–F5.8, F6.2, F6.4, F6.6–F6.8, F6.11, F7.4, F8.2, F8.4–F8.6, F9.1–F9.3, F9.5,
F10.1, F11.1, F11.2, F12.2, F12.3, F15.1, F15.3, F15.5–F15.8).

İstenirse ayrı iş olarak yapılabilecekler (ayrıntı ve başlangıç metni: `FOLLOWUP_TASKS.md`):

- **F12.1 çeviri:** optimizetab / ryzentab / inteltab mesaj kutusu, diyalog ve durum / günlük metinleri. **Yapıldı (oturum 4,
  `62947de`)**. Bilinçli olarak kalan: CPU Curve ve Intel UV sayfalarının widget metinleri ve optimizetab Oyun başlatma bölümü
  (~350 metin, kapsam dışı bırakıldı; ayrıntı REVIEW_LOG F12.1).
- **F14.1:** S18 teşhisinde `/proc/config.gz` açılırken zcat GUI iş parçacığında en çok ~3,6 sn bekletiyordu (yalnızca
  `/boot/config-*` yoksa). **Yapıldı (oturum 4, `dbfafa1`)**: yapılandırma `QThreadPool`'da okunuyor, rapor GUI iş
  parçacığında kuruluyor.

## 4. Ölü kod adayları (silinmedi)

- `tune.rs` `sched_feature_state_for_test` — `#[cfg(test)] pub fn`, çağıranı yok.
- `bin/legion-gpu-helper.rs` kalibrasyon listesindeki `set_gpu_mode` / `set_fw_oc` (bu binary o op'ları sunmuyor).
- `centurion-spectrum`'un çalışma alanında tüketicisi olmayan `pub` API'si: `EffectType::{name, needs_host, has_speed,
  has_direction, has_clockwise, has_colors}`, `Effect::kind`, `per_key_effects`, `KeyMap::{at, unique, zone_of, zone, spans}`,
  `Zone`, `is_perimeter`, `PERIMETER_REAR/FRONT`, `Device::restore_effects_raw`.
- Biçim notu: `nvcurve/src/hal/sensors.rs:13-17` kopuk boş `//!` satırları.

## 5. Mimari gözlemler

- **Yetki sınırı tutarlı:** kök helper'lar girdiyi tipli değerlere ayrıştırıp izin listesiyle sınırlıyor, araçları
  `trusted_path` + temiz ortamla çalıştırıyor, dosyaları O_NOFOLLOW / O_EXCL + rename + dizin fsync ile yazıyor. İnceleme
  boyunca bulunan sapmaların çoğu bu kalıplardan birinin bir yerde eksik kalmasıydı (F1.6, F4.3, F9.4).
- **Donanım yazımı** her yerde "oku → yaz → geri oku, başarısızlıkta ters sırada geri al" biçiminde; hata durumu dürüstçe
  raporlanıyor. Bu kısımlar kırmızı çizgi olarak yalnızca okundu.
- **GUI süreç yönetimi** iki ortak yoldan geçiyor (`privileged::run[UntilExit]`, `userhelper::runProgram`): sabit pkexec yolu,
  çıktı sınırı, uygulamaya bağlı süreç (root kill'i reddedince GUI donmuyor), kaynak çakışması kaydı. Birkaç sekme (ryzentab /
  inteltab izleme akışı, backuppage, cosearch'ün engelleyici sıfırlaması) kendi QProcess'ini kuruyor; kurallar aynı biçimde
  yeniden yazılmış ama ortak kaydın dışında kalıyor.
- **Kopyalar:** `boot_id` (F6.11), ağırlık varsayılanlarının GUI yedek kopyası (Rust ile şu an birebir aynı, elle senkron
  tutuluyor), birkaç pkexec yolu arama döngüsü. Davranış farkı yok; değiştirilirken birlikte güncellenmeleri gerekiyor.
- **Statik Python testleri** kaynakta metin kalıbı arıyor (≈441 assert). Güvenlik niyetini sabitlemede işe yarıyorlar, ama
  davranışı koruyan yeniden düzenlemeleri de kırıyorlar (ör. F9.5: `child.kill()` metni sabit).
- **Çeviri kapsamı** sayfaya göre değişiyor (F12.1): CPU Curve ve Intel UV sayfalarının arayüz metinleri hâlâ İngilizce.

## 6. Test durumu (43bee2a, oturum 3 sonu)

| Komut | Sonuç |
|---|---|
| `cargo test --workspace --locked` | 739 geçti / 0 kaldı / 9 atlandı |
| `cargo clippy --workspace --all-targets --locked -- -D warnings` | temiz |
| GUI (ASAN/UBSAN, offscreen) `ctest` | 77/77 |
| CI'daki 45 `python3` adımı | 45/45 |
| `cargo-deny` | çalıştırılmadı (kurulu değil) |

Otomatik test yazılamayan düzeltmeler (helper'lar Lenovo dışı makinede `init()`'te duruyor, sabit `/var/lib` yolları):
F1.2, F2.3, F4.1, F5.1, F6.3, F6.5, F6.9, F8.3, F9.4 — derleme ve mevcut testlerle doğrulandı, uçtan uca denenmedi.
