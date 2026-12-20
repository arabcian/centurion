# Health Center — devir raporu ve kalan eksikler

**Hedef:** `arabcian/centurion` / `experimental`.  
**İlk sürüm:** 15 Aralık 2026 (`33d2560`). **Güncelleme:** 20 Aralık 2026, `experimental` @ `4620235`.  
**Kaynak belge:** "Centurion Health Center geliştirme önerileri" (`experimental` @ `e604b09`): 55 özellik ve B1–B10 kod bulguları.  
**Güncel özellik belgesi:** [HEALTH_CENTER_FEATURES.md](HEALTH_CENTER_FEATURES.md). **Arayüz testi:** [HEALTH_CENTER_UI_TEST_RESULTS_TR.md](HEALTH_CENTER_UI_TEST_RESULTS_TR.md).

## 1. Durum

### Commit'ler

| Commit | Tarih | İçerik |
| --- | --- | --- |
| `6c1406d` | 12-15 | 55 maddenin karşılığı: 50 HC raporu ve 5 arayüz davranışı (HC08, HC48, HC49, HC50, HC54). Ayrıca B1–B10 düzeltmeleri, arka plan örnekleyici ve Türkçe çeviriler. |
| `c944786` | 12-15 | Derin taramada bulunan hatalar: boot kimliği karışması, eşzamanlı kayıt kaybı, HC04/05/12/22/40/43/47/55 ve örnekleyici. |
| `881f976` | 12-15 | HC17 power-profiles-daemon Bilgi düzeyinde, HC42 tek aykırı okuma, HC10 dilden bağımsız kayıt, HC28 MCE çift sayımı. |
| `33d2560` | 12-15 | Bu raporun ilk sürümü. |
| `53f4a2f` | 12-15 | Basınç, IRQ, profil ve dosya sistemi geçmişi boot guard zamanlayıcısında. HC43 USB/Thunderbolt gruplaması, HC34 PipeWire hata artışı, HC21 kullanıcı alanı OOM, HC17 systemd/OpenRC servis durumu, HC39/HC41 ortam sensörü. |
| `ff54f36` | 12-15 | Geçmiş okumaları yalnız gerektiğinde. |
| `de7e2a7` | 12-15 | HC23 PID yeniden kullanımı testleri ve `gui/tests/live/` dGPU çalıştırıcısı. |
| `54b9ea3` | 12-15 | `centurion-health-collector`: HC23 süreç belleği pencere kapalıyken de örnekleniyor. |
| `0297f08` | 12-16 | Basınç tazeliği (en yeni satır 30 s) ve uyku anlık görüntüsü GUI iş parçacığı dışında. |
| `0f9f5f3`, `beaedff` | 12-17 | Basınç için hızlı tazelik yolu ve testleri, sınırlı açılış geçmişi temizliği. |
| `5d52f93` | 12-18 | Health arayüzünün sadeleştirilmesi (bkz. bölüm 2) ve Claude arayüz test devri. |
| `df27bbe`, `ac52a5b` | 12-18, 12-19 | HC18: adaptördeyken pil düşüşleri, tarih düzeltmesi, eksik ve bozuk `battery.json` ayrımı. |
| `98a6bee` | 12-18 | Health Center komutları Konsol'da izleniyor. |
| `b8673b5` | 12-20 | HC18 pil geçmişi iletilerinin Türkçe çevirisi. |
| `e3ff59e` | 12-20 | `centurion-health-collector` HC10 güç limiti değişikliklerini ve HC34 PipeWire hata sayaçlarını da kaydediyor. |
| `ec88024`, `4620235` | 12-20 | HC27 çalışma süresi hatası, örnekleyici kayıtlarının testleri, 1 MiB çıktı sınırı testi, son kullanılan araçların sırası. |
| bu sürüm | 12-20 | Belirti raporunun geç yanıtı taklit health-reader ile test edildi (06). |

### Bu güncellemede doğrulananlar

`experimental` @ `3e79be6`, Debug derleme, Linux bulut konteyneri, gerçek donanım yok.

- Derleme: yalnız `centurion-healthcenter-test` hedefi derlendi, uyarı yok. Tam GUI derlemesi bu konteynerde çok yavaş olduğu için yarıda durduruldu.
- `centurion-healthcenter-test`: tüm kontroller geçti. Basınç tazeliği hızlı yolu 445 durumda tam taramayla aynı sonucu verdi.
- Tam `ctest` bu güncellemede çalıştırılmadı. Son kayıtlı sonuç 18 Aralık arayüz testindeki düzeltmeden sonra 144/144 (RelWithDebInfo).
- CI'daki 47 Python kontrolü: 47'si geçti.
- `cargo test --workspace --locked`: başarısız test yok, 11 test yok sayıldı.
- Çeviri (`lupdate` geçici bir kopyada): `healthcenter` bağlamında çevrilmemiş metin yok. `ac52a5b` ile gelen 4 HC18 metninin çevirisi sonradan eklendi.

**Yapılmayanlar:**
- `cargo clippy` ve `cargo-deny`.
- Release, PGO veya sanitizer derlemesi.
- Gerçek donanımda ve gerçek masaüstü oturumunda çalıştırma.

## 2. Verilen kararlar

- **Arayüz yerleşimi:**
  - 15 Aralık'ta kaynak belgedeki "Overview" ve "System Tools" bölümlerinin ayrı sayfa yapılmamasına, mevcut düzenin kalmasına karar verildi.
  - 18 Aralık'ta `5d52f93` Health arayüzünü yeniden düzenledi. Güncel yerleşim: **Sistem özeti**, dört sekmeli **Tanılama** (Adım adım tanılama, Bu açılış, Canlı ölçümler, Açılış geçmişi), **Olaylar ve uyarılar** ve aranabilir **Sistem araçları** kataloğu.
  - HC raporları Tanılama → Adım adım tanılama altında, altı grupta duruyor. Ayrıntılar [HEALTH_CENTER_FEATURES.md](HEALTH_CENTER_FEATURES.md) içinde.
- **`origin/codex/verify-calibration-handover`:** Bu dalın `774103c` ve `a0e2ebc` commit'leri (CI'ı yalnız Autotune işiyle değiştiriyorlar) kullanıcı kararıyla `experimental`'a alınmadı.
- **Sistem araçları kategorisi (20 Aralık):** Seçili kategori yeniden başlatmada "Tüm kategoriler"e dönmeye devam ediyor; kalıcı yapılmayacak (arayüz testi satır 10).
- **Geleceğe tarihli AER girişleri (20 Aralık):** Saat geri alındıktan sonra geleceğe tarihli görünen eski girişler, 30'dan fazla açılış birikince temizlikte ilk silinmeye devam ediyor. Davranış `healthcenter_test` ile sabit.

## 3. Öncelik 1 — gerçek donanımda doğrulanacaklar

Hiçbir rapor gerçek bir cihazda çalıştırılmadı. Aşağıdaki varsayımlar yalnızca fikstürle sınandı. Biri tutmazsa ilgili rapor "okunamadı" ya da boş sonuç vermeli, yanlış bir "sorun yok" vermemeli; bu da ayrıca kontrol edilmeli.

| Konu | Varsayım | Kod |
| --- | --- | --- |
| Uyuyan dGPU | Hiçbir kontrol NVIDIA dGPU'yu uyandırmamalı | `gui/tests/live/` her raporu tek tek çalıştırır, `runtime_status` ve `runtime_active_time` değerlerini izler |
| HC30 Wayland / görüntü | `kscreen-doctor -j` çıktısındaki `outputs[]` alanları. Bir NVIDIA GPU uyanık değilse komut hiç çalıştırılmıyor; hibrit dizüstünde HDR/VRR durumu çoğu zaman "bilinmiyor" kalır | `gui/src/healthcenter_system.cpp:63`, `:717` |
| HC34 ses | `pw-top -b -n 2` son bloğu; sütun düzeni | `gui/src/healthcenter_system.cpp:75`, `:1005` |
| HC10 güç limitleri | Lenovo, ASUS ve Dell `firmware-attributes` adları (`ppt_pl1_spl`, `ppt_pl2_sppt` …) | `gui/src/healthcenter.cpp:547` |
| HC18 adaptör | `/sys/class/typec/portN` alanları ve Pil sayfasının `battery.json` kaydı | `gui/src/healthcenter_power.cpp:483` |
| HC43 uyku | `centurion-sleep-log` kancasının USB/Thunderbolt envanteri ve logind `PrepareForSleep` | `packaging/sleep/centurion-sleep-log`, `gui/src/healthsampler.cpp:153` |
| HC17 çakışmalar | systemd/OpenRC servis durumu; servis durumu yoksa `/run/tlp/last_pwr` | `gui/src/healthcenter_power.cpp:416` |
| HC40 fan tepkisi | hwmon `fan*_target` (çoğu dizüstü bunu sunmaz) | `gui/src/healthcenter_power.cpp:634` |
| HC23 / HC10 / HC34 | `centurion-health-collector`'ın XDG autostart ile oturumda başlaması, kullanıcı haklarıyla güç limiti dosyalarını ve PipeWire'ı okuyabilmesi, pencereyle kilitli ortak yazma | `gui/data/centurion-health-collector.desktop`, `gui/src/healthcollector.cpp` |
| B2 / B3 kernel taraması | 300 olay üzeri sayfalama, sıra boşluğu ve `EPIPE` sayımı gerçek `/dev/kmsg` ile | `crates/centurion-helpers/src/health.rs:251` |

**Önerilen doğrulama (NVIDIA dGPU'lu Legion, Gentoo/KDE, OpenRC ve systemd):**
1. `gui/tests/live/` çalıştırıcısıyla 50 raporu tek tek çalıştırın. dGPU'nun her raporda `suspended` kaldığını kontrol edin.
2. Bir uyku/uyanma döngüsünden sonra HC13 ve HC43'ü okuyun.
3. Adaptörü takıp çıkarın, sonra HC18'i okuyun.
4. Gerçek oturumda HC30 (dGPU uyanıkken) ve HC34'ü okuyun.
5. [HEALTH_CENTER_UI_TEST_RESULTS_TR.md](HEALTH_CENTER_UI_TEST_RESULTS_TR.md) içinde Engelli kalan 07 ve 11–16 satırlarını gerçek cihazda, health-reader ve pkexec ile tekrarlayın.

## 4. Kaynak belgeye göre kısmi kalan maddeler

### 4a. Tasarım ilkesi gereği yapılmayanlar

Belgenin ilkeleri dGPU'nun uyandırılmamasını ve salt okunur, yerel çalışmayı istiyor. Aşağıdakiler bu ilkeler yüzünden yapılmadı. Raporlar bu sınırları "sınırlar" satırında açıkça söylüyor.

| Madde | Eksik kalan | Neden |
| --- | --- | --- |
| 10 Etkin güç limitleri | NVIDIA limitleri | dGPU'yu uyandırır; yalnızca GPU sayfası, dGPU uyanıkken okuyor |
| 11 Kısılma nedenleri | Akım (EDC/TDC) ve NVIDIA kısılma nedenleri | MSR için root ya da dGPU'yu uyandırmak gerekir |
| 14 GPU güç durumu süreleri | D3hot ve D3cold ayrı süreleri | Kernel ikisini birlikte "suspended" sayıyor |
| 16 CPU etkin frekans | APERF/MPERF ile etkin frekans | MSR için root gerekir; sürücünün bildirdiği frekans kullanılıyor |
| 19 Sürücü bileşenleri | NVML sürümü çağrıyla okunmuyor | dGPU'yu uyandırır; kütüphane sürümü kullanılıyor |
| 28 Bellek bağlamı | RAM hızı ve zamanlamaları | SMBIOS tabloları yalnızca root ile okunuyor |
| 30 Wayland / görüntü | dGPU uyurken oturumun HDR/VRR durumu | `kscreen-doctor` dGPU'yu uyandırabileceği için çalıştırılmıyor |

Bunlar için yeni bir izinli helper yolu açılacaksa bu ayrı bir tasarım kararıdır: ayrıcalıklı okuma, dGPU uyanık değilken atlama ve kullanıcı onayı gerekir.

### 4b. İlk sürümden sonra kapatılanlar

| Madde | Ne yapıldı | Commit |
| --- | --- | --- |
| 43 Uyku tüketimi | Uyku öncesi USB/Thunderbolt envanterine göre gruplama (eski kayıtlar cihaz gruplarına girmez) | `53f4a2f` |
| 34 Ses kesintisi | PipeWire beş dakikada bir örnekleniyor; hata artışları CPU baskısı ve USB ses günlüğüyle yan yana | `53f4a2f` |
| 21 OOM kapsamı | systemd-oomd ve earlyoom kayıtları (journal, earlyoom/syslog) | `53f4a2f` |
| 17 Çakışmalar | systemd/OpenRC servis durumu | `53f4a2f` |
| 20 / 33 / 26 / 1 | Basınç, IRQ, platform profili ve dosya sistemi örnekleri boot guard'da; pencere kapalıyken de sürüyor; basınç altı saat | `53f4a2f` |
| 23 Sızıntı şüphesi | `centurion-health-collector` pencere kapalıyken de örnekliyor | `54b9ea3` |
| 34 / 10 Pencere kapalıyken kayıt | Toplayıcı PipeWire hata sayaçlarını ve güç limiti değişikliklerini de beş dakikada bir kaydediyor; pencereyle kilitli ortak kayıt, aynı PipeWire grafiği için en çok 4,5 dakikada bir örnek | `e3ff59e` |
| 39 / 41 Soğutma ve termal direnç | Etiketli bir hwmon ortam/giriş sensörü varsa eşli örneklerle düzeltme | `53f4a2f` |
| 18 Adaptör kararlılığı | Adaptördeyken pil düşüşleri USB-C olayı olmadan da raporlanıyor | `df27bbe`, `ac52a5b` |
| 18 Çeviri | Eksik ve bozuk `battery.json` iletilerinin 4 Türkçe çevirisi | `b8673b5` |

### 4c. Hâlâ açık olanlar

| Madde | Şimdiki durum | Öneri |
| --- | --- | --- |
| 40 Fan tepkisi | `fan*_target` yoksa yalnız gerçek RPM | Lenovo/ASUS EC hedefini sunan sürücülerde eklenebilir |
| 39 / 41 Soğutma | Ortam sensörü olmayan cihazda CPU sıcaklığı mutlak kullanılıyor | Donanım sınırı; rapor bunu söylüyor |
| 21 OOM kapsamı | Yalnız okunabilen son journal kayıtları ve earlyoom iletileri | Gerçek cihazda kapsamı kontrol edin |

## 5. Arayüz testi ve incelemelerden açık kalanlar

[HEALTH_CENTER_UI_TEST_RESULTS_TR.md](HEALTH_CENTER_UI_TEST_RESULTS_TR.md) (18 Aralık, `5d52f93`, offscreen ve taklit kaynaklarla) ve [review-ecfc8ec/RAPOR.md](../review-ecfc8ec/RAPOR.md):

- **Engelli satırlar:** 07 (Bu açılış), 11 (ön ayarlar, HC45/HC47), 12 (olay defteri), 13 (açılış geçmişi), 14 (ayrıcalıklı ek işlemler), 15 (gerçek oturum ve HiDPI), 16 (eski sürümle karşılaştırma). Hepsi health-reader, pkexec veya gerçek oturum istiyor.
- **Karara bağlananlar:** Katalog kategorisinin sıfırlanması ve geleceğe tarihli AER girişlerinin silinmesi olduğu gibi kalıyor (bölüm 2).
- **Gözlemler:**
  - Eski sonuç yalnız Sistem özeti başlığında işaretleniyor, kartlarda belirtilmiyor (03).
- **20 Aralık'ta kapatılanlar:**
  - **Son kullanılan araçlar:** artık kategoriye göre değil, en yenisi önce ve kendi başlığıyla listeleniyor. 12-18 harness'inin bir kopyasıyla offscreen doğrulandı: değişiklikle 20/20, değişiklik olmadan sıra ve başlık kontrolleri başarısız.
  - **Örnekleyici:** disk, AER ve sürücü bağlama kayıtları `sampleFilesystems()`, `sampleAer()` ve `sampleDriverBindings()` işlevlerine taşındı ve fikstürle test ediliyor (altı saat kuralı, boş örnek, saat geri alma, bozuk kayıt, 30/20 açılış sınırı).
  - **HC27 hatası:** Bu testler sırasında bulundu. Rapor bu açılışın çalışma süresini `/proc/uptime`'tan tek sayı gibi okuyordu; dosyada iki sayı olduğu için okuma başarısız oluyor ve süre 0 sayılıyordu. Bu açılışın düzeltilmiş hata oranı saatte 10 kat yüksek çıkıyor, bağlantı yanlışlıkla "önceki açılışlardan kötü" görünebiliyordu. Düzeltildi ve testle korunuyor.
  - **Belirti raporunun geç yanıtı (06):** harness'e `06late` satırı eklendi. `privileged.cpp`, `CENTURION_PRIVILEGED_FIXTURE` ile yeniden derlenince pkexec yerine harness'in kendisini başlatıyor; harness de gecikmeli yanıt veren taklit bir health-reader gibi davranıyor. Dört durum denendi, 12/12 geçti ([late-answers-output.txt](qa/health-center-2026-12-18/late-answers-output.txt)):
    - Yanıt 1,5 s gecikince sayfa bekliyor. İkinci belirti hem Tanılama'dan hem Sistem özeti'nden reddediliyor. Rapor ilk belirti için geliyor.
    - Yanıt başka sayfadayken gelirse rapor geri dönüldüğünde görünüyor.
    - Sekme yanıttan önce kapatılırsa çökme yok. Kalan okumalar başlamıyor.
    - Yanıt 30 s içinde gelmezse okuma "kullanılamıyor" diye bildiriliyor ve rapor Unknown gösteriyor. Yardımcının daha sonra kapanması sayfayı değiştirmiyor.
    - Karşı deneme: `startTriage` içindeki meşgul kontrolü kaldırılınca üç kontrol başarısız oldu.
  - **1 MiB çıktı sınırı:** 32 MiB çıktı üreten sahte bir araçla çıktı 1 MiB'de kesiliyor ve bellek artışı yaklaşık 5 MiB kalıyor; sınır kaldırılınca yaklaşık 98 MiB.

## 6. Health Center dışında açık olanlar

- **Çevrilmemiş Türkçe metinler (`lupdate`, `3e79be6`):** toplam 424 idi. Bunların 4'ü Health Center'daydı ve çevrildi; kalan 420'nin bağlamlara dağılımı:

  | Bağlam | Metin |
  | --- | --- |
  | `Text` | 144 |
  | `diagnostichistory` | 84 |
  | `ScenesTab` | 72 |
  | `SceneEngine` | 57 |
  | `CoSearchDialog` | 11 |
  | `ReactiveLighting` | 9 |
  | `MemoryDialog` | 8 |
  | Diğerleri | 35 |

  `translation_tr_test.py` geçiyor; bu test `.ts` dosyasındaki girdileri denetliyor, kaynakta olup `.ts`'e hiç eklenmemiş metinleri saymıyor.
- **simulation-visual:** 15 Aralık'ta bu konteynerde 20 test başarısızdı; aynı 20 test `e604b09`'da da başarısızdı. 18 Aralık arayüz testinde CTest 144/144 geçti. Bu güncellemede yeniden denenmedi.

## 7. Önerilen sıra

1. Bölüm 3'teki donanım doğrulaması. Önce `gui/tests/live/` ile dGPU'nun uyanmadığı, sonra HC13/HC43/HC18 ve gerçek oturumda HC30/HC34.
2. Arayüz testinde Engelli kalan satırlar (07, 11–16) gerçek cihazda. Bu satırlar bu konteynerde yapılamıyor: gerçek health-reader çıktısı, kayıtlı günlükler, pstore, pkexec, gerçek oturum, HiDPI ekran ve eski sürümün derlemesi gerekiyor. Taklit yardımcı yalnız yanıt zamanlamasını test ediyor; uydurma rapor verisiyle 07 ve 11–13'ü geçti saymak yanıltıcı olurdu.

Yeni çeviri metinleri `gui/i18n/centurion_tr.ts` içine ilgili bağlamda eklenmeli. `lupdate` (`/usr/lib/qt6/bin/lupdate`) asıl dosyada çalıştırılmamalı; sonucu geçici bir kopyada kontrol edilmeli.
