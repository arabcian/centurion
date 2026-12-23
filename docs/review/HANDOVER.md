# Kod incelemesi — devir tablosu (2026-11-28, oturum 3)

Yeni oturum buradan devam eder. Ayrıntılı bulgular, okunan dosyalar ve ölü kod listesi `docs/review/REVIEW_LOG.md`'de.
Dal: `experimental`. Oturum 3'ün son kod commit'i `43bee2a` (yalnızca experimental'da; main `c0d4d3f`'te). Başka araçlar (Codex) da
`main`'e commit atıyor: başlarken iki dalı da `git fetch` et, `git log origin/experimental..origin/main` ile main'de fazladan commit var
mı bak, varsa kullanıcıya sor. Container'ın yerel klonu eskiyse (oturum 3'te ortak geçmişi olmayan b745ba0'dı) uzak dala geç.

## 1. Kurallar (kullanıcının talimatı, özet)

| Kural | Uygulama |
|---|---|
| Önce düşün | Varsayımları yaz; kodun nedeni belirsizse (donanım/firmware geçici çözümü) değiştirme, sor. |
| Sadelik | En az kod; tek kullanımlık soyutlama, spekülatif esneklik, imkânsız durum için hata yönetimi yok. |
| Cerrahi | Her satır bir bulguya bağlı; yetim bıraktığını temizle, önceden var olan ölü kodu silme, raporla. |
| Hedefe dayalı | Önce ve sonra tüm doğrulamalar yeşil; hata düzeltmede önce onu yakalayan test. |
| Kırmızı çizgi 1 | `crates/centurion-helpers` girdi doğrulama / clamp / izin listesi / yetki: yalnızca raporla, onay bekle. |
| Kırmızı çizgi 2 | Firmware/EC/MSR/sysfs/WMI yazan yollarda yazma sırası, zamanlama, trial/revert: değiştirme, raporla. |
| Kırmızı çizgi 3 | polkit, udev, systemd/openrc dosyaları, install.sh/uninstall.sh: dokunma, raporla. |
| Testler | Testleri geçsin diye değiştirme/atlama/silme. `tests/` ve `gui/tests/` Python statik testleri kaynakta kalıp arıyor; kırılırsa dur, sor. |
| Akış | Aşama başına: oku → bulgu tablosu → düşük/orta kırmızı-çizgi-dışı düzeltmeler ayrı commit → doğrula → kırmızı çizgi bulgularını onaya sun → REVIEW_LOG güncelle → push. Aşamalar arasında onay beklemeden devam. |
| Commit | Mesaj sonunda `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>` ve oturum satırı; model kimliği yazma. |

## 2. Doğrulama komutları ve ortam

| Adım | Komut | Son sonuç |
|---|---|---|
| Rust test | `cargo test --workspace --locked` | 739 geçti / 0 kaldı / 9 atlandı (oturum 4: Rust'a dokunulmadı) |
| Clippy | `cargo clippy --workspace --all-targets --locked -- -D warnings` | temiz |
| GUI | `cmake -S gui -B build -DCMAKE_BUILD_TYPE=Debug -DCENTURION_BUILD_TESTS=ON -DCENTURION_SANITIZE=ON -DCENTURION_LTO=OFF && cmake --build build -j3 && QT_QPA_PLATFORM=offscreen ASAN_OPTIONS=detect_leaks=0 ctest --test-dir build --output-on-failure -j2` | 77/77 (oturum 4, `5d14a10`) |
| Python | `grep -oE "run: python3 .*" .github/workflows/ci.yml \| sed 's/^run: //'` ile çıkan 45 komutun hepsi | 45/45 (oturum 4; ayrıca `tests/` + `gui/tests/` altındaki 75 betiğin hepsi geçiyor) |
| cargo-deny | kurulu değil, çalıştırılmadı | — |

Ortam notları: Türkçe ekran görüntüsü için `useradd` + `/home/user` izin değişikliği oturum 4'te otomatik onayda reddedildi; kullanıcıdan izin gerekir. Qt6 paketleri CI'daki apt listesiyle kurulur (yeni konteynerde yeniden gerekir). GUI derlemesini `-j3` ile çalıştır: sınırsız `--parallel` ASAN'lı derlemede 16 GB'ı aşıp OOM'a düşüyor. Helper binary'leri
`init()` içinde Lenovo dışı makineyi reddettiği için uçtan uca çalıştırılamaz; testler birim düzeyinde. ctest seri ~5 dk, `-j2` ~2 dk.
Bellek: bir derleme bitmeden ikincisini başlatma (eski `--parallel` derlemesi arka planda kalıp OOM'a yol açtı).

GUI ekran görüntüsü (gerçek MainWindow, sahte donanım; `docs/REAL-SHELL-FIXTURE.md`). ASAN'lı derleme sandbox'ta
LeakSanitizer yüzünden çöküyor, ayrı sanitizer'sız derleme gerekir; başlatıcı kök kullanıcıyı reddeder:

```bash
cmake -S gui -B /tmp/build-plain -DCMAKE_BUILD_TYPE=Release -DCENTURION_SANITIZE=OFF -DCENTURION_LTO=OFF -DCENTURION_BUILD_TESTS=OFF
cmake --build /tmp/build-plain -j3 --target centurion
apt-get install -y bubblewrap; useradd -M shotuser; mkdir -p /tmp/shots && chmod 777 /tmp/shots
chmod o+rx /home/user /home/user/centurion; chmod -R o+rx /tmp/build-plain
runuser -u shotuser -- python3 tools/real_shell_fixture.py /tmp/build-plain/centurion /tmp/shots/<yeni-ad> \
  --fixture amd-nvidia --mode experimental --lang en --size 1280x800 --theme graphite
```

Çıktıda `page-00.png` Overview, `page-02.png` CPU Curve, `page-03.png` GPU Curve; sıra `manifest.json`'da. Her çalıştırma
yeni bir klasör ister.

## 3. Tamamlanan aşamalar

| Aşama | Durum | Uygulanan commit'ler (bulgu) |
|---|---|---|
| 0 | plan onaylandı | — |
| 1 helpers ortak | tamam | F1.1–F1.7 |
| 2 tune | tamam | F2.1–F2.4 |
| 3 nvcurve | tamam | F3.1–F3.4 |
| 4 Intel UV | tamam | F4.1–F4.3 |
| 5a Ryzen/WMI/fwattr | tamam | F5.1 (onaylı, bu oturum) |
| 5b amdgpu/dgpu/nvreg/cooling/fan/lighting/spectrum | tamam | F5.4 (onaylı, bu oturum) |
| 6a autotune | tamam | F6.1 (doc yorumları) |
| 6b calib | tamam | — |
| 6c bench/stability/cooltest/gamemode/boot | tamam | F6.9 (onaylı, bu oturum) |
| 7 backup/sysadmin/fstab/tarscan | tamam | F7.1, F7.2, F7.3 (onaylı; F7.3 için önce davranışı değiştirmeyen taşıma commit'i); F7.5 (onaylı, oturum 2) |
| 8 netguard/firewall/traffic/wifi | tamam | F8.1 (`63d5077`), F8.3 (onaylı, `14b08ad`); oturum 2'de ayrıca F6.10 (`dfb8f08`), F7.5 (`b9c7027`) |
| 9 teşhis/sağlık | tamam (oturum 3) | F9.4 (onaylı); oturum 3'te ayrıca F6.3, F6.5 (onaylı) |
| 10 cpustress/gpustress | tamam (oturum 3) | — (F10.1 bilgi) |
| 11 GUI çekirdek | tamam (oturum 3) | — (F11.1, F11.2 bilgi) |
| 12a optimizetab | tamam (oturum 3) | — (F12.1, F12.2 bilgi) |
| 12b cosearch/ryzentab/inteltab | tamam (oturum 3) | — (F12.3 bilgi, kırmızı çizgi 2) |
| 12c hometab/nvidiatab/curvepage/amdgputab/fwattrtab | tamam (oturum 3) | — |
| 12d scenes/scenestab/lighting/cooling/fancurve | tamam (oturum 3) | — |
| 13 net/backup/boot/sleep/kernelparams | tamam (oturum 3) | — |
| 14 sağlık / teşhis sayfaları | tamam (oturum 3) | — (F14.1 bilgi) |
| 15 kalan GUI + son rapor | tarama + rapor (oturum 3) | — (F15.1 bilgi); `FINAL_REPORT.md` |

Oturum 1'de onayla uygulananlar (oturum 2'dekiler REVIEW_LOG "Oturum 2'de onayla uygulanan eski bulgular" ve Aşama 8 tablosunda):

| # | Değişiklik | Test |
|---|---|---|
| F5.1 | legion-firmware-helper: `set_gpu_mode`, `set_igpu_mode`, `set_fw_oc`, `set_fw_oc_many` için `refuse_during_calibration` | yok (helper `init()` Lenovo dışında reddediyor); derleme + tüm doğrulamalar |
| F5.4 | `Rgb::parse_hex`: tek isteğe bağlı `#` + tam 6 hex hane | `hex_colour_is_six_hex_digits` (önce kırmızıydı) |
| F6.9 | `stability.rs`: `record` / `on_shutdown` / `on_boot` `helper_lock("exposure")` altında | yarış testi yok; mevcut stability testleri yeşil |
| F7.1 | `SYSCTL_DENY` += `kernel.poweroff_cmd`, `kernel.hotplug` | mevcut red testine iki vaka eklendi (önce kırmızıydı) |
| F7.2 | `fstabcheck::udev_unescape` bayt düzeyinde çözüp UTF-8'e çeviriyor | `udev_names_keep_their_utf8` (önce kırmızıydı) |
| F7.3 | `config_restore_root`: `tune-boot.json` → `tune::clean_values`, `intel-uv-boot.json` → `boot_within_gui_floor`; geçemeyen atlanır, `refused` alanında listelenir, Backup sayfası loglar | `restored_boot_files_pass_the_save_checks` (önce derlenmiyordu) |

## 3b. Oturum 2'deki GUI işleri (inceleme dışı, kullanıcı isteği)

| Commit | Ne |
|---|---|
| `4dd0c89` | main'deki `4bc2069` (GPU Curve, Ryzen, Overview takiplerinin geri alınması) experimental'a cherry-pick |
| `bfb3ee9` | CPU Curve (`ryzentab.cpp`) 58cfc83 öncesine: CCD tabloları yan yana, renkli başlıklar. Overview (`hometab.cpp`) b5ec3cb öncesine: System / Platform & Firmware alt sekmeleri yok, tek liste; butonlu satırlarda (System, Memory) etiket dikeyde ortalı. TR çevirisinden yetim "Platform && Firmware" silindi |
| `c0d4d3f` (main) | experimental → main merge; ağaç experimental ile aynı |

Kullanıcının bu sayfalar için kararı: CPU Curve ve Overview 27 Kasım düzeninde kalacak. 12b/12c aşamalarında `ryzentab` ve
`hometab` incelenirken bu düzeni (sekmesiz CCD kartları, alt sekmesiz donanım listesi) değiştirme.

## 4. Açık kalanlar (karar / test gerektiren)

| # | Yer | Konu | Ne gerekiyor |
|---|---|---|---|
| UI-1 | `experimentalui.h`, `hometab.cpp`, `theme.*` | **Kapandı (oturum 3, `5469208`)**: boyutlar aynı; Experimental Tercihler'de "Colored navigation icons" (`ui/nav_icon_colors`, varsayılan kapalı = nötr). Açıkken d4b9eed öncesi sayfa renkleri; değişiklik `themeChanged` ile yeniden başlatmadan uygulanıyor | — |

| # | Yer | Konu | Ne gerekiyor |
|---|---|---|---|
| F15.2 | `gui/src/cpustressbox.cpp:280` | CO validation ön ayarı kısmen yazılamazsa oyun oturumu bırakılmıyor, not yanlış (kırmızı çizgi 2) | **Düzeltildi** (kodda: `cpustress::presetApply`); ayrıntı REVIEW_LOG Aşama 15 derin |
| F7.5 not | `sysadmin.rs` udev | `TAG+="uaccess"` kabul ediliyor | **Kapandı (oturum 3)**: kullanıcı "kabul kalsın" dedi |
| F8.4 | `netguard.rs:1432` | Açılışta sayım hatası `start_error`'ı eziyor | Test yazılamıyor; bilgi |
| F6.2 | `autotune.rs:1455` | `joint_pass` sonrası `seen` için model yok; ulaşılabilir girdi bulunamadı | Kanıt yoksa dokunma |
| F6.3 | `bin/centurion-autotune.rs` | `--save` geçici dosyası | **Kapandı (oturum 3)**: geçici ada pid eklendi |
| F6.5 | `bin/centurion-calibrate.rs` | `--oat` imza yazımı | **Kapandı (oturum 3)**: `cal.save()` |
| F7.4 | `sysadmin.rs:417` | `config_restore` yasak listesini yeniden çalıştırmıyor | bilgi |
| diğer bilgi notları | REVIEW_LOG "Bulgular" | F2.5, F3.5, F4.4, F5.2, F5.3, F5.5, F5.6, F5.8, F6.4, F6.7, F6.8, F6.11, F8.2, F8.5, F8.6, F6.6, F9.1–F9.3, F9.5, F10.1, F11.1, F11.2, F12.1–F12.3, F14.1, F15.1 | değişiklik önerilmedi (F12.1: çeviri işi, istenirse ayrı görev) |
| ölü kod | REVIEW_LOG "Ölü kod adayları" | `tune.rs` `sched_feature_state_for_test`, legion-gpu-helper kalibrasyon listesindeki iki girdi, spectrum'un tüketicisiz `pub` API'si | Silinmedi; `FINAL_REPORT.md` bölüm 4 |

## 5. Kalan aşamalar

| Aşama | Kapsam | ≈Satır | Not |
|---|---|---:|---|
| (isteğe bağlı) 15 derin | kalan ~110 GUI dosyasının satır satır okunması | ~19.7k | Oturum 3'te yalnızca risk kalıplarıyla tarandı |

## 6. Yeni oturum için başlangıç metni

Ayrı görevler (F12.1, F14.1, Aşama 15 derin okuma) için başlangıç metni ve ayrıntılar: `docs/review/FOLLOWUP_TASKS.md`.


> Centurion kod incelemesine `experimental` dalında devam et. Önce `docs/review/HANDOVER.md` ve
> `docs/review/REVIEW_LOG.md`'yi oku; kurallar ve kırmızı çizgiler orada (bölüm 1). Doğrulama ortamını kur
> (bölüm 2) ve başlangıç durumunu yeniden ölç. İnceleme planı tamamlandı; son rapor `docs/review/FINAL_REPORT.md`. İstenirse Aşama 15'i satır satır oku ya da F12.1 / F14.1'i ayrı görev olarak yap;
> kırmızı çizgi bulgularını ve bölüm 4'teki soruları bana sor.
