# Experimental arşivi — güncel kodla yeniden sınıflama (20 Aralık 2026)

Kaynak: [EXPERIMENTAL_HANDOFF_2026-12-20_TR.md](EXPERIMENTAL_HANDOFF_2026-12-20_TR.md) bölüm 1–7 (321 takip satırı + bölüm 3'teki 11 kapanmış satır = 332 satır). Karşılaştırılan kod: `claude/practical-maxwell-5frx6j` @ cd71b30 (experimental d7f2766 + bu oturumun dört commit'i).

## Yöntem ve sınırlar

- **Bu bir satır satır kod denetimi değildir.** Satırların çoğu, arşivdeki *kalan kapsam* (bölüm 4, 7) veya *kabul ölçütü* (bölüm 5) metnine göre sınıflandı. Yalnızca aşağıdaki "Hedefli doğrulama" tablosundaki satırlar güncel kodda/testte gerçekten kontrol edildi.
- "YAZILIM (offscreen kabul)" = kabul ölçütü gerçek donanım veya masaüstü oturumu istemiyor görünüyor; offscreen Qt/Rust fixture testiyle bu tür bir ortamda kabul edilebilir. Özelliğin kodda tam olduğu **iddia edilmez**; özgün bireysel kriter açık kalır.
- "KARIŞIK" = yazılım işi ve gerçek cihaz/oturum kabulü birlikte. "DONANIM / GERÇEK OTURUM" = kapatmak için uygun cihaz, gerçek Plasma/Wayland oturumu, pkexec/Polkit veya fiziksel ölçüm gerekir; bu ortamda kapatılamaz.
- Kod değişmedi. Yazılımla yapılabilen satırlar ayrı ayrı onaya sunulacak.

## Özet

| Sınıf | Satır |
|---|---:|
| YAZILIM (offscreen kabul) | 100 |
| DONANIM / GERÇEK OTURUM | 76 |
| KARIŞIK | 56 |
| YAZILIM | 21 |
| SINIFLANAMAZ | 21 |
| YAZILIM (arşiv) | 20 |
| KOD / TEST | 11 |
| KAPANMIŞ (tarihsel) | 11 |
| KARAR | 10 |
| YAZILIM (karar) | 3 |
| KAPANDI | 2 |
| YAZILIM + GERÇEK OYUN | 1 |
| **Toplam** | **332** |

Bölüm × sınıf:

| Bölüm | Sınıf | Satır |
|---|---|---:|
| 1. Güncel özel devirler | DONANIM / GERÇEK OTURUM | 40 |
| 1. Güncel özel devirler | KAPANDI | 2 |
| 1. Güncel özel devirler | KARAR | 10 |
| 1. Güncel özel devirler | KARIŞIK | 5 |
| 1. Güncel özel devirler | KOD / TEST | 11 |
| 1. Güncel özel devirler | YAZILIM | 6 |
| 1. Güncel özel devirler | YAZILIM (arşiv) | 20 |
| 1. Güncel özel devirler | YAZILIM (karar) | 3 |
| 1. Güncel özel devirler | YAZILIM + GERÇEK OYUN | 1 |
| 2. Scenes kabul matrisi | DONANIM / GERÇEK OTURUM | 24 |
| 3. Sonradan kapanan işler | KAPANMIŞ (tarihsel) | 11 |
| 4. GUI Tur43 — 48 paket | DONANIM / GERÇEK OTURUM | 6 |
| 4. GUI Tur43 — 48 paket | KARIŞIK | 29 |
| 4. GUI Tur43 — 48 paket | YAZILIM | 13 |
| 5. GUI Tur43 — 118 kabul maddesi | KARIŞIK | 18 |
| 5. GUI Tur43 — 118 kabul maddesi | YAZILIM (offscreen kabul) | 100 |
| 6. FIX-01–21 | SINIFLANAMAZ | 21 |
| 7. WANTED ve BUILD | DONANIM / GERÇEK OTURUM | 6 |
| 7. WANTED ve BUILD | KARIŞIK | 4 |
| 7. WANTED ve BUILD | YAZILIM | 2 |

## Hedefli doğrulama (bu oturumda gerçekten kontrol edildi)

| ID | Sonuç | Kanıt |
|---|---|---|
| HC-UI-06 | KAPANDI | 32d9a3b: docs/qa/health-center-2026-12-18 harness, late-answers-output 12/12 PASS (offscreen; gerçek pkexec değil) |
| HC-QA | KARIŞIK | healthcenter ASan testi düzeltildi (deea765); tam Release/PGO/simulation-visual koşusu ve yeni CI sonucu bekleniyor |
| I18N | YAZILIM | lupdate (kopya üzerinde): 450 çevrilmemiş (Text 144, diagnostichistory 84, ScenesTab 72, SceneEngine 57, OptimizeTab 19, …); 420'den arttı |
| LLT-07 | YAZILIM | hâlâ açık: docs/LLT_MODEL_HANDOFF_TR.md:16 ve docs/CO_SEARCH_MANUAL_TUNING_2026-11-20.md:53 BUILD_TESTING kullanıyor |
| LLT-08 | KAPANDI | 4 Python testi 20 Aralık bu oturumda geçti (console_watch, tur29_contract, scene_wifi_contract, palettecontrast_native) |
| AT-A2 | KOD / TEST | sim_regression regresyonunun kaynağı fa20275; sim merkezlendi (0ad3191), cover90 0,833 hâlâ baseline dışı; gerçek PL1/STAPM açık |
| AT-A3 | YAZILIM (karar) | info alt sınırı 0,5–1,0 taraması: yanlış seen ≤%5 ve tespit ≥%90 birlikte sağlanmıyor; algoritma kararı gerekli |
| AT-C6 | KOD / TEST | cd71b30: baselines JSON + Baseline drift sekmesi; gerçek signature ile görsel kabul açık |
| DEAD | YAZILIM (karar) | sched_feature_state_for_test hâlâ tanımlı ve hiç çağrılmıyor (tune.rs:3037); diğer adaylar ayrıca taranmalı |
| FIX-01–21 | SINIFLANAMAZ | `docs/GUI-TUR*-FIX-KABUL.tsv` dahil hiçbir turda özgün tekil metin yok; yalnız D04 paketine toplu referans |
| GUI CI | Bulundu | experimental ve main'de GUI işinin tek hatası healthcenter satır 74 (ASan karantinası); deea765 ile düzeltildi, yerelde ASan/ASan'sız geçti |

## Yazılımla yapılabilir aday kümeler (öneri sırası, onaysız)

1. **I18N** — 450 çevrilmemiş Türkçe metin (en büyük tek yazılım borcu; yer tutucu korumalı).
2. **LLT-07** — iki dokümandaki `-DBUILD_TESTING=ON` komutunu `-DCENTURION_BUILD_TESTS=ON` yap (belge düzeltmesi).
3. **WK-IO / WK-NET** — haftalık veri bütünlüğü ve ağ günlüğü sınır davranışları için bireysel fixture testleri.
4. **HC-10, HC-UI-03, HC-11 (yazılım kısmı)** — Health Center görünürlük/tazelik kararları ve fixture testleri.
5. **Bölüm 5 "YAZILIM (offscreen kabul)" (100 satır)** — her GUI ID'nin kabul ölçütünü offscreen Qt testiyle sınamak; önce hangilerinin kodda var olduğunu tek tek tespit etmek gerekir.
6. **Bölüm 4 YAZILIM/KARIŞIK paketleri ve CAL-* arşiv satırları (20)** — ertelenmiş performans/özellik işleri; her biri ayrı tasarım kararı.
7. **DEAD, AUDIT-15** — ölü kod temizliği ve rapor dosyası denetimi.
8. **AT-A3** — iki hedef birlikte sağlanmıyor; yeni bir seen yöntemi tasarım kararı.

## Tam tablo


### 1. Güncel özel devirler

| ID | Arşiv durumu | Yeni sınıf | Not |
|---|---|---|---|
| HC-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-02 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-03 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-04 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-05 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-06 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-07 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-08 | KISMİ/TEST | KARIŞIK | fan hedefi desteği yazılım; gerçek EC/hwmon tepkisi donanım |
| HC-09 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-10 | KISMİ | YAZILIM | sensörsüz cihazda mutlak sıcaklık sınırını görünür tutmak; fixture ile yapılabilir |
| HC-11 | KISMİ/TEST | KARIŞIK | erişilemez verinin sağlıklı sayılmaması fixture ile; journal/oomd gerçek cihaz |
| HC-UI-07 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-UI-11 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-UI-12 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-UI-13 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-UI-14 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-UI-15 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-UI-16 | TEST | DONANIM / GERÇEK OTURUM |  |
| HC-UI-03 | KISMİ | YAZILIM (karar) | kart başına tazelik uyarısı: UX kararı + offscreen test |
| HC-UI-06 | TEST | KAPANDI | 32d9a3b: docs/qa/health-center-2026-12-18 harness, late-answers-output 12/12 PASS (offscreen; gerçek pkexec değil) |
| HC-QA | TEST | KARIŞIK | healthcenter ASan testi düzeltildi (deea765); tam Release/PGO/simulation-visual koşusu ve yeni CI sonucu bekleniyor |
| HC-LIMIT-10 | KARAR (bilinçli sınır) | KARAR | bilinçli sınır / tasarım kararı |
| HC-LIMIT-11 | KARAR (bilinçli sınır) | KARAR | bilinçli sınır / tasarım kararı |
| HC-LIMIT-14 | KARAR (bilinçli sınır) | KARAR | bilinçli sınır / tasarım kararı |
| HC-LIMIT-16 | KARAR (bilinçli sınır) | KARAR | bilinçli sınır / tasarım kararı |
| HC-LIMIT-19 | KARAR (bilinçli sınır) | KARAR | bilinçli sınır / tasarım kararı |
| HC-LIMIT-28 | KARAR (bilinçli sınır) | KARAR | bilinçli sınır / tasarım kararı |
| HC-LIMIT-30 | KARAR (bilinçli sınır) | KARAR | bilinçli sınır / tasarım kararı |
| I18N | AÇIK | YAZILIM | lupdate (kopya üzerinde): 450 çevrilmemiş (Text 144, diagnostichistory 84, ScenesTab 72, SceneEngine 57, OptimizeTab 19, …); 420'den arttı |
| LLT-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| LLT-02 | TEST | DONANIM / GERÇEK OTURUM |  |
| LLT-03 | TEST | DONANIM / GERÇEK OTURUM |  |
| LLT-04 | KOD / TEST | KOD / TEST | 3377e85; gerçek DMI matrisi donanım |
| LLT-05 | TEST | DONANIM / GERÇEK OTURUM |  |
| LLT-06 | TEST | DONANIM / GERÇEK OTURUM |  |
| LLT-07 | AÇIK (belge) | YAZILIM | hâlâ açık: docs/LLT_MODEL_HANDOFF_TR.md:16 ve docs/CO_SEARCH_MANUAL_TUNING_2026-11-20.md:53 BUILD_TESTING kullanıyor |
| LLT-08 | TEST | KAPANDI | 4 Python testi 20 Aralık bu oturumda geçti (console_watch, tur29_contract, scene_wifi_contract, palettecontrast_native) |
| SC-LOG-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| SC-LOG-02 | TEST | DONANIM / GERÇEK OTURUM |  |
| SC-LOG-03 | TEST | DONANIM / GERÇEK OTURUM |  |
| SC-GAME | TEST | DONANIM / GERÇEK OTURUM |  |
| WK-IO | TEST | YAZILIM | her hata alt durumu için bireysel fixture kanıtı |
| WK-NET | TEST | YAZILIM | milyonuncu sıra geçişi davranış testi fixture ile yazılabilir |
| WK-HW | TEST | DONANIM / GERÇEK OTURUM |  |
| RY-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| RY-02 | TEST | DONANIM / GERÇEK OTURUM |  |
| RY-03 | TEST | DONANIM / GERÇEK OTURUM |  |
| RY-04 | KISMİ | KARIŞIK | CO stok ölçüm akışı yazılımda; kabul gerçek SMU ister |
| RY-05 | KOD / TEST | KOD / TEST | yazılım commit'i var; fiziksel kabul açık |
| RY-06 | KOD / TEST | KOD / TEST | yazılım commit'i var; fiziksel kabul açık |
| RY-07 | KARAR/TEST | KARAR | bilinçli sınır / tasarım kararı |
| RY-08 | KARAR | KARAR | geriye uyumluluk kararı + CLI metin kontrolü |
| FW-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| FW-02 | TEST | DONANIM / GERÇEK OTURUM |  |
| MEM-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| CO-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| NV-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| BOOT-NET | TEST | DONANIM / GERÇEK OTURUM |  |
| AT-A1 | KOD / TEST | KOD / TEST | yazılım commit'i var; fiziksel kabul açık |
| AT-A2 | KOD / TEST | KOD / TEST | sim_regression regresyonunun kaynağı fa20275; sim merkezlendi (0ad3191), cover90 0,833 hâlâ baseline dışı; gerçek PL1/STAPM açık |
| AT-A3 | KISMİ / TEST | YAZILIM (karar) | info alt sınırı 0,5–1,0 taraması: yanlış seen ≤%5 ve tespit ≥%90 birlikte sağlanmıyor; algoritma kararı gerekli |
| AT-A8 | TEST | DONANIM / GERÇEK OTURUM |  |
| AT-C2 | KOD / TEST | KOD / TEST | yazılım commit'i var; fiziksel kabul açık |
| AT-C3 | KOD / TEST | KOD / TEST | yazılım commit'i var; fiziksel kabul açık |
| AT-C4 | KOD / TEST | KOD / TEST | yazılım commit'i var; fiziksel kabul açık |
| AT-C5 | KISMİ | YAZILIM + GERÇEK OYUN | kullanıcı 20 Aralık'ta atladı |
| AT-C6 | KISMİ | KOD / TEST | cd71b30: baselines JSON + Baseline drift sekmesi; gerçek signature ile görsel kabul açık |
| AT-E1 | KOD / TEST | KOD / TEST | yazılım commit'i var; fiziksel kabul açık |
| AT-OPTIMISM | KOD / TEST | KOD / TEST | yazılım commit'i var; fiziksel kabul açık |
| AT-IO | TEST | DONANIM / GERÇEK OTURUM |  |
| AT-HW | TEST | DONANIM / GERÇEK OTURUM |  |
| CAL-K01 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-K02 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-K09 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-K10 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-K11 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-M04 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-M05 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-M06 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-M07 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-M09 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-M10 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-A03 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-A04 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-A06 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-A07 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-A08 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-S01 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-S04 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-K07 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| CAL-S05 | ARŞİV/KISMİ | YAZILIM (arşiv) | eski implementation belgesinde ertelenmiş; güncel kodla tek tek karşılaştırılmadı |
| LIGHT-01 | TEST | DONANIM / GERÇEK OTURUM |  |
| LIGHT-02 | TEST | DONANIM / GERÇEK OTURUM |  |
| PKG | KARAR/ERTELENDİ | KARAR | ertelendi |
| SC-PREVIEW | KISMİ | KARIŞIK | nvidia-powerd çakışma gösterimi yazılım; polkit/donanım kabulü ayrı |
| AUDIT-15 | KISMİ | YAZILIM | 25 rapor dosyasının satır satır denetimi |
| DEAD | KARAR | YAZILIM (karar) | sched_feature_state_for_test hâlâ tanımlı ve hiç çağrılmıyor (tune.rs:3037); diğer adaylar ayrıca taranmalı |
| AUDIT-HW | TEST | DONANIM / GERÇEK OTURUM |  |

### 2. Scenes kabul matrisi

| ID | Arşiv durumu | Yeni sınıf | Not |
|---|---|---|---|
| B01 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| B02 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 17 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 18 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 24A | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 24B | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 25 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 28 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 29 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 30 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 30C | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 30D | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 30B | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 33 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 57 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 58 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 59 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 60 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 61 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| Y01 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 62/63 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 66 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| 72 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |
| R01 | TEST — bireysel kabul kanıtı yok | DONANIM / GERÇEK OTURUM | Scenes kabul senaryosu (gerçek cihaz/oturum) |

### 3. Sonradan kapanan işler

| ID | Arşiv durumu | Yeni sınıf | Not |
|---|---|---|---|
| Health 4b, HC27, 1 MiB, recent tools, disk/AER/driver örnekleyici | kapandı | KAPANMIŞ (tarihsel) | 20 Aralık devir belgesinde kapatılmış; yalnız güncel tam regresyon. |
| Health kategori kalıcılığı, future-dated AER | kapandı | KAPANMIŞ (tarihsel) | 20 Aralık SHA 4620235 ile olduğu gibi bırakma kararı; açık hata değil. |
| Health CI dalı 774103c/a0e2ebc | kapandı | KAPANMIŞ (tarihsel) | Kullanıcı kararıyla alınmadı; açık merge değil. |
| LLT DMI 83RU adsız izin sızıntısı, 4/10 test ve model sayısı | kapandı | KAPANMIŞ (tarihsel) | LLT test raporunda düzeltildi. |
| ada3751 B1–B6 | kapandı | KAPANMIŞ (tarihsel) | CHANGELOG: eski model/test lifecycle, DRAM cache flush/single-worker, EXPO çift kayıt, 20  |
| f86c9e9 S1–S7, F1/F2/F3 | kapandı | KAPANMIŞ (tarihsel) | CHANGELOG ve ada3751: recovery paths, foreign state restore, iGPU bridge, nvcurve model ga |
| Review F14.1 / F15.2 | kapandı | KAPANMIŞ (tarihsel) | F14.1 S18 worker ile giderildi; F15.2 current cpustressbox.cpp partial/shared/rejected ayr |
| Autotune A4-strict, A7, A9, A10-SLC, B6 | kapandı | KAPANMIŞ (tarihsel) | ROADMAP-KALAN oturum güncellemelerinde kapandı (A7 sabit 6 tercihi). A10 ve B6 gerçek dona |
| Autotune verify erken çıkışta ABBA kaybı; autotune-seen.json | kapandı | KAPANMIŞ (tarihsel) | CHANGELOG kısmi ABBA raporu ve atomik replacement eklendi. Paralel oku-değiştir-yaz yarışı |
| GUI Tur43 D05 build engeli | kapandı | KAPANMIŞ (tarihsel) | Tarihsel; sonraki CTest 144/144 ve 20 Aralık Rust/Python geçti. Güncel tam Release/PGO/san |
| ROADMAP Fn+Q / partial scene snapshot | kapandı | KAPANMIŞ (tarihsel) | Kullanıcı kararıyla kapsam dışı; snapshot/rollback yapılmaması açık karar. |

### 4. GUI Tur43 — 48 paket

| ID | Arşiv durumu | Yeni sınıf | Not |
|---|---|---|---|
| A01 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| A02 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| A03 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| A04 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| A05 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| A06 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| A07 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| A08 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| A09 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| A10 | KISMİ / AÇIK (tam kabul yok) | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| B01 | KISMİ / AÇIK (tam kabul yok) | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| B02 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| B03 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| B04 | KISMİ / AÇIK (tam kabul yok) | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| B05 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| B06 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| B07 | KISMİ / AÇIK (tam kabul yok) | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| B08 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| B09 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| B10 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| B11 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C01 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C02 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C03 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| C04 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C05 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C06 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C07 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C08 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C09 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| C10 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| C11 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| C12 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| C13 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| D01 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| D02 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| D03 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| D04 | KISMİ / AÇIK (tam kabul yok) | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| D05 | T43 engelli; sonraki genel testler var, bireysel kabul açık | KARIŞIK | kalan kapsam metnine göre |
| X01 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| X02 | KISMİ / AÇIK (tam kabul yok) | YAZILIM | kalan kapsam metnine göre |
| X03 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| X04 | KISMİ / AÇIK (tam kabul yok) | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| X05 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| X06 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| X07 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| X08 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |
| X09 | KISMİ / AÇIK (tam kabul yok) | KARIŞIK | kalan kapsam metnine göre |

### 5. GUI Tur43 — 118 kabul maddesi

| ID | Arşiv durumu | Yeni sınıf | Not |
|---|---|---|---|
| GUI-01 — Global Command Palette | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-02 — Intelligent Search | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-03 — Adaptive Workspace | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-04 — Resizable Navigation | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-05 — Navigation Favorites | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-06 — Workspace Memory | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-11 — Global Operation Center | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-13 — Unsaved Changes Indicator | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-14 — Custom Startup Workspace | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-21 — OLED Appearance Mode | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-22 — Typography Controls | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-23 — Compact / Standard Density | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-25 — Contrast Validation | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-26 — Semantic Color System | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-28 — High-DPI Layout Audit | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-29 — Colorblind-Friendly Mode | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-30 — Translation & Terminology Audit | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-31 — Configurable Dashboard | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-39 — Compact Device Controls | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-40 — Adaptive Dashboard Grid | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-43 — CCD Topology View | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-44 — Core Stability Heatmap | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-45 — Per-Core Candidate History | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-46 — Reboot Recovery Inspector | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-51 — CO Profile Diff | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-59 — Resume Safety Preview | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-61 — Multi-Curve Overlay | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-62 — Curve Delta View | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-63 — Curve Point Inspector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-66 — Curve Editing History | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-68 — Hardware Readback Comparison | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-71 — Curve Profile Metadata | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-74 — Trial Session Monitor | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-76 — Xid Event Integration | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-79 — Firmware Parameter Inspector | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-80 — Firmware Change Summary | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-81 — Locked Control Explanation | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-91 — Fan Curve Overlay | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-94 — Optimization State Matrix | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-95 — Setting Source Indicator | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-96 — Smart Selection Filters | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-99 — Setting Detail Inspector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-100 — Optimization Profile Diff | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-101 — Boot Service Inspector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-102 — Persistent Edit Drafts | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-103 — Conflict Relationship View | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-104 — Per-Device Tuning Inspector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-105 — Apply Scope Selector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-106 — Apply Result Report | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-107 — Preset Coverage View | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-109 — Unit-Aware Editors | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-111 — Table Column Customization | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-112 — Autotune Workspace | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-113 — Weight Studio | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-114 — Candidate Ranking Explorer | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-115 — Autotune Explainability | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-117 — Calibration Data Manager | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-119 — Confidence Visualization | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-120 — Trade-off Explorer | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-121 — Before / After Benchmark | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-122 — Calibration Validity Inspector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-123 — Game A/B Session Explorer | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-125 — Selective Recommendation Apply | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-127 — Estimated vs Measured | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-128 — Unified Incident Timeline | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-131 — Evidence Comparison | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-132 — Diagnostic Confidence Levels | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-133 — Findings Detail Inspector | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-134 — Incident Correlation | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-136 — Diagnostic Notes | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-137 — Advanced Report Filters | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-138 — Diagnostic Report Layout | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-139 — Health Navigation Unification | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-141 — Diagnostic Freshness | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-142 — Evidence Export Selection | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-143 — Privacy Preview | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-146 — Structured Tool Output | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-147 — Raw / Structured View | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-150 — Tool Capability Indicators | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-151 — Read-Only Tool Comparison | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-152 — EDID / VRR Visual Inspector | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-153 — PCIe Topology Visualization | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-170 — Storage Health Dashboard | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-171 — SMART Attribute Inspector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-172 — Kernel Log Severity Filter | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-175 — Boot Comparison | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-177 — Network Workspace | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-178 — Process-Centric Connections | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-186 — Listening Port Inspector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-187 — Network Table Persistence | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-190 — Scene Diff | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-191 — Scene Conflict Inspector | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-192 — Scene Execution Preview | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-193 — Automation Timeline | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-195 — Scene Dependency Checker | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-197 — Scene Apply Result | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-198 — Automation Dry Run | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-199 — Adaptive Keyboard Canvas | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-206 — Unsaved Lighting Preview | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-209 — Backup History Explorer | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-210 — Restore Preview | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-211 — Backup Dependency Tree | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-212 — Backup Progress Inspector | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-213 — Backup Integrity Report | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-216 — Non-Blocking GUI | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-217 — Extended Lazy Initialization | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-219 — Adaptive Polling | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-221 — Incremental Table Updates | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-222 — Unified Error Presentation | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-224 — Unified Operation State | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-225 — Concurrent Operation Guard | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-226 — Safe Restart Coordination | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-228 — Unified Chart Engine | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-229 — Stale Data Detection | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-230 — Keyboard Accessibility | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-231 — Persistent Widget State | KISMİ/AÇIK — ayrı tam kabul yok | KARIŞIK | kabul ölçütü metnine göre |
| GUI-232 — Asynchronous Result Protection | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |
| GUI-235 — Automated Visual Regression Tests | KISMİ/AÇIK — ayrı tam kabul yok | YAZILIM (offscreen kabul) | kabul ölçütü metnine göre |

### 6. FIX-01–21

| ID | Arşiv durumu | Yeni sınıf | Not |
|---|---|---|---|
| FIX-01 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-02 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-03 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-04 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-05 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-06 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-07 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-08 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-09 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-10 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-11 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-12 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-13 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-14 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-15 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-16 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-17 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-18 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-19 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-20 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |
| FIX-21 | AÇIK / metin eksik | SINIFLANAMAZ | özgün FIX metni repoda yok (yalnız D04 toplu referansı) |

### 7. WANTED ve BUILD

| ID | Arşiv durumu | Yeni sınıf | Not |
|---|---|---|---|
| BUILD | AÇIK / özgün kabul yok | KARIŞIK | kalan kapsam metnine göre |
| 1 | AÇIK / özgün kabul yok | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| 2 | AÇIK / özgün kabul yok | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| 3 | AÇIK / özgün kabul yok | YAZILIM | kalan kapsam metnine göre |
| 4 | AÇIK / özgün kabul yok | YAZILIM | kalan kapsam metnine göre |
| 5 | AÇIK / özgün kabul yok | KARIŞIK | kalan kapsam metnine göre |
| 6 | AÇIK / özgün kabul yok | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| 7 | AÇIK / özgün kabul yok | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| 8 | AÇIK / özgün kabul yok | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| 9 | AÇIK / özgün kabul yok | DONANIM / GERÇEK OTURUM | kalan kapsam metnine göre |
| 10 | AÇIK / özgün kabul yok | KARIŞIK | kalan kapsam metnine göre |
| 11 | AÇIK / özgün kabul yok | KARIŞIK | kalan kapsam metnine göre |
