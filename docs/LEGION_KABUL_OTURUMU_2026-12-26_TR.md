# Gerçek Legion kabul oturumu (26 Aralık 2026)

Taban: `experimental` `7b2f1d2`. Kaynaklar: `NVCURVE_AUDIT_TEST_SONUC_2026-12-26_TR.md` (P0: NV-01, 06, 13, 39) ve
`KALAN_ISLER_DEVIR_TABLOSU_2026-12-24_TR.md`. Beklenen sonuçlar koddan ve o belgelerden yazıldı.
**Bu listedeki hiçbir madde henüz donanımda doğrulanmadı.** Sonuç sütunlarını oturumu yapan kişi doldurur.

| Bölüm | Konu | Süre (tahmin) | Gereken donanım |
|---|---|---|---|
| 1 | Hazırlık | 15 dk | Legion, NVIDIA |
| 2 | **GPU denemesinin geri alınması (P0)** | 45 dk | Legion, NVIDIA |
| 3 | Ryzen eğrisi | 20 dk | Ryzen HX (9955HX / 9955HX3D) |
| 4 | Sahneler (K-06) | 40 dk | Legion, NVIDIA; bazı adımlar KDE, pil |
| 5 | Klavye ışığı | 20 dk | RGB klavyeli Legion |
| 6 | Boşta davranış ve performans | 30 dk | Legion; KDE Wayland |
| 7 | İsteğe bağlı: ZenSMU, bellek, Testing | 1–2 saat | Ryzen HX, NVIDIA, NVMe |

Zaman azsa yalnız bölüm 1 ve 2 yeterlidir. Depodaki ölçümler Legion Pro 7 16AFR10H, 9955HX3D ve RTX 5080 Laptop'tan geliyor;
makinenin gerçekte ne olduğunu 1.5 yazar. Intel maddeleri 255HX ister, bu makinede yapılamaz.

## Önce okuyun: stoka güvenli dönüş

GPU eğrisi, GPU kilitleri ve CPU ofsetleri kalıcı değildir; yeniden başlatınca silinir. 1.3'te açılış profili kapatıldığı için
makine stok GPU ayarıyla açılır. Bu oturum BIOS'a hiçbir şey yazmaz. Sırayla deneyin:

1. NVIDIA sayfası → **Reset All** (Tümünü sıfırla). CPU için Ryzen Curve → **Reset Curve Optimizer**.
2. Pencere açılmıyorsa terminalde:

```bash
sudo nvcurve reset-all
```

3. Hepsi birden (CPU, GPU, Optimize ayarları, fan, güç profili "balanced"):

```bash
centurion-safe-mode
```

4. Ekran donduysa Ctrl+Alt+F3 ile konsola geçin, giriş yapın, 2. komutu çalıştırın.
5. Komut 30 saniyede dönmüyorsa ya da çekirdek günlüğünde `Xid` varsa aynı ayarı **yeniden denemeyin**; bilgisayarı yeniden başlatın.

**Durma kuralı:** 2.1, 2.2 ya da 2.4 kalırsa GPU bölümünü bitirin, `Reset All` yapın ve sonucu gönderin. Başka GPU denemesi yapmayın.

## 1. Hazırlık

| No | Adım | Beklenen | Sonuç |
|---|---|---|---|
| 1.1 | Açık işleri kaydedin, şarj aletini takın. Güncel `experimental` kurulu olsun (en az `7b2f1d2`) | | |
| 1.2 | Kullandığınız GPU ve CPU eğrilerini profil olarak kaydedin. Sağlık → Yedekler'den Centurion ayarlarını yedekleyin | Profiller listede | |
| 1.3 | Açılış GPU profilini kapatın (aşağıdaki komut). Sahneler → **Pause scenes** (Sahneleri duraklat). LACT, nvidia-settings gibi araçları kapatın | | |
| 1.4 | Yeniden başlatın. NVIDIA sayfasını **açmadan** önce 1.6'yı yapın | | |
| 1.5 | `python3 tools/legion_session.py start` | Model, BIOS, işlemci, GPU, sürücü ve init sistemi yazılır | |
| 1.6 | **Güvenlik, hibrit kip:** dGPU uykudayken Sağlık → Test sayfasında, canlı GPU ölçümü kapalı bir gözlem başlatın; aynı anda `python3 tools/legion_session.py idle 120` | `OK: stayed suspended`. Uyanırsa not edin, Testing maddelerini (7.3) atlayın | |

systemd:

```bash
sudo systemctl disable nvcurve-autoload
```

OpenRC:

```bash
sudo rc-update del nvcurve-autoload default
```

Kayıt betiği `tools/legion_session.py` hiçbir GPU, CPU ya da BIOS ayarı yazmaz; ayarları siz Centurion'dan değiştirirsiniz. `--kill`
seçeneği yalnızca adı yazılı Centurion sürecini öldürür. Komutları depo klasöründen çalıştırın. Sonuçlar `~/centurion-legion`
klasörüne yazılır; seri numarası ve GPU UUID'si içermez. `snap` sudo parolası sorar ve NVIDIA kartını uyandırır.

## 2. GPU denemesinin geri alınması (P0)

Donanım: NVIDIA'lı Legion. Bütün değerler stoktan **düşük** saat ister, yani hız aşırtma yoktur. Core cap yanındaki telafi (+) 0 olsun.

**A ayarı** (dolu başlangıç): Core −15, Memory −100, Core cap 1800.
**B ayarı** (denenen): Core −30, Memory −200, Core cap 1500.
Sürücü negatif Memory değerini reddederse ikisinde de 0 kullanın ve not edin.

"Deneme", NVIDIA sayfasında **Trial apply** (Deneme olarak uygula) işaretliyken **Apply Offsets**'e (Ofsetleri uygula) basmaktır.
Her denemeden önce ayrı terminalde `trial` komutunu başlatın; "Waiting" yazınca uygulayın.

### 2.0 Stok kaydı

**Reset All**, sonra:

```bash
python3 tools/legion_session.py snap stok
```

Bu adım zorunludur: açılıştan beri çekirdek sınırı yazılmadıysa ilk deneme bilerek "Prior core lock unknown" ile reddedilir.

### 2.1 Süre dolunca stoka dönüş (NV-06)

Core −30 denemesi başlatın, hiçbir şeye basmayın.

```bash
python3 tools/legion_session.py trial
```

```bash
python3 tools/legion_session.py snap s21 && python3 tools/legion_session.py compare stok s21
```

Beklenen: `pending`, `active`, yaklaşık 30 saniye sonra `OK: restored`; karşılaştırma `SAME`.

### 2.2 Süre dolunca önceki ayara dönüş (NV-06)

Trial apply **kapalıyken** A'yı uygulayın ve `snap a` alın. Trial apply'ı açın, B'yi deneyin, bekleyin; `snap s22` alın, `compare a s22`.

Beklenen: `OK: restored` ve `SAME`. Stoka değil A'ya dönmeli: ofset, VRAM ofseti ve çekirdek sınırı dahil.

### 2.3 Koru ve Şimdi geri al

| No | Adım | Beklenen |
|---|---|---|
| 2.3a | A etkinken B'yi deneyin, 10 saniye içinde **Revert now** (Şimdi geri al) | `restored`; `compare a …` `SAME` |
| 2.3b | B'yi deneyin, **Keep** (Koru). 40 saniye bekleyin, `snap b` alın | `kept`; B kalır, kendiliğinden geri dönmez |
| 2.3c | Trial apply kapalıyken A'yı yeniden uygulayın | Sonraki adımlar A'dan başlar |

### 2.4 Pencere çökerse (NV-01)

A etkinken komutu başlatın, B'yi deneyin. Betik, deneme etkin olduğu anda Centurion'u `SIGKILL` ile kapatır.

```bash
python3 tools/legion_session.py trial --kill gui
```

Beklenen: Centurion kapanır, 30 saniye dolunca `OK: restored`; `snap s24`, `compare a s24` → `SAME`. Sonra Centurion'u yeniden açın.

### 2.5 Uyku (NV-01)

A etkinken `trial` komutunu başlatın, B'yi deneyin, 10 saniye içinde bilgisayarı uyutun, en az 60 saniye sonra uyandırın.

Beklenen: uyanınca birkaç saniyede `OK: restored … (counted from the resume)`; `compare a …` → `SAME`.

### 2.6 Oturum kapanırsa (NV-01)

A etkinken B'yi deneyin (betiği başlatmayın; oturumla kapanır). 10 saniye içinde masaüstü oturumunu kapatın, giriş ekranında 60 saniye bekleyin, giriş yapın.

```bash
python3 tools/legion_session.py last
```

Beklenen: `OK: restored`, süre sonuna yakın. Sonra `snap s26`, `compare a s26` → `SAME`.

**Bilinen risk:** geri alma süreci ayrı bir hizmet değildir. systemd oturumla birlikte onu da kapatabilir. O zaman `FAILED` yazar
ve B, sonraki GPU yazımına ya da yeniden başlatmaya kadar kalır. Hemen `sudo nvcurve reset-all` çalıştırın. 2.1'deki
`rollback worker … cgroup` satırını da kaydedin; düzeltmenin yolunu o belirler.

### 2.7 Yazım yarıda kesilirse (NV-13)

Bölümün en riskli adımıdır; **önce 2.8'i yapın, açık iş bırakmayın.** Betik, root yardımcısını yazarken öldürür. Sürücü yanıt
vermezse yeniden başlatın. A etkinken üç kez yapın: `--after 0`, `--after 150`, `--after 400` (ms). Her seferinde B'yi deneyin.

```bash
sudo python3 tools/legion_session.py trial --kill helper --after 0
```

Beklenen: birkaç saniyede `OK: restored` ya da `OK: stock`. `restored` ise `compare a …`, `stock` ise `compare stok …` `SAME` olmalı.
"the apply was over before the kill" yazarsa o deneme sayılmaz, daha küçük süreyle yineleyin. Her turdan önce A'yı yeniden uygulayın.

### 2.8 Deneme sırasında başka yazım (NV-39)

| No | Adım | Beklenen |
|---|---|---|
| 2.8a | A etkin, B denemesi sürerken başka terminalde `sudo nvcurve profile apply PROFİL_ADI` (kendi kayıtlı profiliniz) | "GPU trial pending" ile reddedilir. Deneme yine A'ya döner |
| 2.8b | B denemesi sürerken **Reset All**. 40 saniye bekleyin, `snap s28`, `compare stok s28` | `superseded` ve `SAME`: eski zamanlayıcı A'yı geri yazmaz |
| 2.8c | 2.8b'den hemen sonra A'yı uygulayıp yeni bir B denemesi başlatın | Yeni deneme kendi süresini kullanır ve A'ya döner |

### 2.9 Bitiş

**Reset All**, `snap son`, `compare stok son` → `SAME`.

| Madde | Adımlar | Geçti / Kaldı / Yapılmadı | Not |
|---|---|---|---|
| NV-06 | 2.1, 2.2, 2.3 | | |
| NV-01 | 2.4, 2.5, 2.6 | | |
| NV-13 | 2.7 (üç süre) | | |
| NV-39 | 2.8 | | |

Bu bölümün kapsamadıkları: VRAM kilidi ve güç limiti (W) içeren profil, sürücünün çekirdekte takılı kaldığı durum, Centurion
kilidini tanımayan başka bir aracın deneme sırasında yazması. Hepsi geçse de bunlar açık kalır.

## 3. Ryzen eğrisi

Donanım: Ryzen HX. Küçük negatif ofsetler kullanılır, ama her undervolt çekirdeğe göre kararsız olabilir; açık iş bırakmayın.

| No | Adım | Beklenen | Sonuç |
|---|---|---|---|
| 3.1 | Tüm çekirdekler −5 uygulayın. Alana −3 yazıp profili kaydedin, profili uygulayın, **Refresh live CO** (RC-01) | −3 okunur | |
| 3.2 | **Trial apply** ile −5 uygulayın, bekleyin | 30 sn sonra −3 geri gelir ve alanlar −3 gösterir (RC-02) | |
| 3.3 | 3.2'yi yineleyin; deneme sürerken `pkill -KILL -x centurion`. 40 sn sonra açın, **Refresh live CO** | −3 | |
| 3.4 | Curve Shaper / PBO: tek hücrede küçük bir değişiklik, **Test selected for 30 s**, bekleyin | Önceki değer geri okunur | |
| 3.5 | Ryzen sayfasını hiç açmadan tepsiden profil uygulayın, sonra sayfayı açın (P-5) | Kartlar doğru değeri gösterir | |
| 3.6 | **Reset Curve Optimizer**, canlı değerleri okuyun | Hepsi 0 | |

RC-28 (kapalı çekirdek) 16 çekirdekli işlemcide görülmez, atlayın.

## 4. Sahneler (K-06)

Önce **Sahneleri sürdür**. Her adımdan sonra Execution Log'a bakın; kalan adımda günlüğün ekran görüntüsünü alın.

| No | Donanım | Adım | Beklenen | Sonuç |
|---|---|---|---|---|
| 4.1 | NVIDIA | Üst sahnesi olan sahneyi oyun sahnesi yapın, oyunu açıp kapatın | Üst sahnenin ayarları gelir, çıkışta önceki sahne döner | |
| 4.2 | Legion | Sıcaklık kontrollü sahnedeyken 4.1'i yineleyin; sonra Centurion'u yeniden başlatın | Kontrol iki durumda da sürer (komutlu sahnede de, K-01) | |
| 4.3 | NVIDIA | GPU eğrisi (Core −15) ve hatalı *After success* komutu olan sahne | Eğri yaklaşık 20 sn sonra gelir, güç profili geri dönmez, sonuç "kısmi" | |
| 4.4 | Legion | Etkin kural Performance vermişken uyutup uyandırın | Performance kalır | |
| 4.5 | WMI limitli Legion | NVIDIA kapalı (yalnız iGPU), CPU ve GPU limitli sahne | CPU limiti uygulanır, GPU değerleri atlandı yazar | |
| 4.6 | WMI limitli Legion | Aynı sahneyi otomatik, elle, yine otomatik uygulayın | İlki onay ister, elle uygulamadan sonra otomatik çalışır | |
| 4.7 | KDE | Üstte ekran modu, altta yenileme hızı olan sahne | Alt sahnenin hızı geçerli | |
| 4.8 | Ryzen | Tek çekirdeği −36 olan CO profilli sahneyi elle uygulayın, soruda **vazgeçin**. Soru gelmezse −36 yazılır ve makine kilitlenebilir: açık iş bırakmayın | Soru bir kez ve hiçbir şey yazılmadan gelir | |
| 4.9 | Pil | Şarj aletini çıkarıp takın | Pil ve AC sahneleri uygulanır | |
| 4.10 | RGB klavye | Ekran efektli sahne uygulayın, Wayland izin penceresini reddedin | Sonuç "kısmi", diğer adımlar sürer; günlükte aynı işlemde görünür (SC-39, SC-40) | |
| 4.11 | NVIDIA, hibrit | dGPU uykudayken GPU eğrili sahne uygulayın; `idle 60` | Kart uyandırılmaz. Ne zaman kendiliğinden uyanırsa eğri en geç 5 sn sonra uygulanır; o ana dek sahne "kısmi" olmaz (NV-45) | |
| 4.12 | İkinci ekran | Sahne düzenleyicisi açıkken ekran takıp çıkarın | Hız listesi yenilenir, seçili değer korunur (SC-42) | |

## 5. Klavye ışığı

Donanım: RGB klavyeli Legion. Ses ve ekran efektleri 25–26 Aralık'ta baştan yazıldı, bu yüzden eski izlenimler geçerli değildir.

| No | Adım | Beklenen | Sonuç |
|---|---|---|---|
| D-1 | Audio reactive, Stained glass ve Resource Reactive açıkken ayrı ayrı uyutup uyandırın | Efekt 10 sn içinde döner | |
| D-2 | Müzik çalarken ses çıkışını değiştirin (hoparlör → kulaklık) | Efekt yeni çıkışı izler | |
| D-3 | Dört dalga yönünü önizlemeyle karşılaştırın | Yönler aynı | |
| D-4 | Canlı önizlemedeki ön ve arka şeridi klavyeyle karşılaştırın | Yer ve renk sırası aynı | |
| D-5 | Kapak logosunu hızlıca aç, kapat, aç | Son seçim kalır | |
| D-6 | Wayland'da ekran efekti sürerken masaüstünden paylaşımı durdurun | Efekt kapanır, kendiliğinden başlamaz (bilerek) | |
| D-7 | Beş ses ve beş ekran efektini birer dakika deneyin | Takılma ve donma yok; beğenmediklerinizin adını yazın | |

## 6. Boşta davranış ve performans

| No | Donanım | Adım | Beklenen | Sonuç |
|---|---|---|---|---|
| 6.1 | Hibrit | NVIDIA sayfasını açın, başka sayfaya geçin, 1 dk bekleyin, `idle 120` (NV-26) | Kart uyur ve uykuda kalır | |
| 6.2 | KDE Wayland | Ekran efekti ve genel kısayollar; Centurion'u terminalden açıp kapatın (P-3) | İkisi de çalışır; portal ya da `QProcess: Destroyed` uyarısı yok | |
| 6.3 | Hepsi | Pencere açık ve küçültülmüşken 60 sn CPU: `pidstat -p $(pgrep -x centurion) 60 1` (P-4) | Küçültülmüşken daha düşük; iki sayıyı yazın | |
| 6.4 | Hepsi | Centurion'u tepsiden kapatın, `tools/perf-measure.sh $(command -v centurion) ~/centurion-legion/perf` (P-6) | `summary.md` oluşur. NVIDIA'yı uyandırır, parola sorabilir | |
| 6.5 | Hepsi | HealthTab payı, Release derleme (P-1): aşağıdaki komut, sonra pencereyi kapatın | Günlük dosyası oluşur; P-2 kararı buna bağlı | |

```bash
CENTURION_PERF_HEALTH=1 CENTURION_PERF_LOG=$HOME/centurion-legion/health.log centurion --theme-restart
```

## 7. İsteğe bağlı

| No | Donanım | İş | Ayrıntı |
|---|---|---|---|
| 7.1 | Ryzen HX | Bellek zamanlamaları: BIOS ya da ZenTimings ile tRFC1/2, tSTAG, tPHYWRD, GDM, power-down | Salt okunur. `ZENSMU_KALAN_ISLER…` bölüm 2, satır 1–2 |
| 7.2 | Ryzen HX | `cpu_uncap`, CPU yükleri, güç sınırı, kısa test etiketi | Isı ve yük üretir; satır 3–12. Satır 10 (NPU) bu işlemcide yok |
| 7.3 | NVIDIA, NVMe | Testing T04, T06–T20 | `TESTING_KALAN_EKSIKLER…` bölüm 7. 1.6 geçmeden başlamayın |

## 8. 24 Aralık tablosundan bugüne

Koda ve commit'lere bakıldı; "koda girdi" donanımda doğrulandı demek değildir.

| İş | Bugünkü durum |
|---|---|
| Sahneler K-01–K-05, K-07, K-08, SC-35–SC-43 | Koda girdi, simülasyonda geçti. Yalnız donanım adımları kaldı (bölüm 4) |
| Ryzen RC-01–RC-28 | Koda girdi. Donanım kabulü kaldı (bölüm 3) |
| Aydınlatma E-01–E-19, L-1 renk farkı ölçütü | Efektler `5ea3580` ve `ea0fbdf` ile yeniden yazıldı; eski ölçüt artık bu efektleri anlatmıyor. D-7 yeterli |
| Küçültülmüş pencere (P-4) | `8908cef` ile sayfalar okumayı bırakıyor. Ölçüm kaldı (6.3) |
| Intel undervolt | Üçüncü tur simülasyonla geçti (`docs/archive.tar.xz` içinde `docs/qa/intel-uv-2026-12-26`). 255HX ister, bu oturumda yok |
| P-2 (HealthTab'ı geç kurmak) | Açık; 6.5'in sonucunu ve sizin kararınızı bekliyor |
| Autotune, kalibrasyon, paketleme | Bu oturumun dışında |

## 9. Bitirirken

1. **Reset All** ve **Reset Curve Optimizer**; istiyorsanız kendi profillerinizi yeniden uygulayın.
2. 1.3'te açılış profilini kapattıysanız, bölüm 2 geçtiyse açın: `sudo systemctl enable nvcurve-autoload` ya da
   `sudo rc-update add nvcurve-autoload default`. Sahneleri sürdürün.
3. `~/centurion-legion` klasörünü ve doldurduğunuz tabloları gönderin. Kalan her adım için saatini ve çekirdek günlüğünü ekleyin:

```bash
sudo dmesg -T | grep -E "NVRM|Xid|mce|Hardware Error" | tail -40
```
