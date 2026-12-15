# Health Center — devir raporu ve kalan eksikler

**Hedef:** `arabcian/centurion` / `experimental`.  
**Tarih:** 15 Aralık 2026.  
**Kaynak belge:** "Centurion Health Center geliştirme önerileri" (`experimental` @ `e604b09`): 55 özellik ve B1–B10 kod bulguları.  
**Özellik belgesi:** [HEALTH_CENTER_FEATURES.md](HEALTH_CENTER_FEATURES.md).

## 1. Durum

| Commit | İçerik |
| --- | --- |
| `6c1406d` | 55 maddenin karşılığı: 50 HC raporu ve 5 arayüz davranışı (HC08, HC48, HC49, HC50, HC54). Ayrıca B1–B10 düzeltmeleri, arka plan örnekleyici, Türkçe çeviriler, belge ve CHANGELOG. |
| `c944786` | Derin taramada bulunan hatalar: boot kimliği karışması, eşzamanlı kayıt kaybı, HC04/05/12/22/40/43/47/55 ve örnekleyici. 9 regresyon kontrolü. |
| `881f976` | Açık kalan dört inceleme maddesi: HC17 power-profiles-daemon Bilgi düzeyinde, HC42 tek aykırı okuma, HC10 dilden bağımsız kayıt, HC28 MCE çift sayımı. |

Üç commit de `experimental` dalında; `claude/keen-brahmagupta-axjdce` dalı da aynı noktada.

**Bu ortamda doğrulananlar (Debug derleme, Linux konteyner):**
- Derleme uyarısız.
- `centurion-healthcenter-test` geçiyor.
- `ctest` (`QT_QPA_PLATFORM=offscreen`): 137 testten 117'si geçiyor. Başarısız 20 test simulation-visual; `e604b09`'da da aynı 20 test başarısız.
- `cargo test --lib`: 620 geçti, 4 yok sayıldı. Bu test `6c1406d`'de çalıştırıldı; Rust kodu o commit'ten sonra değişmedi.
- `healthcenter` çeviri bağlamında çevrilmemiş metin yok.

**Bu ortamda yapılmayanlar:**
- Release, PGO veya sanitizer derlemesi.
- CI.
- Gerçek donanımda çalıştırma: raporlar yalnızca test fikstürleriyle sınandı.

## 2. Verilen kararlar

- **Arayüz yerleşimi:** Kaynak belgedeki "Overview" ve "System Tools" ayrı bölüm olarak yapılmadı. Kullanıcı mevcut düzenin kalmasına karar verdi (15 Aralık 2026). Kontroller Sağlık → Araştırmalar altında Olaylar, Tanılama, Donanım Sağlığı, Güç ve Uyku, Geçmiş ve Bakım başlıklarında duruyor. Genel Bakış'ta tek satırlık kapsam özeti var; sistem araçları kendi sayfalarında. Bunu yeniden açmayın.
- **`origin/codex/verify-calibration-handover`:** Bu dalın `774103c` ve `a0e2ebc` commit'leri (CI'ı yalnızca Autotune işiyle değiştiriyorlar) kullanıcı kararıyla `experimental`'a alınmadı.

## 3. Öncelik 1 — gerçek donanımda doğrulanacaklar

Aşağıdaki varsayımlar yalnızca fikstürle sınandı. Biri tutmazsa ilgili rapor "okunamadı" ya da boş sonuç verir. Yanlış bir "sorun yok" vermemesi gerekir; bu da ayrıca kontrol edilmeli.

| Konu | Varsayım | Kod |
| --- | --- | --- |
| HC30 Wayland / görüntü | `kscreen-doctor -j` çıktısındaki `outputs[]` alanları (HDR, VRR, mod) | `gui/src/healthcenter_system.cpp:590` |
| HC34 ses XRUN | `pw-top -b` iki blok basar, son blok alınır; sütunlar `S ID QUANT RATE WAIT BUSY W/Q B/Q ERR FORMAT NAME` | `gui/src/healthcenter_system.cpp:776` |
| HC10 güç limitleri | Lenovo, ASUS ve Dell `firmware-attributes` adları (`ppt_pl1_spl`, `ppt_pl2_sppt` …) | `gui/src/healthcenter.cpp:491` |
| HC18 adaptör | `/sys/class/typec/portN/power_operation_mode` ve `power_role` | `gui/src/healthcenter_power.cpp:458` |
| HC17 çakışmalar | TLP, `/run/tlp/last_pwr` dosyası varsa etkin sayılır | `gui/src/healthcenter_power.cpp:382` |
| HC40 fan tepkisi | hwmon `fan*_target` (çoğu dizüstü bunu sunmaz) | `gui/src/healthcenter_power.cpp:588` |
| HC13 / HC43 uyku | logind `PrepareForSleep` sinyali ve uyku öncesi/sonrası örnek | `gui/src/healthsampler.cpp:121` |
| B2 / B3 kernel taraması | 300 olay üzeri sayfalama, sıra boşluğu ve `EPIPE` sayımı gerçek `/dev/kmsg` ile | `crates/centurion-helpers/src/health.rs:242` |
| Uyuyan dGPU | Hiçbir kontrol NVIDIA dGPU'yu uyandırmamalı | Çalışma zamanında doğrulanmalı (`runtime_status` önce/sonra) |

**Önerilen doğrulama:** NVIDIA dGPU'lu bir dizüstünde (Gentoo/KDE, OpenRC ve systemd) aşağıdakileri yapın:
1. 50 raporu tek tek açın.
2. Her raporda dGPU'nun `runtime_status` değerinin `suspended` kaldığını kontrol edin.
3. Bir uyku/uyanma döngüsünden sonra HC13 ve HC43'ü okuyun.
4. Adaptörü takıp çıkarın, sonra HC18'i okuyun.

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

Bunlar için yeni bir izinli helper yolu açılacaksa bu ayrı bir tasarım kararıdır: ayrıcalıklı okuma, dGPU uyanık değilken atlama ve kullanıcı onayı gerekir.

### 4b. Geliştirilebilecek açıklar

| Madde | Belgenin istediği | Şimdiki durum | Öneri |
| --- | --- | --- | --- |
| 43 Uyku tüketimi | Bağlı cihazlara göre gruplama | Uyku günlüğünde bağlı cihaz listesi yok; gruplama mod, dGPU, süre ve kernel ile | Uyku öncesi USB/Thunderbolt cihaz kimliklerini uyku kaydına ekle |
| 34 Ses kesintisi | XRUN artışlarını zaman içinde eşleştirmek | XRUN sayaçları tek seferde okunuyor (düğüm başlangıcından beri toplam) | Örnekleyiciye düşük sıklıkta XRUN farkı ekle |
| 21 OOM kapsamı | Tüm OOM olayları | systemd-oomd ve earlyoom öldürmeleri gösterilmiyor (journal'da, kernel günlüğünde değil) | journal okunabiliyorsa ekle; OpenRC'de earlyoom günlüğü |
| 20 / 33 / 23 / 26 baskı, IRQ, sızıntı, doluluk | Uzun dönemli zaman çizelgesi | Örnekleyici yalnızca GUI açıkken çalışıyor; baskı halkası 1 saat | Örneklemeyi helper / boot-guard tarafına taşımak (ortak zamanlayıcı ilkesi) |
| 39 / 41 soğutma ve termal direnç | Karşılaştırılabilir koşullar | Oda sıcaklığı ölçülmüyor; CPU sıcaklığı mutlak kullanılıyor | Benzer hava dönemleri uyarısı var; bir ortam sensörü varsa kullan |
| 40 Fan tepkisi | Hedef ve gerçek RPM farkı | `fan*_target` yoksa yalnızca gerçek RPM | Lenovo/ASUS EC hedefini sunan sürücülerde ekle |
| 17 Çakışmalar | Tüm güç yöneticileri | Süreç adıyla tanıma; farklı adla çalışan yönetici görülmüyor | Servis yöneticisi durumu (systemd/OpenRC) ile tamamla |
| 1 İlişkilendirme | Güç profili değişiklikleri | Yalnızca örnekleyici çalışırken görünüyor | 20 / 33 satırındaki örnekleyici taşımasıyla birlikte çözülür |

## 5. Health Center dışında, önceden var olan açıklar

Bunlar bu işte değiştirilmedi; `e604b09`'da da vardı.
- **simulation-visual:** 20 test başarısız (bkz. [GUI-SIMULATION-VISUAL-TESTS.md](GUI-SIMULATION-VISUAL-TESTS.md)).
- **Çevrilmemiş Türkçe metinler (`lupdate` sayımı):**

  | Bağlam | Metin |
  | --- | --- |
  | `testingmodel` | 157 |
  | `diagnostichistoryview` | 91 |
  | `batterypage` | 4 |
  | `reactivelighting` | 4 |
  | `quickpanel` | 1 |
  | `screenportal` | 1 |

## 6. Önerilen sıra

1. Bölüm 3'teki donanım doğrulaması. Önce dGPU'nun uyanmadığı ve HC30/HC34 çıktı biçimleri.
2. HC43'e bağlı cihaz kimlikleri (belgede açıkça istenen tek eksik gruplama).
3. Örneklemenin GUI'den bağımsız çalışması (20, 23, 26, 33 ve 1'i birlikte iyileştirir).
4. HC34 XRUN eğilimi ve HC21 oomd/earlyoom.
5. Release derlemesi ve CI'da `centurion-healthcenter-test`.

Yeni çeviri metinleri `gui/i18n/centurion_tr.ts` içine `healthcenter` bağlamında eklenmeli. `lupdate` (`/usr/lib/qt6/bin/lupdate`) asıl dosyada çalıştırılmamalı; sonucu geçici bir kopyada kontrol edilmeli.
