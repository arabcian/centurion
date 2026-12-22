# Scenes sayfası: kalan işler ve devir raporu

22 Aralık 2026 · arabcian/centurion · düzeltme commit'i `8285b1b`, `main` ile birleştirme `c273aef`

Kaynak denetim: `docs/SCENES_HATA_DENETIMI_2026-12-22_TR.md` (SC-01 – SC-34).

> **Güncelleme, 22 Aralık 2026:** K-01, K-02, K-03, K-04, K-05, K-07 ve K-08 yapıldı (aşağıda "Durum"). Açık kalan tek iş
> **K-06**, gerçek donanım denemesi. 1 – 5. bölümler işten önceki durumu anlatır.

## Durum

| No | Yapılan |
|---|---|
| K-01 | Seçenek (a). `scene.json` içindeki `partial_window_only`, sahne yalnızca pencereye ait adımlar yüzünden kısmiyse o uygulamanın `scene_generation` değerini taşır; başka uygulamaya geçmez. `external_result` yerine ayrı alan seçildi, çünkü sıcaklık adımı `external_result` kaydını siler. Test: `scenes-policy` ve Rust birim testi. |
| K-02 | Not, seçim kutusunun altında. Liste `scenes::windowOnly()`; Rust listesiyle eşitliğini `scenes_audit_static_test.py` denetler. Test: `scenes-options`. |
| K-03 | Önizleme, sonuç metinleri ve import pencereleri çevrildi. Adım adları kodda ve günlükte İngilizce kalır, `scenes::stepLabel()` ile gösterilir. Import sonucu başarı bilgisini ayrı taşır. `centurion-gamemode` ve root yardımcılarının ürettiği ayrıntı metinleri İngilizcedir. |
| K-04 | Tam sayı olmayan hız iki ondalıkla yazılır. Test: `scenes-tab`. |
| K-05 | Tablodaki bulguların hepsine davranış testi: `scenes-rules`, `-log`, `-limits`, `-light`, `-ryzen`, `-options`, `-translate`, `-tab`; SC-18 Rust'ta. SC-23 testi bir hata buldu: salt okunur firmware değeri önizlemede "bu makinede yok" sayılıyordu; düzeltildi. |
| K-06 | **Açık.** Donanım gerekir. 2. adımdaki "K-01 dışında" notu artık geçerli değil: kontrol o sahnelerde de sürmeli. |
| K-07 | Düzeneğin yanına `README.md` kondu; klasör duruyor. |
| K-08 | 6 metin kataloğa eklendi. |

Doğrulama: CTest 178 testin hepsi geçti; `scenes-*` ASan/UBSan ile de temiz. Rust testleri, clippy ve CI'daki Python testleri geçti.
K-01, K-02, K-03, K-04, SC-17, SC-20, SC-21, SC-24 ve SC-25/26 düzeltmeleri bir kopyada geri alındı; ilgili senaryo her
birinde başarısız oldu. SC-22, SC-27 – SC-31 testleri için bu deneme yapılmadı.

## 1. Özet

34 bulgunun hepsi için düzeltme `main` ve `experimental` dallarında. Maddeler kodda yeniden tarandı: 32'si kod olarak
tamam, **SC-05 ve SC-33 kısmen tamam**. Ayrıca SC-01'in uyarı önerisi yapılmadı. Hiçbir düzeltme gerçek donanımda denenmedi.

| No | Kalan iş | Tür | Önem |
|---|---|---|---|
| K-01 | Komutu veya AMD ayarı olan sahnede oyundan sonra sıcaklık kontrolü geri gelmiyor (SC-05) | Davranış, karar gerek | Orta |
| K-02 | Oyun sahnesi seçilirken desteklenmeyen ayar uyarısı yok (SC-01) | Eksik öneri | Düşük |
| K-03 | Sahne motoru ve import metinlerinin bir kısmı hâlâ İngilizce (SC-33) | Çeviri | Düşük |
| K-04 | 59.94 Hz, sunulmuyorsa "60 Hz (not offered now)" görünüyor (SC-13 yanında) | Küçük hata | Düşük |
| K-05 | Bazı düzeltmelerin davranış testi yok | Test | Orta |
| K-06 | Gerçek donanım denemesi | Doğrulama | Yüksek |
| K-07 | `run.sh` düzeneği güncel kodda anlamlı sonuç vermiyor | Belge/araç | Düşük |
| K-08 | Scenes sayfası dışında 6 çevrilmemiş metin | Kapsam dışı | Düşük |

## 2. Ayrıntılar

Satır numaraları `c273aef` içindir.

### K-01: Kısmi sahnede sıcaklık kontrolü geri gelmiyor

**Yer:** `gui/src/scenes.cpp:1224` (`adoptScene`), `centurion-gamemode.rs:1051` (`window_only`), `:1488`.
**Kanıt:** kod okunarak bulundu, çalıştırılarak denenmedi.

İki düzeltmenin birleşiminden doğuyor. SC-01 kararı gereği `centurion-gamemode`, sahnede *before*, *after*, AMD denemesi veya canlı
efekt varsa sonucu "kısmi" yazıyor. SC-05 düzeltmesi ise yalnızca tam başarılı sahneyi devralıyor (denetimin kabul koşulu
"kısmi sahnede çalışmaz" diyordu). Sonuç: hem bu ayarlardan biri hem sıcaklık kontrolü veya yük kuralı olan bir sahneye oyundan
dönülünce kontrol çalışmıyor. Pencere kısmi bir sahneden sonra yeniden başlatılırsa da aynı.
Sahne listesi "kısmi" gösteriyor, ama sıcaklık kontrolünün durduğunu söylemiyor.

**Karar:** (a) yalnızca pencereye ait adımlar eksikse yine devral; başarısız donanım adımı varsa devralma, ya da (b) şimdiki gibi
kalsın ve durum satırında "sıcaklık kontrolü çalışmıyor" yazsın. **Önerim (a).** Bunun için `external_result` içine nedeni ayıran
bir alan gerekir (ör. `failed: bool`); `partial` tek başına ikisini ayırmıyor.
**Kabul:** `after` + `adaptive` sahnesine oyundan dönünce `policyTimer_` çalışır; güç profili adımı başarısızsa çalışmaz.
Test yeri: `sceneengine_test.cpp`, `policy` senaryosu.
**O zamana kadar:** sahneyi pencereden elle bir kez uygulamak kontrolü başlatır.

### K-02: Oyun sahnesi seçiminde uyarı

**Yer:** `gui/src/optimizetab.cpp:1362`. Desteklenmeyen ayarlar artık uygulama sonucunda görünüyor, seçim anında görünmüyor.
**Öneri:** seçili sahnenin `scenes::resolve()` sonucunda `amd`, `effect`, `before` veya `after` varsa seçim kutusunun altında
kısa bir not göster. Rust'taki `window_only` listesiyle aynı kalmalı. Metin `centurion_tr.ts` ister.

### K-03: Çevrilmemiş metinler

Sekmenin kendi metinleri (`scenestab.cpp`) tamam. Kalanlar:

- `scenes.cpp:1877` (`preview`): yaklaşık 20 satır ("Nothing to change…", "runs as you; cannot be undone…" gibi).
- `scenes.cpp` ve `scenestudio.inc`: adım adları ve ayrıntıları ("Power profile", "condition not met", "Temporary scene needs an
  idle…"). **Dikkat:** adım adları kodda karşılaştırılıyor (`"GPU curve"`, `"Fan curve"`, `"Hook · "`) ve günlüğe yazılıyor.
  Adı değil, yalnızca gösterimi çevir.
- `bundle.cpp:104` (`importFrom`): import pencerelerinin eski metinleri. Yeni otomatik geçiş sorusu çevrildi, bu yüzden pencereler
  şu an karışık dilde. **Dikkat:** `scenestab.cpp` hatayı `startsWith("Import failed")` ile tanıyor; çevrilirse bu ayrım bozulur,
  önce başarı bilgisini ayrı taşı.

### K-04: 59.94 Hz etiketi

**Yer:** `scenestab.cpp:1260`. Kayıtlı hız şu an sunulmuyorsa etiket ondalıksız yazılıyor. Kayıtlı değer doğru korunuyor, yalnızca
görünüş yanlış. **Öneri:** sunulan hızlar gibi, tam sayı değilse iki ondalık.

### K-05: Test eksikleri

Davranış testi olanlar: SC-02 – SC-16, SC-19, SC-32, SC-34 (`sceneengine_test.cpp`,
`ctest -R "^scenes-"`; SC-01, SC-11, SC-15 ve SC-18 ayrıca Rust birim testlerinde). 9 senaryonun
hepsi eski kodda başarısız oldu; her senaryo ilk hatada durduğu için içindeki her kontrol ayrı ayrı denenmedi. Kalanlar:

| Bulgu | Bugünkü koruma | Yazılması gereken |
|---|---|---|
| SC-25, SC-26 | Yok | Kurallar penceresini aç; kuralsız AC seçimi kaydedilsin, boş satır engel olmasın |
| SC-27 | Yok | Custom'ı üst sahneden alan sahnede uyarı çıkmasın |
| SC-29 | Yok | 200'den fazla olayda arşiv kaydı gösterilsin |
| SC-17 | Politika testi + kaynak kodu denetimi | NVIDIA kapalıyken yalnızca CPU isteği helper'a gitsin |
| SC-18 | Rust testi, yalnızca NVIDIA olmayan makinede çalışan kısım | Başarısız ön adımda düşen eğri adı günlükte görünsün |
| SC-20 – SC-24, SC-31, SC-33 | Yalnızca kaynak kodu denetimi (`scenes_audit_static_test.py`) | Davranış testi; SC-24 için sahte Ryzen gerekir |
| SC-28, SC-30 | Yalnızca mesaj metni | SC-30: capture sürerken düzenleyiciyi yenile |

### K-06: Gerçek donanım denemesi

Sırayla dene; her adımda Execution Log sonucuna bak.

| # | Deneme | Beklenen | Bulgu |
|---|---|---|---|
| 1 | Üst sahnesi olan sahneyi oyun sahnesi yap, oyunu başlat ve kapat | Üst sahnenin ayarları uygulanır, çıkışta önceki sahne döner | SC-01, SC-05 |
| 2 | Sıcaklık kontrolü olan sahnedeyken 1'i yinele; sonra pencereyi yeniden başlat | Kontrol iki durumda da sürer (K-01 dışında) | SC-05 |
| 3 | GPU eğrisi ve hatalı *After success* komutu olan sahne | Eğri 20 sn sonra gelir, profil geri dönmez, sonuç "kısmi" | SC-04 |
| 4 | Etkin kural Performance vermişken uyut ve uyandır | Profil Performance kalır | SC-10 |
| 5 | NVIDIA kapalı, CPU limitleri WMI ile yazılan sahne | CPU limitleri uygulanır, GPU değerleri "atlandı" | SC-17 |
| 6 | CPU + GPU WMI limitli sahneyi önce otomatik, sonra elle, sonra yine otomatik uygula | İlki onay ister, elle uygulamadan sonra otomatik çalışır | SC-17 |
| 7 | Üstte mod, altta yenileme hızı olan sahne (KDE) | Alt sahnenin hızı geçerli | SC-11 |
| 8 | Çok düşük CO ofsetli sahneyi elle uygula | Soru bir kez ve sahne başlamadan gelir | SC-24 |
| 9 | Şarj aletini çıkar ve tak | Pil ve AC sahneleri uygulanır | genel |
| 10 | Klavye ışığı veya canlı efekt başarısız olsun | Sonuç "kısmi", güç profili denetimi sürer | SC-20, SC-21 |

5 ve 6 için WMI ile limit yazan bir Legion gerekir.

### K-07: Eski düzenek

`docs/qa/scenes-2026-12-22/run.sh` yalnızca `4f7bee6` içindir. Güncel kodda 16 senaryo da `exit 0` verir, ama testin yolları
değiştiği için sahte güç profili okunmaz ("profile unreadable") ve çıktı yanıltıcıdır. Yerine `ctest -R "^scenes-"` kullan.
Klasör denetimin kanıtı olarak duruyor; silmek istenirse ayrı bir karar.

### K-08: Kapsam dışı

Katalogda karşılığı olmayan metinler: `Tray` 3 (sahne sonucu bildirimleri), `FwattrTab` 3 (geri alınamayan değer uyarıları). Bu çalışmadan önce de eksiktiler. `lupdate` ayrıca `Text` bağlamında 143, `OptimizeTab`
bağlamında 6 NPU metni gösterir; ilki `HealthTesting` (`testingmodel.cpp:34`), ikincisi `RyzenTab` bağlamında çevrili.

## 3. Bilinmesi gereken davranış değişiklikleri

- CPU ve GPU WMI limitleri artık iki ayrı root isteği. İkisini birden yazan sahne bir kez elle uygulanmalı.
- Komutu, AMD ayarı veya canlı efekti olan oyun sahnesi artık "kısmi" görünür; GPU eğrisi yine uygulanır.
- Import otomatik geçişi varsayılan olarak kapalı içe aktarır.
- Custom dışında profil seçen alt sahne, üstten firmware limiti ve fan tablosu almaz.

## 4. Doğrulama (birleşik kod, `c273aef`)

| Kontrol | Sonuç |
|---|---|
| CTest, `QT_QPA_PLATFORM=offscreen` | 171/171 |
| `cargo test --workspace --locked` | Başarısız test yok |
| `cargo clippy --workspace --all-targets -- -D warnings` | Temiz |
| CI'daki Python testleri | Hepsi geçti |

## 5. Önerilen sıra

1. K-06, 1 – 4. adımlar (özel donanım gerektirmez).
2. K-01: önce karar, sonra düzeltme ve test.
3. K-05: SC-25, SC-26, SC-27, SC-29 testleri.
4. K-02, K-03, K-04 birlikte.

Devralan için: Türkçe yanıt, İngilizce kod ve commit; CHANGELOG kaydı 0.9.0 altına; yeni metinler `gui/i18n/centurion_tr.ts` içine.
Bu rapor kod veya push onayı değildir.
