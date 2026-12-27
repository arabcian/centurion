# Scenes — 26 Aralık 2026 test sonuçları

Test edilen uzak kod commit'i: `836465564902bf87ffe3414b70efa7c8cb25c22c`. Yerel Git tree: `7ab684cfb782a988d3e1c46d42f3314117f97e41` (uzak tree ile birebir). NVIDIA Curve ve GPU stress eşzamanlı commit'leri dahil. Bu raporun eklenmesi kodu değiştirmez.

## Sonuç

- Qt 6.8.2, GCC 14.2, CMake 3.31.6, Debian 13; Debug (`-O0 -g0`), offscreen; test gerçek C++/Qt motorunu geçici dosyalar ve sahte helper ile çalıştırır.
- `centurion-hometab-test`, `centurion-scenerules-test`, `centurion-scenepolicy-test`, `centurion-sceneexternal-test`, `centurion-sceneicons-test` derlendi.
- `ctest --test-dir build-scenes -R '^(scenes-|scenerules$|scenepolicy$|sceneexternal$|sceneicons$)' -j4 --output-on-failure` — **32/32 geçti, 0 hata, 35.67 saniye**.
- `scenes_audit_static_test.py` 9/9, `tur38_scene_lifecycle_static_test.py` PASS, `scene_wifi_contract_static_test.py` 4/4, `translation_tr_test.py` 6/6.
- `scene_wifi_native_test.py`: 16 terminal sonuç kombinasyonu ve 100.000 yaş/sinyal örneği, normal, O2 ve ASan/UBSan geçti.
- `cohistory_sceneplan_native_test.py`: 49.152 sahne planı, 64 kaynak senaryosu, CO ve operation lease testleri normal ve ASan/UBSan geçti.
- ASan/UBSan için `ASAN_OPTIONS=detect_leaks=0` kullanıldı. Yerelde ptrace kısıtı LeakSanitizer'ın başlamasını engelledi. Qt entegrasyon derlemesi sanitizasyonsuz; GitHub CI sanitizasyonlu derlemesi ayrı ve rapor tarihinde sürüyor.

| ID | Sonuç | Kanıt |
|---|---|---|
| SC-35 | PASS | scenes-regression: geçersiz/boş/iptal/üzerine yazılan bundle, taslak korunur; sahne dosyası değişse de taslak ezilmez. |
| SC-36 | PASS | scenes-regression: onay penceresinde sahne kilitlenir, remove reddedilir, disk ve engine Auto yapılandırması geri gelir. |
| SC-37 | PASS | scenes-regression: kopya her iki Auto kutusunda bulunur; scenes-tab: silinmiş dosya Save ile geri geldiğinde iki kutuya eklenir. |
| SC-38 | PASS | scenes-regression: CO lease setAuto'yu reddeder, checkbox ve resume durumu geri yüklenir. |
| SC-39 | PASS | scenes-log: eski generation etkisiz, sahip generation partial, GPU pending alanı korunur. |
| SC-40 | PASS | scenes-log: başarı, hata, superseded kayıtları; gerçek controller changed sinyaliyle bekleyen efekt iptali; kalıcı geçmiş grup başlığı partial. |
| SC-41 | PASS | scenes-tab: temiz editör harici değişikliği yükler, kirli editör taslağı korur ve çakışan Save reddedilir; scenes-regression: import çakışması ve kopya. |
| SC-42 | PASS (simülasyon) | scenes-regression: farklı liste veren display helper, yeniden gösterim, örtüşen sorgu ve yeni değer listesi. |
| SC-43 | PASS | scenes-regression: nonzero exit, eksik interpreter (FailedToStart), 10 s timeout ve sonrasında başarı. |

## Test sırasında düzeltmeler

- Önceki kodda ReactiveLighting::changed sinyali private olduğu için derleme başarısızdı. Sinyal public gözlemci API'sine taşındı.
- Import sonucu işleyicisi ayrı metoda alındı, boş bundle mevcut Auto ayarlarını yeniden yazmıyor, taslak çakışması açıkça bildiriliyor.
- Execution Log grup başlığı gecikmeli bileşenin terminal sonucunu gösteriyor. Yeni İngilizce hata metinlerine Türkçe karşılıkları eklendi.
- İlk entegrasyon koşusunda 31/32 geçti. Yeni test, komut içeren import için ikinci onay penceresini cevaplamıyordu. Fixture düzeltildi; tekil test geçti, 32/32 tam yeniden koşu geçti. Ardından NVIDIA Curve commit'i dahil son kodda yeniden derleme ve 32/32 koşu başarıyla tamamlandı.

## Yerel ortamda doğrulanamayanlar

`screenportal` Qt test hedefi derlendi ancak private D-Bus başlatılamadı: `Failed to open socket: Operation not permitted`. Basit AF_UNIX socket denemesi de EPERM verdi. Bu test için başarı iddiası yok. GitHub CI: https://github.com/arabcian/centurion/actions/runs/51977066603 (rapor anında devam ediyor).

Gerçek Lenovo Legion/NVIDIA/Wayland cihazı, /dev/dri, LED/backlight ve güç kaynağı sysfs arayüzleri ortamda yok. K-06 ve gerçek ekran/portal izin akışı donanım üzerinde doğrulanmadı. Uygulama özelliklerinin donanım garantisi verilmez. Önceki CI 51976108103 Rust işi Scenes dışındaki `new_coverage_profiles_pass` lavapipe bellek ayırma hatası ile başarısız oldu; bu rapor tüm repo CI'nın yeşil olduğunu iddia etmez.

## Son Qt test kanıtı

```text
 1/32 Test  #26: scenes-fullrule ..................   Passed    9.66 sec
 2/32 Test  #42: scenes-tray ......................   Passed   13.40 sec
 3/32 Test  #30: scenes-regression ................   Passed   13.92 sec
 4/32 Test  #28: scenes-tab .......................   Passed    7.22 sec
 5/32 Test  #21: scenes-hooks .....................   Passed    4.07 sec
 6/32 Test  #19: scenes-lock ......................   Passed    4.53 sec
 7/32 Test  #20: scenes-coverify ..................   Passed    3.24 sec
 8/32 Test  #22: scenes-game ......................   Passed    2.88 sec
 9/32 Test  #44: scenes-approvals .................   Passed    4.16 sec
10/32 Test  #43: scenes-grid ......................   Passed    3.01 sec
11/32 Test  #27: scenes-inherit ...................   Passed    2.74 sec
12/32 Test  #38: scenes-optionswindow .............   Passed    4.07 sec
13/32 Test  #25: scenes-rule ......................   Passed    4.05 sec
14/32 Test  #32: scenes-ruleswindow ...............   Passed    3.44 sec
15/32 Test  #39: scenes-translate .................   Passed    3.55 sec
16/32 Test  #24: scenes-policy ....................   Passed    2.75 sec
17/32 Test  #40: scenes-values ....................   Passed    2.29 sec
18/32 Test  #33: scenes-log .......................   Passed    2.46 sec
19/32 Test  #23: scenes-amd .......................   Passed    2.22 sec
20/32 Test  #34: scenes-limits ....................   Passed    2.92 sec
21/32 Test  #41: scenes-source ....................   Passed   32.95 sec
22/32 Test  #45: scenes-stress ....................   Passed    2.21 sec
23/32 Test  #46: scenes-gputrial ..................   Passed    2.15 sec
24/32 Test  #35: scenes-light .....................   Passed    1.91 sec
25/32 Test  #36: scenes-ryzen .....................   Passed    2.09 sec
26/32 Test #212: sceneicons .......................   Passed    0.05 sec
27/32 Test #132: scenepolicy ......................   Passed    0.01 sec
28/32 Test #131: scenerules .......................   Passed    0.01 sec
29/32 Test #214: sceneexternal ....................   Passed    0.01 sec
30/32 Test  #31: scenes-rules .....................   Passed    0.93 sec
31/32 Test  #29: scenes-import ....................   Passed    1.81 sec
32/32 Test  #37: scenes-options ...................   Passed    0.89 sec
100% tests passed, 0 tests failed out of 32
Total Test time (real) =  35.67 sec

```
