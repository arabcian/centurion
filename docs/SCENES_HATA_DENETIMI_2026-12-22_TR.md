# Scenes sayfası: hata denetimi ve devir notu

22 Aralık 2026 · arabcian/centurion · incelenen commit: `4f7bee6` (`main` ve `experimental` aynı)

Bu not denetimin kaydıdır; satır numaraları ve aşağıdaki "Yama" sütunu `4f7bee6` içindir.

**Durum (22 Aralık 2026):** 34 bulgu için düzeltme yapıldı; kalan işler `SCENES_KALAN_ISLER_DEVIR_2026-12-22_TR.md` içinde. Gerçek donanımda denenmedi
(bölüm 6 hâlâ geçerli). SC-01 kararı: yalnızca pencerenin çalıştırabildiği adımlar sahneyi "kısmi" yapar, GPU eğrisi iptal
edilmez. Testler: `gui/tests/sceneengine_test.cpp`, `gui/tests/scenepolicy_test.cpp`, `gui/tests/scenes_audit_static_test.py`
ve `centurion-gamemode` birim testleri. `run.sh` yalnızca `4f7bee6` içindir; yerine `ctest -R "^scenes-"` kullanılır.

## 1. Özet

34 bulgu var: 5 yüksek, 13 orta, 16 düşük. 16'sı çalıştırılarak görüldü (TEST), 18'i kod okunarak bulundu (KOD).

En önemlisi SC-01: üst sahnesi (parent) olan bir sahne oyun sahnesi seçilirse oyun başlarken **hiçbir ayar uygulanmıyor, ama
sonuç "başarılı" görünüyor**. Düzeltilene kadar oyun sahnesi olarak üst sahnesiz, Studio ayarı olmayan bir sahne seç.

12 bulgu için denenmiş yama, 3 bulgu (SC-01, SC-05, SC-06) için eksik kalan yama önerisi `docs/qa/scenes-2026-12-22/` içinde. Yamalar ürüne uygulanmadı; gerçek donanımda hiçbir şey
denenmedi.

**Kapsam:** sahne motoru, Scenes sekmesi, Studio, otomatik geçiş ve kurallar, katmanlar, geçici sahne yığını, kilitler, import,
kısayollar, D-Bus, tepsi ve hızlı panel, CO Search'ün sahne uygulaması, `centurion-gamemode` sahne yolu.

## 2. Bulgular

| No | Önem | Kanıt | Yama | Sorun |
|---|---|---|---|---|
| SC-01 | Yüksek | TEST | Var, karar gerek | Oyun modu üst sahneyi ve Studio ayarlarını yok sayıyor, başarılı diyor |
| SC-02 | Yüksek | TEST | Var | Kilit zaman aşımı CO Search'ü takılı bırakıyor |
| SC-03 | Yüksek | TEST | Var | "On exit" komutunun hatası yeni sahneyi geri aldırıyor |
| SC-04 | Yüksek | TEST | Var | "After success" komutunun hatası başarılı sahneyi geri aldırıyor |
| SC-05 | Yüksek | TEST | Kısmen | Oyundan veya yeniden başlatmadan sonra sıcaklık kontrolü sessizce kapalı kalıyor |
| SC-06 | Orta | TEST | Kısmen | Kilit beklerken bilgi yok, zaman aşımından sonra eski sonuç görünüyor |
| SC-07 | Orta | TEST | Var | Oyun sırasında elle uygulanan sahnenin Studio komutu yanıltıcı mesajla reddediliyor |
| SC-08 | Orta | TEST | Var | Atlanan AMD GPU adımı ilgisiz NVIDIA eğrisini iptal ediyor |
| SC-09 | Orta | TEST | Var | Oyun başlayınca sıradaki elle seçim sessizce siliniyor |
| SC-10 | Orta | TEST | Var | Uykudan dönüş, etkin kuralın profilini eziyor |
| SC-11 | Orta | TEST | Var | Alt sahne, üst sahnenin ekran modunu ve firmware ayarını geçersiz kılamıyor |
| SC-12 | Orta | TEST | Var | Yığındaki sahne silinince Return kalıcı olarak takılıyor |
| SC-13 | Orta | TEST | Var | 59.94 ve 60 Hz karışıyor, kilitli sahne uygulanamıyor |
| SC-14 | Orta | TEST | Var | Eksik sahne ataması başka bir ayar değişince siliniyor |
| SC-15 | Orta | TEST | Yok | Import, listede görünmeyen sahneler yazıyor |
| SC-16 | Orta | KOD | Yok | Import, otomatik geçişi ayrıca sormadan açıyor |
| SC-17 | Orta | KOD | Yok | NVIDIA kapalıyken CPU limitleri de atlanıyor |
| SC-18 | Orta | KOD | Yok | Oyun modunda düşen GPU eğrisi raporlanmıyor |
| SC-19 – SC-34 | Düşük | Bölüm 3 sonu | SC-19 | Küçük hatalar |

## 3. Ayrıntılar

### SC-01: Oyun sahnesi hiçbir şey uygulamadan başarılı sayılıyor

**Yer:** `centurion-gamemode.rs:1039` (`apply_scene_traced`).

Bu yol yalnızca sahnenin kendi dosyasını okuyor. Üst sahne, katmanlar, ekran modu, ölçek, HDR, renk kaynağı, Studio komutları ve
AMD ayarı yok sayılıyor. Oyun başlangıcını, oyundan dönüşü ve pencere kapalıyken otomatik geçişi etkiliyor. Testte Performance ve
165 Hz veren bir üst sahnenin alt sahnesi `ok=true, steps=[]` döndürdü. Oyun sahnesi seçilirken de uyarı yok.

**Öneri:** `proposed-gamemode.diff`, GUI'nin `resolve()` kuralını Rust'a ekler; ekran modu, ölçek, HDR ve renk kaynağını uygular;
yalnız pencerenin yapabildiği ayarları açıkça bildirir.

**Karar gerekiyor:** diff bu bildirimi *başarısız adım* olarak yazıyor. Başarısız adım, ertelenmiş GPU eğrisini de iptal eder
(`:1384`). Yani komutu veya AMD ayarı olan bir oyun sahnesi, bugün aldığı NVIDIA eğrisini kaybeder. Önerim bunu yalnızca "kısmi"
saymak; diff aynen uygulanmamalı. Diff ayrıca SC-11 kuralını içermiyor; ikisi birlikte yazılmalı. `recover`, `adaptive` ve
`workload` da hâlâ bildirilmiyor.

**Kabul:** alt sahne üst sahnenin adımlarını çalıştırır; desteklenmeyen ayar sonuçta görünür; GPU eğrisi kaybolmaz.

### SC-02: Kilit zaman aşımı CO Search'ü takıyor

**Yer:** `scenes.cpp:1918`, `:1516`; `cosearchdialog.cpp:2347`, `:2820`.

Başka bir işlem sahne kilidini 30 saniye tutarsa motor vazgeçiyor ama CO Search'e haber vermiyor. Pencere "Waiting for in-flight
write before resetting" mesajında kalıyor ve arama iptal edilemiyor. Sonraki ilgisiz elle uygulama da "A conflicting operation is
still running" ile başarısız oluyor. Testte 33 saniye sonra geri çağrı sayısı 0'dı.

**Öneri:** zaman aşımında `trackedDone_` ve `trackedCpuLease_` temizlenir, geri çağrıya `failed` verilir.
**Kabul:** geri çağrı bir kez gelir, sonraki uygulama başarılı olur.

### SC-03 ve SC-04: Komut hatası çalışan sahneyi geri aldırıyor

**Yer:** `scenestudio.inc:45` (`enqueueHook`), `:143`, `:146`; `scenes.cpp:2002`, `:2441`.

- **SC-03:** A sahnesi otomatik uygulandıysa "On exit" komutu onaylanmamış olabilir. Kullanıcı B'yi uygulayınca A'nın komutu
  reddediliyor.
- **SC-04:** "After success" programı bulunamazsa, zaten doğrulanmış sahne başarısız sayılıyor.

İki durumda da ertelenmiş GPU eğrisi iptal oluyor. Geri alma seçeneği açıksa güç profili de Performance'tan Balanced'a dönüyor.

**Öneri:** yalnız "Before apply" komutu geri almayı tetiklesin. Diğerlerinin hatası sahneyi "kısmi" yapsın, donanım ayarına
dokunmasın. **Kabul:** profil Performance kalır, GPU eğrisi beklemeye devam eder, hata günlükte görünür.

### SC-05: Sıcaklık kontrolü sessizce kapanıyor

**Yer:** `scenes.cpp:1198` (`externalStateChanged`), `:1209`.

Oyun bitip aynı sahneye dönülünce sahne etkin görünüyor ama sıcaklık kontrolü, yük kuralı ve "On exit" komutu çalışmıyor. GUI
yeniden başlayınca da aynı.

**Öneri:** dışarıdan gelen sahne tam başarılıysa seçenekleri yeniden kur. Yama oyundan dönüşü düzeltiyor; **GUI yeniden başlatma
yamayla da düzelmedi.** Onun için açılışta aynı kurulum yapılmalı.
**Kabul:** iki durumda da politika zamanlayıcısı çalışır; kısmi sahnede çalışmaz.

### SC-06: Kilit beklerken yanlış durum

**Yer:** `scenes.cpp:1892-1930`. 30 saniye boyunca bekleme bilgisi yok. Zaman aşımından sonra önceki sahnenin bileşenleri yeni
denemenin sonucu gibi görünüyor. **Öneri:** "başka bir sahne işlemi bekleniyor" durumu göster, sonucu `rejected` yap, bileşen
listesini temizle. Yama yalnızca sonucu düzeltiyor.

### SC-07: Oyun sırasında elle uygulama

**Yer:** `scenestudio.inc:54`. Studio komutları oyunda her zaman engelleniyor; sahnenin normal komutu ise elle uygulamada
çalışıyor. Kullanıcı "scene ownership changed" görüyor ve GPU eğrisi iptal oluyor. **Öneri:** normal komutla aynı koşul:
`autoApply_ || trackedDone_`.

### SC-08: AMD adımı NVIDIA eğrisini iptal ediyor

**Yer:** `scenepolicy.h:36`, `scenes.cpp:2354`. Tepsiden veya otomatik uygulamada AMD adımı tasarım gereği atlanıyor, ama bu
NVIDIA eğrisini de iptal ediyor. **Öneri:** "AMD GPU" adımı da "Fan curve" gibi istisna olsun. Sahne yine "kısmi" görünür.

### SC-09: Sıradaki elle seçim kayboluyor

**Yer:** `scenes.cpp:2562`. Bir sahne uygulanırken ikincisi seçilir ve o sırada oyun başlarsa ikinci seçim iz bırakmadan
siliniyor. **Öneri:** "uygulanmadı: oyun başladı" mesajı göster.

### SC-10: Uykudan dönüş kuralı eziyor

**Yer:** `scenes.cpp:1128` (`resumePass`), `:1405`. Kural Performance vermişken uyanınca sahnenin Balanced profili uygulanıyor,
kural birkaç saniye sonra yeniden devreye giriyor. **Öneri:** kural etkinse, AC takılıysa ve profil hâlâ kuralınkiyse yeniden
uygulama yapma.

### SC-11: Alt sahne üst sahneyi geçersiz kılamıyor

**Yer:** `scenes.cpp:262` (`resolve`). Arayüz "Local choices win" diyor, ama:
- Alt sahnenin 60 Hz seçimi, üst sahnenin `2560x1600@165` moduna yeniliyor.
- Balanced seçen alt sahne, üstten gelen firmware limitleri yüzünden "needs the Custom power profile" ile başarısız oluyor.

**Öneri:** alt sahne yenileme hızı seçerse üstün modunu, mod seçerse üstün hızını düşür. Custom dışında profil seçerse üstün
firmware ve fan tablosunu düşür.

### SC-12: Silinen sahne Return'ü takıyor

**Yer:** `scenestudio.inc:280` (`popScene`). Her Return "scene 'A' not found" veriyor ve yığın ilerlemiyor. **Öneri:** olmayan
sahneleri bildirip atla.

### SC-13: 59.94 ve 60 Hz karışıyor

**Yer:** `scenestab.cpp:1240` (`fillRefresh`). 0,5 Hz içindeki son değer seçiliyor. Sahne açılır açılmaz "unsaved changes"
görünüyor; kilitliyse Apply "Unlock this scene before saving" ile duruyor. **Öneri:** en yakın değeri seç, kayıtlı değeri koru.

### SC-14: Eksik sahne ataması siliniyor

**Yer:** `scenestab.cpp:1693`, `:1711`. Pil sahnesinin dosyası yoksa seçim "leave as is" görünüyor. İlgisiz bir kutuyu
değiştirmek kayıtlı atamayı boşaltıyor. **Öneri:** "Gone (missing)" seçeneği ekle. Yeni metin `centurion_tr.ts` ister.

### SC-15: Import görünmeyen sahne yazıyor

**Yer:** `bundle.cpp:49` (`safeName`), `scenes.cpp:122` (`validName`), `centurion-gamemode.rs:999`. Import "Game (1)" ve "v1.2"
gibi adları kabul ediyor, Scenes sayfası göstermiyor. Rust tarafında "Foo (1)" adlı Optimizations profili sessizce atlanıyor ve
sahne başarılı sayılıyor. **Öneri:** importta her türün kendi ad kuralını kullan, uymayanı "reddedildi" say. Rust'ta geçersiz adı
başarısız adım yap.

### SC-16: Import otomatik geçişi açıyor

**Yer:** `scenestab.cpp:272`, `bundle.cpp:46`. Başka makineden gelen AC/pil atamaları ve kurallar hemen etkinleşiyor. Oysa import
yük kuralını ve sıcaklık kontrolünü bilerek siliyor. **Öneri:** otomatik geçişi kapalı içe aktar, sonra açmayı sor.

### SC-17: NVIDIA kapalıyken CPU limitleri atlanıyor

**Yer:** `scenes.cpp:2100-2118`, `centurion-gamemode.rs:1208`. Bazı makinelerde CPU limitleri de WMI ile yazılıyor. Pakette bir
GPU değeri varsa ve kart kapalıysa hepsi atlanıp "GPU value(s) skipped" deniyor. **Öneri:** yalnız `ctgp`, `boost_up` ve
`boost_down` değerlerini atla. **Kabul:** kart kapalıyken CPU değerleri helper'a gider.

### SC-18: Oyun modunda GPU eğrisi sessizce düşüyor

**Yer:** `centurion-gamemode.rs:1384`, `:1291`. Başka bir adım başarısızsa eğri iptal ediliyor ama günlüğe yazılmıyor. Kart
kapalıysa da adım başarılı sayılıyor; GUI aynı durumu "kısmi" gösteriyor. **Öneri:** iki durumu da nedeniyle yaz ve kısmi say.

### Düşük önemdeki bulgular

SC-19 TEST, diğerleri KOD.

| No | Yer | Sorun | Öneri |
|---|---|---|---|
| SC-19 | `scenestudio.inc:50` | Koşulu oluşmayan "On failure" komutu "✓" görünüyor | Durumu `not_needed` yap (yamada var) |
| SC-20 | `scenes.cpp:2605` | Geç gelen Reactive hatası kayıtlı günlüğe geçmiyor | `recordDeferredGpu` gibi kaydet |
| SC-21 | `scenes.cpp:2582` | Işık hatası, uygulama sonrası güç profili denetimini kapatıyor | Işık hatasını bu koşuldan ayır |
| SC-22 | `scenestudio.inc:301` | GPU yükü NVIDIA'da okunmuyor, yük kuralı çalışmıyor | Desteklenmiyorsa seçimi kapat |
| SC-23 | `scenes.cpp:1709` | Önizleme salt okunur firmware alanlarını ve geri alma adımlarını göstermiyor | Satırları ekle |
| SC-24 | `scenes.cpp:1643` | Eğri uyarı penceresi sahne kilidi tutulurken açılabiliyor | Kilitten önce sor; SC-02'yi de azaltır |
| SC-25 | `scenestab.cpp:1921` | Kural yokken AC sahnesi seçimi atılıyor ama "saved" deniyor | Koşulu kaldır |
| SC-26 | `scenestab.cpp:1820` | Kural penceresi boş satırla açılıyor, doldurulmadan kaydedilmiyor | Boş satırı yok say |
| SC-27 | `scenestab.cpp:1420` | Firmware uyarısı "skipped" diyor, adım gerçekte başarısız oluyor; üstten gelen Custom'ı görmüyor | Çözülmüş profili kullan, metni düzelt |
| SC-28 | `scenestab.cpp:236`, `:1568` | Kilitli sahnede Push mesajsız duruyor | Nedenini göster |
| SC-29 | `scenestab.cpp:129`, `:770` | Uzun işlemin kırpılmış canlı kaydı tam arşiv kaydını gizliyor | Arşiv kaydını tercih et |
| SC-30 | `scenestab.cpp:1522` | Capture sırasında düzenleyici yenilenirse sonuç sessizce kayboluyor | Mesaj göster |
| SC-31 | `scenestudioeditor.inc:141` | Studio'da OK, arkada düzenleyici değiştiyse girilenleri mesajsız atıyor | Pencereyi açık tut, uyar |
| SC-32 | `scenestab.cpp:554` | Dışarıda silinen sahnenin kilidi, aynı adlı yeni sahneye geçiyor | Olmayan adların kilidini temizle |
| SC-33 | `scenestab.cpp` (`:1420`, `:1604` ve diğerleri) | Birçok metin çevrilemiyor | `tr()` ve `centurion_tr.ts` |
| SC-34 | `scenestab.cpp:1085` | Dışarıda silinen sahnenin kaydedilmemiş hâli varken sekme açılışında pencere çıkıyor | Bildirimi sayfa içinde göster |

## 4. Yapılan testler

| Test | Sonuç |
|---|---|
| Kendi test programım, 16 senaryo, mevcut kod | SC-02 – SC-14 ve SC-19 görüldü (`output.txt`) |
| Aynı 16 senaryo, GUI yamasıyla | SC-05'in yeniden başlatma kısmı ve SC-06'nın bekleme/bileşen kısmı dışında düzeldi (`output-proposed.txt`) |
| Rust testi, `centurion-gamemode` | SC-01 ve SC-15'in Rust kısmı görüldü; diff ile SC-01 adımları çalıştı |
| CTest `scenerules`, `scenepolicy`, `sceneexternal` | 3/3 geçti; `scenepolicy` yamayla da geçti |
| Dört Python sahne testi | Geçti |
| `centurion-gamemode` testleri, diff ile | 22/22 geçti |

- Mevcut testler bu bulguların hiçbirini yakalamıyor.
- Test programı gerçek motoru ve sekmeyi ekransız çalıştırır; `pkexec`, helper'lar ve güç profili sahtedir. Çıktıdaki
  "helper is not installed" satırları bu yüzden.
- İlk çalıştırma, senaryolar aynı durum dosyasını paylaştığı için geçersizdi. Ayrılıp yeniden çalıştırıldı.
- SC-01 testi repoya eklenmedi; düzeltmeyle birlikte kalıcı test olarak yazılmalı. SC-15'in import kısmında yalnızca bu adlı
  dosyaların listede görünmediği denendi, import penceresi çalıştırılmadı.
- `centurion-hometab-test` derlendi ama çalıştırılmadı. Tam test paketi de çalıştırılmadı.

Tekrar çalıştırma (yaklaşık 1 dakika, root gerektirmez):

```bash
cmake -S gui -B /tmp/scenes-build -G Ninja -DCENTURION_BUILD_TESTS=ON && ninja -C /tmp/scenes-build centurion-hometab-test
```

```bash
docs/qa/scenes-2026-12-22/run.sh /tmp/scenes-build docs/qa/scenes-2026-12-22/proposed-gui.diff
```

İkinci komutta diff verilmezse mevcut kod denenir. Program geçti/kaldı kararı vermez, çıktı `output*.txt` ile karşılaştırılır.

## 5. Hata bulunmayan yerler

Kural öncelik sırası, AC/pil geçiş beklemesi, oturum açma koruması, sahne silme uyarıları, kısayol akışı, D-Bus çağrıları,
importtaki komut ve ekran yakalama onayları, işlem geçmişi yazımı.

## 6. Gerçek donanımda gerekenler

Güç profili ve firmware yazımı, NVIDIA eğrisinin 20 saniye sonra uygulanması, AMD denemesi, KDE'de mod/HDR/ölçek, uyku ve
uyanma, Steam/GameMode ile oyun başlatma ve dönüş, şarj aletini takıp çıkarma, klavye ışığı. SC-17 için CPU limitlerini WMI ile
yazan ve NVIDIA kartı kapalı bir makine gerekir.

## 7. Önerilen sıra

1. **SC-02, SC-03, SC-04, SC-07, SC-08, SC-19:** küçük, yaması denenmiş.
2. **SC-01, SC-11, SC-18:** birlikte; önce SC-01'deki karar. GUI ve Rust aynı katman kuralını kullanmalı.
3. **SC-05, SC-06, SC-09, SC-10, SC-12, SC-13, SC-14:** SC-05 ve SC-06'nın kalan kısmı da yazılmalı.
4. **SC-15, SC-16, SC-17**, ardından düşük önemdekiler.

Devralan için: Türkçe yanıt, İngilizce kod ve commit. Dal ilerlediyse satırları yeniden doğrula. Her düzeltmeye bir test ekle.
CHANGELOG kaydı 0.9.0 altına, yeni metinlerin çevirisi `centurion_tr.ts` içine girer. Bu not kod veya push onayı değildir.
