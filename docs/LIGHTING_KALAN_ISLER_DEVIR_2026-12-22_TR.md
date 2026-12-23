# Lighting sayfası: kalan işler ve devir notu

22 Aralık 2026 · arabcian/centurion · dal `claude/practical-clarke-7c720q` · satır numaraları `7c09dea` içindir

| Belge | İçerik |
|---|---|
| `docs/LIGHTING_DENETIM_DEVIR_2026-12-22_TR.md` | Hatalar, LT-01 … LT-19 |
| `docs/LIGHTING_EFEKT_ONERI_DEVIR_2026-12-22_TR.md` | Efekt önerileri: her maddenin değerleri ve kabul ölçütü |
| Bu not | Bugünkü durum, kalan işler ve öneri notunda olmayan ya da ona göre değişen bilgiler |

Öneri notundaki madde ayrıntıları burada tekrarlanmaz. İki not çelişirse **bu not geçerlidir**.

## 0. Güncelleme: maddeler yapıldı (dal `claude/wonderful-babbage-eu32ke`)

Kullanıcı gerçek lamba yerleşimini gönderdi ve kalan maddelerin tamamlanmasını istedi. Aşağıdaki 1-7. bölümler **işten önceki** durumu anlatır.

| Madde | Sonuç |
|---|---|
| T-02, T-03, T-06, T-07, T-08 | Yapıldı |
| E-01 … E-19 | Yapıldı; her efekt kendi commit'inde, tek başına geri alınabilir |
| N-01 Rain glass, K-5 | Yapıldı; galeride 10 ses ve 10 ekran kutusu var |
| R-01, R-02 | Yapıldı. Pil göstergesi nefes almaz: dolu pil uyarı değildir |
| *Rotate colors* | Ses (açık) ve ekran (kapalı) için ayrı. Eskiden kaydedilmiş seçim ikisinde de korunur |
| R-03 | Yapıldı (kullanıcı onayladı). Arka ve ön şerit ayrı ayrı bir göstergeye verilebilir; varsayılan ve kayıtlı ayarlar değişmedi |
| K-1, K-2, K-4 | Yapıldı. Klavye çiziminde kaydırma artık Ctrl+ok tuşları |
| Bölüm 3 (`main`) | `main` bu dala alındı; kullanıcının onayıyla `main` ve `experimental`'a birleştirildi |

**Açık kalanlar**

| Madde | Durum |
|---|---|
| T-04 "renk farkı en az iki kat" | **Tutmadı.** Gerçek yerleşimde Cross echo–Vinyl 48,0 → 55,2; Cross echo–Pendulum 53,5 → 50,3; Vinyl–Pendulum 34,0 → 37,2. Efektler artık şekil ve hareketle ayrışıyor, ortalama renkle değil |
| K-3 | 23 Aralık 2026: yakalama ayrı iş parçacığına alındı. Xvfb'de 1920x1080: pencerenin bekletildiği süre %27'den %1'e indi (`reactivelighting-x11` testi). Gerçek X11 oturumunda denenmedi |
| L-3 | `CENTURION_SCREEN_CAPTURE` yolu Qt 6.8.3 ile ilk kez derlendi, uyarı yok; iki aydınlatma testi bu derlemede de geçti. Qt'nin kendi Wayland yakalaması (`CENTURION_SCREEN_BACKEND=qt`) çalıştırılmadı |
| D-1 … D-6 | Klavyede hiçbir şey denenmedi |

**Gerçek yerleşim (319 lamba):** 102 tuş (y %24-64), arka şerit 142 (y = 1 mm), ön şerit 56 (y = 272 mm), ayrıca tuşsuz 19 lamba ortada (y = 144 mm).
Bölüm 4.3'teki "217 şerit lambası" varsayımı yanlıştı. 19 lambanın ne olduğu bilinmiyor (kapak logosu olabilir); çizimde arka şeridin üstünde gösterilir.
Yerleşim testlerde `gui/tests/lamplayout319.h` içinde.

**Ölçümler:** vuruş bulma 90-174 BPM'de en az %95. Kare süresi ortalama 0,3-1,9 ms (hedef 2 ms altı).
Yeni çıktı `output-final.txt`, yeni görüntü `effects-sheet-final.png` (`docs/qa/lighting-2026-12-22/`).

## 1. Durum (işten önce)

- 19 hata maddesinin hepsi düzeltildi. Kalan küçük parçalar bölüm 5'te.
- 162 CTest'in hepsi geçti (`7c09dea`, 22 Aralık). Testler sahte helper ile çalışır; **gerçek klavyede hiçbir şey denenmedi.**
- Efekt önerilerinden üçü hata düzeltmeleriyle zaten yapıldı: **T-01** (LT-08), **T-05** (LT-16) ve öneri notunun 5. bölümündeki ipuçları (LT-19).
- Geri kalan efekt önerilerine başlanmadı ve **kullanıcı onayı yok**. Kullanıcıya ilk aşama (T-02, T-03, T-04) soruldu; cevap olarak bu not istendi.
- Dal gönderildi, `main` ile birleşmedi, PR yok.

| Sıra | Kalan iş | Kim | Engel |
|---|---|---|---|
| 1 | Klavyede deneme (bölüm 2) | Kullanıcı | Klavye |
| 2 | `main` ile birleştirme (bölüm 3) | Geliştirici | Kullanıcı isteği |
| 3 | Efekt aşama 1: T-02, T-03, T-04 (bölüm 4) | Geliştirici | Onay; T-03 için gerçek yerleşim |
| 4 | Efekt aşama 2: E-05, E-06, E-07, E-08, E-13, E-15 | Geliştirici | Onay; aşama 1 |
| 5 | Efekt aşama 3 ve 4 | Geliştirici | Onay; aşama 2 beğenilmeli |
| 6 | Küçük işler (bölüm 5) | Geliştirici | Onay |

## 2. Klavyede yapılacak denemeler

| No | Deneme | Beklenen | Olmazsa bak |
|---|---|---|---|
| D-1 | Audio reactive, Stained glass ve Resource Reactive açıkken ayrı ayrı uyut ve uyandır | Efekt 10 sn içinde döner. Durum satırı önce "Restarting the live effect after sleep…" der | `reactivelighting.cpp:1178` `prepareForSleep`, `:1166` `recover` |
| D-2 | Audio reactive çalarken varsayılan ses çıkışını değiştir (hoparlör → kulaklık) | Efekt yeni çıkışı izler | `reactivelighting.cpp:853`, `@DEFAULT_MONITOR@`. Akışın taşınıp taşınmadığı ses sunucusuna bağlı; bilinmiyor |
| D-3 | Profil önizlemesindeki dalga yönünü klavyeyle karşılaştır | Dört yön de aynı | `gui/src/lightingpreview.h` (LT-05) |
| D-4 | Canlı önizlemedeki şeritleri klavyeyle karşılaştır | Yer ve renk sırası aynı | `lampcanvas.cpp`, `strips()` (LT-09) |
| D-5 | Kapak logosunu hızlıca aç, kapat, aç | Son seçim kalır | LT-03 |
| D-6 | Wayland'da ekran efekti çalışırken masaüstünden paylaşımı durdur | Efekt kapanır, **yeniden başlamaz**. Bilerek böyle: kullanıcının durdurması ile kendiliğinden bitme ayırt edilemiyor | `reactivelighting.cpp:1042` |

**Gerçek lamba yerleşimi gerekli.** Denemelerdeki 319 lambalık yerleşimin sayıları gerçek, konumları varsayımdır.
Canlı efekt bir kez çalışınca uygulama gerçek yerleşimi kaydeder. Kullanıcıdan T-03'ten önce şu çıktı istenmeli (yalnızca lamba konumları ve tuş kodları içerir):

```bash
grep '^lamp_layout' ~/.config/centurion/gui.ini
```

## 3. `main` ile birleştirme

`origin/main` = `bbef356` ile deneme birleştirmesi yapıldı (dal değiştirilmedi):

- **Tek çakışma `CHANGELOG.md`:** iki dal aynı yere bölüm eklemiş ("Lighting page" ve "Scenes page"). İkisi de kalmalı.
- `gui/CMakeLists.txt` ve `gui/i18n/centurion_tr.ts` kendiliğinden birleşiyor. Birleşmiş hâl derlenmedi ve test edilmedi; bütün CTest yeniden çalıştırılmalı.
- `docs/SCENES_KALAN_ISLER_DEVIR_2026-12-22_TR.md` K-01, canlı efektli sahneleri ilgilendirir; ayrı iştir.

## 4. Efekt önerileri: güncel bilgiler

### 4.1 Ölçülen süre (öneri notu bölüm 7'deki "ölçülmedi" kapandı)

319 lamba, bulut makinesi, `-O2`: 19 efektin her biri kare başına ortalama **0,1-0,5 ms**, en kötü tek kare 2,9 ms.
Hedef ortalama 2 ms altı, yani yeni katmanlar için yer var. Ekran yakalama süresi buna dahil değil. Tekrar ölçmek için `cost.cpp` (bölüm 6).

### 4.2 T-02 Vuruş takibi: yarısı hazır

**Var olan** (`lightingframes.cpp:222`, `updateRhythm`): bas artışına bakan, son güçlü artışla karşılaştıran vuruş bulucu. 90-174 BPM ölçümü (`beat.cpp`):

| Parça | Bulunan vuruş | Fazladan |
|---|---|---|
| Hafif sabit bas | %100, her tempoda | 128 BPM'de 2/256, 140'ta 6/276 |
| Yürüyen bas ve hi-hat | %100, her tempoda | Aynı |
| **Çok yüksek, dalgalanan 55 Hz bas** | 120: **%50**, 128: %91, 140: %80, 160: %87; diğerleri %99-100 | 128'de 2, 140'ta 6 |

Son satırda tempo da yanlış çıkıyor: 120 BPM'de tahmin edilen aralık iki katı (yarım tempo).
Neden: 50 Hz davul ile 55 Hz bas birbirini söndürüyor, bas artışı oluşmuyor. Eşiği düşürmek tek başına çözmez.

**Kalan:**
1. Sonraki vuruşun tahmini ve güven değeri. `state.period` yalnızca bulunan iki vuruşun arasından gelir; tahmin yok, art arda kaçan vuruşlar sayılmıyor.
2. Kaçan vuruşu tahminle doldurma: güven yüksekken beklenen anda vuruş yoksa efekt yine ilerlesin, üç kaçanda güven 0 olsun. Son satırdaki durumun gerçekçi çözümü bu.
3. Yarım/çift tempo denetimi. Yarım tempoya kilitlenirse 2. madde yanlış tempoyu sürdürür; önce bu yazılmalı.

Pendulum (E-08) ve Vinyl groove (E-07) tahmine dayanır. Var olan `beatTests` (`gui/tests/lightingframes_test.cpp:114`) gevşetilmemeli; yeni testlere yüksek 55 Hz bas parçası eklenmeli.

### 4.3 T-03 Şerit rolleri

- `rearStripLamps()` hazır (`lightingframes.cpp:1083`), ön şerit karşılığı yok. *Rear strip only* seçeneği de bunu kullanır; davranışı değişmemeli.
- Roller `streamLayout()` içinde bir kez hesaplanıp `LampLayout`'a konmalı; her karede yeniden hesaplanmamalı.
- Helper tuş kodu bildirmiyorsa (`keys` boş ya da hepsi 0) rol yok; efektler bugünkü gibi çizilmeli.
- Bu adım tek başına görünümü değiştirmez. Yazmadan önce bölüm 2'deki gerçek yerleşimle "ön = bütün tuşların altında" kuralını doğrula.

### 4.4 T-04 Ortak katman: önerilen değerler hedefe yetmiyor

Öneri notunun kabulü "üç efektin ortalama renk farkı en az iki katına çıkar" diyor. Değerler geçici bir kopyada denendi:

| Karşılaştırma | Bugün | `ribbon` yalnız Cross echo'da, `bed` 0,25 | `ribbon` aynı, `bed` 0 (en uç) |
|---|---|---|---|
| Cross echo – Vinyl groove | 48,7 | 61,0 (×1,25) | 65,8 (×1,35) |
| Cross echo – Pendulum | 53,4 | 61,8 (×1,16) | 67,3 (×1,26) |
| Vinyl groove – Pendulum | 35,8 | 41,3 (×1,15) | 46,1 (×1,29) |

"Vuruştan sonra 0,4 sn bastır" parçası denenmedi; en uç değer bile yetmediği için sonucu değiştirmesi beklenmez.
Asıl ayrışmayı efektlerin kendi şekilleri (E-06, E-07, E-08) sağlamalı. **Öneri:** T-04'ü aşama 1'den çıkar, bu üç efektle birlikte yap ve "iki kat" ölçütünü aşama 2 sonunda ara.
Böylece kullanıcı ara dönemde yalnızca sönükleşmiş efektler görmez, aşama 1 de görünümü hiç değiştirmez.

**Tuzak:** `bed` (`lightingframes.cpp:454`) Chord garden ve Rhythm weave tarafından da kullanılıyor. Herkes için düşürünce var olan
"quiet sustained harmony remains visible across the keyboard" testi düşüyor (denendi). Düşürme yalnızca üç efekte uygulanmalı; test değiştirilmemeli.

### 4.5 Koda bağlı tuzaklar

- **Durağan ekranda animasyon:** `renderScreen()` (`reactivelighting.cpp:1091`) görüntü değişmezse yalnızca `animated` satırındaki efektleri çizer. *Rotate colors* açıkken hepsi çizildiği için eksik fark edilmez. E-14 (güneş huzmesi), E-17 (mürekkep izi), E-18 (yumuşayan kenar), T-08 ve N-01 bu satırı ilgilendirir. Kabul denemesini *Rotate colors* **kapalıyken** yap.
- **T-06 geçiş:** `start()` efekt değişince `levels_` ve `motion_` durumunu siler (`:817`). Eski kare `previousFrame_` içinde, ama parlaklık ölçeklenmişse ölçekli hâliyle. Karışımı ölçeklemeden önce yap, yoksa parlaklık iki kez uygulanır.
- **T-07 parlama sınırı:** karıştırma ile aynı yerde, ölçeklemeden önce olmalı. *Rear strip only* kaplaması ondan sonra gelmeli.
- **E-15 renk döndürme:** `paletteTurns()` bütün efektlere aynı verilir; Panoramic compass için boş geçirilmeli. *Rotate colors* tek bir ayar (`lighting/rotate_colors`, varsayılan açık). Ekran için kapalı, ses için açık istenirse ikinci ayar gerekir. Kullanıcının kayıtlı seçimi korunmalı.
- **R-01:** tek sabit `resourcereactive.cpp:443` içinde. Yükseliş ve düşüş için iki süre yeterli.
- **R-03:** LT-09'da kullanıcı "şeritler yalnızca önizlemede, seçilemez" kararını verdi. R-03 bunu değiştirir; ayrıca sorulmalı.
- **Zaman:** `AudioLevels` içindeki süreler tick cinsinden (1 tick = 0,05 sn), öneri notundaki değerler saniye.
- **İpuçları:** efekt değişirse `reactivelighting.cpp` içindeki `description()` metni ve Türkçesi de güncellenmeli.

**N-01 eklenirse değişecek yerler:** `LiveMode` (`lightingframes.h`), `reactivelighting.cpp` içinde `usesScreen` listesi (`:59`), `description()` (`:81`), kayıt adı (`:108`), `modes()` (`:362`), `animated` satırı (`:1091`), `sheet.cpp`, `cost.cpp`, çeviri ve 4 bölge testi. Kayıt adları kalıcı ayardır; var olanları değiştirme.

### 4.6 Bilerek düşebilecek testler

`gui/tests/lightingframes_test.cpp` okunarak çıkarıldı, denenmedi. Düşerse nedenini commit'e yaz; testi sessizce değiştirme.

| Madde | Bugünkü test | Neden |
|---|---|---|
| E-16 | "curtain opens on initial palette", "curtain finishes on new palette" | Tam renk eşitliği arıyor; kumaş sallanınca renk oynar |
| E-17 | "uniform screen has no ink edges" | Zemin 35'in altında olmalı; 0,18 zemin aşabilir |
| E-13 | "embers establish a dim coal bed", "stationary screen settles to its original coal bed" | Nefes alan közler aynı kareye dönmez |
| E-15 | "directional bands settle when the image stops panning" | Bantlar 1,2 sn süzülünce bekleme süresi yetmeyebilir |
| E-01 | Tepe işareti testleri (satır 367-373) | İşaret yerçekimiyle düşecek ve rengi örtecek |
| E-04 | "loom carries a note to far edge", "loom clears after silence" | Geçmiş 0,8 sn'den 1,6 sn'ye çıkacak |

### 4.7 Önerilen sıra ve açık kararlar

1. T-03 (gerçek yerleşim gelince) ve T-02. Görünüm değişmez.
2. E-08 Pendulum ve E-07 Vinyl groove, T-04'ün ilgili parçasıyla. **Burada dur; kullanıcı klavyede baksın.**
3. E-06, E-15, E-13, E-05.
4. Beğenilirse öncelik 2: T-06, T-07, T-08, E-01, E-02, E-04, E-09, E-12, E-14, E-16, E-17, R-01, R-02, N-01.
5. İstenirse öncelik 3: E-03, E-10, E-11, E-18, E-19, R-03.

| Karar (kullanıcının) | Öneri |
|---|---|
| T-04 aşama 1'de mi, efektlerle birlikte mi? | Efektlerle birlikte (4.4) |
| Yeni efekt eskisinin yerine mi geçsin? | Evet; her efekt ayrı commit, tek başına geri alınabilir |
| *Rotate colors* varsayılanı | Ekran efektlerinde kapalı, ses efektlerinde açık |
| Rain glass (N-01) eklensin mi? | Evet, aşama 2'den sonra |

## 5. Küçük işler

| No | İş | Yer | Not |
|---|---|---|---|
| K-1 | **Türkçede iki farklı düğme aynı görünüyor:** Undo "Geri Al", Revert "Geri al" | `lightingtab.cpp:715, 724`; `centurion_tr.ts` | Ekran görüntüsünde görüldü. Revert, uygulanmamış değişiklikleri bırakır; öneri: "Değişiklikleri bırak". Yalnız `LightingTab` bağlamı değişir |
| K-2 | Klavyeyle tuş seçimi yok | `lightingtab.cpp`, `lampcanvas.cpp` | LT-19'dan bilerek ayrıldı. Ok tuşları ve boşluk |
| K-3 | X11'de tam ekran görüntüsü her karede GUI iş parçacığında alınıyor | `reactivelighting.cpp` | Yapıldı, bölüm 0 |
| K-4 | Kullanılmayan `phys_` ve `legends_` | `lightingtab.h:162-163` (`LightingTab`) | Aynı adlı üyeler `KeyboardView` içinde (`:72-73`) **kullanılıyor**, onları silme |
| K-5 | Ekran efektleri 9 kutu (5+4), son satır boşluklu | Efekt galerisi | N-01 ile kapanır |

## 6. Çalıştırma

Bütün ölçümler ve hata gösterimleri (sahte helper; klavyeye dokunmaz, yetki istemez):

```bash
docs/qa/lighting-2026-12-22/run.sh /tmp/lighting-qa
```

| Dosya (`docs/qa/lighting-2026-12-22/`) | İçerik |
|---|---|
| `output.txt`, `output-after.txt` | Düzeltmelerden önceki ve sonraki çıktı. `beat` ve `cost` bölümleri sonradan eklendi, bu dosyalarda yok |
| `effects-sheet.png`, `effects-sheet-after.png` | 19 efektin önceki ve sonraki görüntüsü. Yeni efektler `effects-sheet-after.png` ile karşılaştırılmalı |
| `beat.cpp` | Vuruş bulma ve tempo hatası (yaklaşık 20 sn sürer) |
| `cost.cpp` | Kare süresi ve üç ritim efektinin renk farkı |

Bütün testler:

```bash
cmake -S gui -B /tmp/centurion-build -G Ninja -DCENTURION_BUILD_TESTS=ON
```

```bash
ninja -C /tmp/centurion-build
```

```bash
QT_QPA_PLATFORM=offscreen ctest --test-dir /tmp/centurion-build -j4
```

Bulut ortamında Qt 6.4.2 vardı; `CENTURION_SCREEN_CAPTURE` (Qt 6.8 gerekir) yolu burada **derlenmedi**.

## 7. Devralacak modele talimat

- Türkçe yanıt ver; kod, yorum ve commit İngilizce olsun.
- Her efekt maddesi için ayrı **Yaz / Atla** onayı al. Bu not kod onayı değildir.
- Kullanıcı istemeden PR açma, `main`'e birleştirme.
- Önce `git log 7c09dea..` ile değişiklik olup olmadığına bak; satır numaraları kaymış olabilir.
- Yalnızca ilgili satırları değiştir. Helper'ın sınır ve yetki kontrollerini gevşetme.
- Canlı kareleri klavyenin kalıcı profil belleğine asla yazma.
- Rastgeleliği lamba ve zaman numarasından üret; her efekt 4 bölgede de anlamlı kalsın.
- Her görünen metne Türkçe çeviri ekle. Her efekt ayrı commit olsun.
- Kabul ölçütlerini `gui/tests/lightingframes_test.cpp` içine test olarak yaz. Değişiklikten önce ve sonra `run.sh` çalıştır, iki `sheet.png` dosyasını kullanıcıya yan yana göster.
