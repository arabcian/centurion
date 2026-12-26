# Ryzen Curve sayfası: hata denetimi ve devir raporu

22 Aralık 2026 · arabcian/centurion · incelenen commit: `d49e45b` (`experimental` ile aynı)

**Durum: RC-01 … RC-15 kodlandı** (0.9.0). Aşağıdaki bulgular ve satır numaraları düzeltmeden önceki koda aittir.

- Kararlarda raporun önerileri uygulandı: RC-01 kaydederken sorar; RC-03'te ofset 0'a döner, metinler düzeldi; RC-12'de
  yalnızca ipucu ve el kitabı düzeldi.
- RC-04 sahne sırası (kullanıcı kararı): CCD parktayken onu geri getiren sahnede Optimizations adımı Ryzen eğrisinden önce
  çalışır. CCD'yi park eden sahnede ve diğerlerinde sıra aynıdır. Aynı kural `centurion-gamemode` içinde de var.
- RC-06'da SMT kapalıyken telemetri korunur, çünkü 8 çekirdeği de görünen CCD'de kayma olmaz.
- `run.sh` artık geçti/kaldı denetimidir; önceki çıktı `output.txt`, yeni çıktı `output-after.txt` içinde.
- Gerçek donanımda denenmedi. Bölüm 6'daki 9955HX3D kabulü hâlâ gerekli.

## 1. Özet

15 bulgu var: 1 yüksek, 6 orta, 8 düşük. En önemlisi RC-01: kaydedilen profil, ekranda denenen ofsetten daha agresif
bir eğri uygulayabiliyor ve "✓ verified" rozeti denenmemiş eğriye verilebiliyor.

Helper'ın SMU yazma, geri okuma ve geri alma kodunda hata bulunmadı. Sorunlar GUI'nin ne gösterdiği, ne kaydettiği ve
helper davranışını nasıl anlattığında.

**Kapsam:** `gui/src/ryzentab.*`, `ryzenadvanced.*`, `trialbar.*`, `ryzenverification.h`, `ryzenprofilediff.h`, `slotmap.h`,
`scenes.cpp::applyCpuProfile`, `ryzen-co-helper.rs`, `ryzen-co/{curve,trial,preset}.rs`, `smu/readback.rs`, `ryzen_mon.rs`;
`smu.rs` içinde aile tablosu, aralıklar, kodlama ve mailbox. SMU Telemetry, Raw PM Table, CO Search ve
`smu/advanced` ayrıntılı incelenmedi.

**Kanıt türleri**
- **TEST:** gerçek `RyzenTab` kodu, simüle SMU ile ekransız çalıştırıldı ve sorun görüldü.
- **KOD:** çağrı zinciri okunarak bulundu, çalıştırılmadı.

Hiçbir bulgu gerçek Ryzen donanımında denenmedi.

## 2. Bulgular

| No | Önem | Kanıt | Sorun |
|---|---|---|---|
| RC-01 | Yüksek | TEST + KOD | All-core değişikliği kaydedilince profil eski per-core değerleri uyguluyor |
| RC-02 | Orta | TEST | Uygulama, sıfırlama ve geri almadan sonra ofset alanları eski kalıyor |
| RC-03 | Orta | TEST + KOD | "Disable" ve "CCD0 only" slotu atlamıyor, ofsetini 0 yapıyor |
| RC-04 | Orta | KOD | CCD parktayken per-core uygulama her zaman reddediliyor, arayüz "atlanıyor" diyor |
| RC-05 | Orta | TEST | Kaydedilmemiş ofsetler sekmeye dönünce siliniyor |
| RC-06 | Orta | TEST | Eksik çekirdekli CCD'de MHz, V, W ve CPPC yanlış slotta gösteriliyor |
| RC-07 | Orta | TEST | Pencere kilitlenince telemetri kaydı durdurulamıyor |
| RC-08 | Düşük | TEST | Geri alma çakışmasının nedeni günlüğe yazılmıyor |
| RC-09 | Düşük | TEST | Keep reddedilince deneme sürerken düğmeler kayboluyor |
| RC-10 | Düşük | TEST | +21 ile +50 arası per-core değer uyarısız boş kaydediliyor |
| RC-11 | Düşük | KOD | Strix Point, Krackan ve Strix Halo'da desteklenmeyen per-core tablosu açık |
| RC-12 | Düşük | KOD | "Apply profile", işaretli "Trial apply" seçeneğini uygulamıyor |
| RC-13 | Düşük | TEST + KOD | Durmuş akışın son V/W değerleri canlı gibi görünüyor |
| RC-14 | Düşük | TEST | Silinen profilin adı sonraki uygulamalara yazılıyor |
| RC-15 | Düşük | KOD | Küçük arayüz sorunları |

### RC-01: Kaydedilen profil, denenen eğriden farklı

**Yer:** `ryzentab.cpp:1162` (`currentState`), `:1175` (`saveProfile`), `:1222` (`namedProfile`), `scenes.cpp:1638`,
`centurion-gamemode.rs:1494`.

**Nasıl oluşuyor**
1. Canlı okuma all-core alanını ve 16 slotu birlikte dolduruyor; örneğin hepsi -20.
2. Kullanıcı all-core alanını -10 yapıp uyguluyor. SMU'da her çekirdek -10 oluyor, slot alanları -20 kalıyor.
3. "Save" iki değeri de yazıyor: `coall=-10` ve 16 slotta `coper=-20`.
4. Sahne, tepsi, oyun modu ve "Apply profile", per-core değer varsa `coall`'u yok sayıyor. Sonuç: **-20 uygulanıyor.**

**İkinci etki:** kayıttan sonra "Apply All-Core" -10 gönderiyor ama isteğe `profile: "A"` ekliyor. Curve stability testi bu
-10 eğrisiyle geçerse rozet, gerçekte -20 uygulayan A profiline verilir.

**Öneri**
- Kaydederken all-core değeri doluysa ve etkin bir slot ondan farklıysa kullanıcıya sor: "All-core" mu, "Per-core" mu?
  Seçilmeyen grubu dosyaya yazma.
- `namedProfile()` işlemi parametre olarak alsın ve adı yalnızca profilin gerçekten uygulayacağı işlemde eklesin:
  geçerli slot değeri varsa `set_coper_batch`, yoksa `set_coall`.

**Kabul:** yukarıdaki adımlarda all-core seçilince profil -10 uygular; per-core profil yüklüyken "Apply All-Core" isteğinde
`profile` alanı olmaz.

**Mevcut profiller etkilenmiş olabilir.** Bu komut iki değeri çelişen dosyaları listeler:

```bash
jq -r '.coall as $a | [.cores[]? | select(.disabled != true and .coper != null) | .coper] as $c | select($a != null and any($c[]; . != $a)) | input_filename' ~/.config/ryzen-curve-optimizer/profiles/*.json
```

### RC-02: Yazmadan sonra alanlar yenilenmiyor

**Yer:** `ryzentab.cpp:1031` (`runOp` yanıtı), `:961` (`trialControl`).

Testte sıfırlamadan sonra SMU 0 iken sayfa -10 gösterdi. Bu durumda "Apply Per-Core" eski eğriyi geri yazar. Alanlar ancak
sekmeden çıkıp dönünce, o da profil yüklü değilse yenileniyor. Deneme süresi dolunca da aynı.

**Öneri:** başarılı yazma, sıfırlama ve geri almadan sonra, yüklü profil yoksa `requestLiveOffsets()` çağır. Profil yüklüyse
alanları koru, ama canlı eğrinin farklı olduğunu kısa bir notla göster. RC-05 ile birlikte ele alınmalı.

**Kabul:** sıfırlamadan sonra alanlar 0 gösterir; yüklü profilin değerleri silinmez.

### RC-03: "Disable" ve "CCD0 only" ofseti sıfırlıyor

**Yer:** `ryzentab.cpp:399`, `:825`, `:978`; `ryzen-co-helper.rs:138`; `curve.rs:178`.

Arayüz "Disabled slots are skipped entirely" ve "exclude a slot from writes" diyor. GUI `reset` alanını göndermediği için helper
`reset_first=true` kullanıyor ve listede olmayan her slotu 0 yapıyor. Testte S4 devre dışıyken -20'den 0'a, "CCD0 only"
modunda bütün CCD1 -20'den 0'a düştü. Boş bırakılan alanlar da aynı. 0 stok değerdir, yani sonuç güvenli tarafta; ama
kullanıcı undervolt'unu farkında olmadan kaybediyor.

**Öneri:** davranışı koru, çünkü profiller tam eğri tanımlıyor. Metinleri düzelt: "Not sent; its offset returns to 0."
"CCD0 only" seçiliyken CCD1'in 0 olacağını uygulamadan önce yaz. Slotun mevcut değerini korumak istenirse ayrı bir karar
gerekir (`reset:false`); bu, sahne ve oyun modunu da etkiler.

**Kabul:** metinler ve Türkçe çevirileri helper davranışıyla aynı şeyi söyler.

### RC-04: Park edilmiş CCD ile per-core uygulanamıyor

**Yer:** `ryzentab.cpp:984`, `:1001`, `:1502`; `readback.rs` (`all_cores_online`); `ryzen-co-helper.rs:184`.

Arayüz park edilmiş CCD'yi atlayıp kalanını uygulayacağını söylüyor. Helper ise per-core yazmadan önce tam geri okuma
istiyor ve bir CCD çevrimdışıysa reddediyor. İstek her zaman "No offsets written" ile bitiyor. Trial apply açıkken all-core da
reddediliyor. Normal all-core ve sıfırlama çalışıyor.

Sahnelerde CPU eğrisi Optimizations adımından önce uygulanıyor (`sceneplanfields.h`). Bu yüzden CCD'yi parktan çıkaran bir
sahne, aynı geçişte per-core eğriyi uygulayamaz.

**Öneri:** helper kontrolünü gevşetme. CCD parktayken "Apply Per-Core" düğmesini kapat ve nedenini yaz: "Bring the parked
CCD online first." Sahne sırası için ayrı karar al.

**Kabul:** park durumunda istek gönderilmez, neden ekranda görünür.

### RC-05: Kaydedilmemiş ofsetler siliniyor

**Yer:** `ryzentab.cpp:1353` (`updateCurveMonitor`), `:1470`.

Kullanıcı S0=-7, S1=-8 yazıp başka sekmeye geçiyor. Bu sırada sahne CO yazarsa veya bilgisayar uyuyup uyanırsa, dönüşte
otomatik okuma bütün alanların üstüne yazıyor. Kodun yorumu elle yapılan değişikliklerin korunacağını söylüyor, ama okuma
başarılı olunca korunmuyor.

**Öneri:** elle değiştirilmiş alan varsa otomatik okumayı başlatma; araç ipucunda canlı değerlerin değiştiğini belirt.
"Refresh live CO" düğmesi bugünkü gibi her şeyi yenilesin.

**Kabul:** aynı senaryoda -7 ve -8 kalır; düğmeye basınca canlı değerler gelir.

### RC-06: Eksik çekirdekli CCD'de telemetri kayıyor

**Yer:** `ryzentab.cpp:87`, `:1509`, `:1600`, `:1664`, `:1729`, `:1770`.

Sayfa, listedeki n. çekirdeği Sn slotu sayıyor. Çekirdek 2 ve 5'i olmayan CCD'de SMU 0, 1, 3, 4, 6, 7 slotlarını döndürdü.
Tabloda olmayan S2, CPU3'ün saatini gösterdi; S6 ve S7 boş kaldı. Ofsetler doğru slotta; yanlış olan CPU ipucu, MHz, V, W ve
CPPC. Kullanıcı yanlış çekirdeği ayarlayabilir. Tek tek kapatılmış CPU'larda da kayma olur ve sayfa hiç uyarmaz.
16 çekirdekli 9955HX3D bütün CPU'lar açıkken etkilenmez.

**Öneri:** CO Search'ün kullandığı `ryzen::slotMappingProblem()` sonucunu burada da kullan. Boş değilse bu sütunlarda "–"
göster ve nedeni bildirim kutusuna yaz. Slotları tahminle eşleme.

**Kabul:** `run.sh` içindeki `harv` senaryosunda hiçbir slot başka CPU'nun değerini göstermez.

### RC-07: Kilitliyken kayıt durdurulamıyor

**Yer:** `ryzentab.cpp:632`, `:633`.

Kilit devreye girince "Stop recording" ve "VID + power" birlikte kapanıyor. 10 dakika boşta kalınca otomatik kilit bunu
kendiliğinden yapıyor. Kayıt diske yazmaya devam ediyor. Durdurmak için kilidi açmak veya sekmeden ayrılmak gerekiyor.

**Öneri:** `recordButton_->setEnabled(recording_ || (unlocked && msrOn_->isChecked()))`.

**Kabul:** kayıt sırasında kilitlenince düğme açık kalır ve kaydı durdurur.

### Düşük önemdekiler

- **RC-08** (`:1107`): `reportRollback`, `conflict` sonucunu tanımıyor. "CCD0/S3 … changed by another writer" açıklaması
  kayboluyor. *Öneri:* `conflict` dalı ekle, `rollback_detail` metnini yaz.
- **RC-09** (`:961`, `trialbar.cpp:143`): Keep, kilit veya süren başka bir işlem yüzünden reddedilirse çubuk kapanıyor.
  Helper'daki deneme sürüyor ve süre dolunca eğri geri alınıyor; kullanıcı yeniden Keep veya Revert yapamıyor.
  *Öneri:* istek başarısızsa ve süre dolmadıysa aynı kimlik ve süreyle `offerManaged()` çağır.
- **RC-10** (`:1162`, `:1175`): alan "25" yazmaya izin veriyor. Per-core değer uyarısız `null` kaydediliyor; all-core ise 25 olarak
  kaydedilip uygulamada reddediliyor. *Öneri:* kaydetmeden önce `applyPerCore` ile aynı doğrulamayı yap.
- **RC-11** (`smu.rs` `SPECS`): bu ailelerde `per_core=false`, her per-core istek reddediliyor. *Öneri:* tabloyu yalnızca izleme
  için göster, giriş alanlarını kapat ve nedenini yaz.
- **RC-12** (`:1286`): "Apply profile" sahne yolundan gidiyor ve deneme başlatmıyor. *Öneri:* düğmenin ipucunda belirt veya
  deneme desteği ekle; karar kullanıcının. `HANDBOOK.md:256` da "stock"a dönüldüğünü söylüyor; Ryzen'de önceki eğriye dönülüyor.
- **RC-13** (`:1758`, `:1971`): akış durunca `msr_` temizlenmiyor. Sekmeye dönünce ilk örneğe kadar, akış örnek vermeden
  çökerse süresiz eski değer görünüyor. *Öneri:* `stopMsrStream()` ve `finished` içinde temizle.
- **RC-14** (`:1273`): silmeden sonra `loadedName_` kalıyor. Yeni uygulamalar silinmiş adla kaydediliyor ve otomatik canlı okuma
  kapalı kalıyor. *Öneri:* silinen ad yüklü profilse `loadedName_` ve `loadedState_` değerlerini temizle.
- **RC-15:**
  - Kilitliyken çekirdek tablosunun kaydırma çubuğu kapalı. 1100x620'de son satırlar görünmüyor; 1765x765'te sorun yok.
  - `currentChanged` iki kez bağlı (`:363`, `:690`); sekme geçişinde yenileme iki kez çalışıyor.
  - Günlük renkleri ilk kullanımdaki temada kalıyor (`:864`).
  - Çevrilmeyen metinler var: "✓ verified", "· parked", kutu ve sütun başlıkları, bazı ipuçları.
  - 256 KiB üstü profil dosyasında hata penceresi anlamlı bir neden göstermiyor (`:1231`).

## 3. Sorun bulunmayan noktalar

- Aralık, tamsayı ve yinelenen slot kontrolleri; -35 altı için ayrı onay.
- Per-core yazma stoktan geçmiyor, yalnızca değişen slotları yazıyor; yazma sonrası geri okuma doğrulanıyor.
- Geri alma başka bir aracın değiştirdiği değeri ezmiyor. Deneme GUI kapansa da helper tarafından geri alınıyor.
- GUI ile helper arasındaki CO alt sınırları (-30 / -50) aynı.
- Curve Shaper / iGPU ve PBO / DPTC sayfalarında mod değişimi, eski okuma ve Keep onayı kontrolleri.

## 4. Çalıştırılan testler

| Test | Sonuç |
|---|---|
| `cargo test -p centurion-helpers --bin ryzen-co-helper` | 29 geçti |
| `cargo test -p centurion-helpers --lib smu` | 40 geçti |
| `docs/qa/ryzen-curve-2026-12-22/run.sh` | Çalıştı; çıktı `output.txt` içinde. Bulguları gösterir, geçti/kaldı testi değildir |

Çalıştırılmayanlar: tam GUI derlemesi, CTest, gerçek donanım, açık tema ve Türkçe arayüz görünümü.
Kilitliyken fare tekerleği denendi ama simüle olay kilitsizken de kaydırmadığı için sonuç geçersiz.

## 5. Önerilen sıra

1. **RC-01.** Sonra yukarıdaki komutla mevcut profilleri kontrol et.
2. **RC-02 + RC-05.** Aynı yenileme kodu; birlikte yaz.
3. **RC-03 + RC-04.** Metin ve düğme durumu.
4. **RC-06, RC-07.**
5. **RC-08, RC-09, RC-10, RC-14.** Birkaç satırlık düzeltmeler.
6. **RC-11, RC-12, RC-13, RC-15.**

**Kullanıcı kararı gerekenler**
- RC-01: kaydederken sorulsun mu, yoksa son düzenlenen grup mu yazılsın? Öneri: sorulsun.
- RC-03: devre dışı slot 0 mı olsun, mevcut değerini mi korusun? Öneri: 0 kalsın, metin düzelsin.
- RC-04: sahnelerde parktan çıkarma CPU eğrisinden önceye alınsın mı?
- RC-12: "Apply profile" deneme desteklesin mi?

## 6. Devralacak modele talimat

- Türkçe yanıt ver; kod, yorum ve commit İngilizce olsun.
- Önce `git fetch origin` ile `experimental` ucunu doğrula. `d49e45b` sonrası değişiklik varsa satır numaralarını yeniden bul.
- Her madde için kullanıcıdan ayrı **Yaz / Atla** onayı al. Bu rapor kod veya push onayı değildir.
- Yalnızca ilgili satırları değiştir. Helper'daki güvenlik kontrollerini gevşetme.
- Yeni görünen her metin için `gui/i18n/centurion_tr.ts` çevirisi ekle. CHANGELOG kaydı 0.9.0 altına.
- Düzeltmeden önce ve sonra `docs/qa/ryzen-curve-2026-12-22/run.sh` çalıştır (yaklaşık 20 saniye); sonra GUI'yi derle.
- Harness, `RyzenTab`'ın özel üyelerine erişir ve helper'ı taklit eder; üye adları değişirse `harness.cpp` güncellenmeli.
- Donanım kabulü 9955HX3D üzerinde yapılmalı. RC-01 için küçük değerler yeterli: canlı -5 iken all-core -3 kaydet, profili
  uygula, "Refresh live CO" ile -3 gör.

## Ek: alt sekmelerin denetimi (RC-16 … RC-24)

İlk denetim bu sayfaları ayrıntılı incelememişti. Bu turda Curve Shaper / iGPU, PBO / DPTC, SMU Telemetry, Raw PM Table
ve CO Search arayüzü ile `smu/advanced.rs`, `ryzen-co/trial.rs`, `ryzen-co/preset.rs` ve `pmtable.rs` okundu. Hepsi düzeltildi.

| No | Önem | Bulgu | Düzeltme | Kontrol |
|---|---|---|---|---|
| RC-16 | Yüksek | PBO / Shaper denemesi sürerken *Reset* deneme kaydını siler. "Revert now" hep "No matching Ryzen CO trial" alır; sayfalar ve eğri düğmeleri uygulama kapanana kadar kilitli kalır. | Helper `trial_missing` döndürür, arayüz denemeyi kapatıp canlı değerleri okur. | `ryzenadvanced_test.cpp` (önce başarısız, sonra geçti) |
| RC-17 | Yüksek | CO Search sırasında "doğrulamayı tekrarla" işaretlenirse, stok ölçümü olmadığı için arama saatler sonra doğrulamada iptal olur. | Stok ölçümü yoksa kutu arama sırasında işaretlenemez. | Ekran dışı pencere testi |
| RC-18 | Orta | Süre tahminleri "Kendi testiniz" süresini (240 dk'ya kadar) saymaz. | Tahmin, onay ve kalan süreye eklendi. | Ekran dışı pencere testi (tahmin); onay ve kalan süre yalnızca kod okuması |
| RC-19 | Düşük | Başlatma onayı çekirdeklerin Start değerlerini yok sayar; pencerede yazandan uzun süre gösterir. | Aynı Start değerleri kullanılır. | Kod okuması |
| RC-20 | Orta | Stok sıfırlaması başarısız olunca "Aramayı başlat" pencere kapanana kadar kapalı kalır. | Yeniden açılır; kayıtlı arama önce kurtarma sorusunu getirir. | Ekran dışı pencere testi |
| RC-21 | Orta | "Profil doğrula" Shaper / iGPU / PBO ayarlarını uygulamaz ve yeni profile kopyalamaz, ama bunu söylemez. | Onay penceresinde yazılır. | Kod okuması |
| RC-22 | Düşük | Oturum dışa aktarırken XML veya Markdown seçilip uzantı yazılmazsa JSON yazılır. | Seçilen türün uzantısı eklenir. | Kod okuması |
| RC-23 | Düşük | Raw PM Table'ın # sütunu tema değişince eski renkte kalır. | Renk her çizimde yenilenir. | Kod okuması |
| RC-24 | Düşük | Türkçe: CO Search'te *Start* sütunu "Başlat" yazıyor; "uygula" düğmelerinin yazısı kesiliyor. | Başlık "Start", düğmeler yazıya göre genişler. | Ekran görüntüsü |

Curve Shaper / PBO yazma sınırları, geri alma ve onay kodunda ayrıca hata bulunmadı. PM tablosu ofsetlerinin doğruluğu
yalnızca gerçek donanımda kontrol edilebilir; "aday" işaretli alanlar bu yüzden adaydır.

## İkinci tur, 2026-12-26 (RC-25 … RC-28)

Başlangıç `28b0b03`. Sayfa ile arkasındaki okuma, doğrulama, uygulama, kaydetme ve geri alma kodu baştan okundu. Dört hata düzeltildi;
dördü de `run.sh` ile eski kodda başarısız, yeni kodda başarılı. Harness yeni sayfa kodu için onarıldı, `fused` örneği eklendi.

| No | Önem | Bulgu | Düzeltme |
|---|---|---|---|
| RC-25 | Orta | Tüm çekirdek ofseti etkinken eksik doldurulmuş çekirdek profili kaydedilirse, profil uygulanınca boş çekirdekler sessizce 0 olur. | Kaydetmeden önce sorulur. |
| RC-26 | Orta | Helper'ın çoktan bitirdiği deneme için Koru / Geri al başarısız olur ve geri sayım yeniden başlar. | Denemenin bittiği yazılır, canlı değerler okunur. |
| RC-27 | Orta | Sonucu bilinmeyen başarısız yazmadan sonra sayfa eski ofsetleri canlı gibi gösterir. | Canlı değerler yeniden okunur. |
| RC-28 | Yüksek | Kapalı çekirdekli işlemcide Linux kalanları 0'dan sıralarsa sayfa eşlemeyi doğru sanır, ofset yanlış çekirdeğe gidebilir. | SMU'nun yanıt verdiği yuvalar da karşılaştırılır; uyuşmazsa çekirdek başına yazma kapanır. |

9955HX3D'de kapalı çekirdek yok, RC-28 orada görülmez. Gerçek donanımda denenmedi.
