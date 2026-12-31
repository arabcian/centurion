# Türkçe çeviri devir raporu — 31 Aralık 2026

Kapsam: `experimental` dalı, `2f0d6b0`. Bu rapor yalnızca saptama içerir; `gui/i18n/centurion_tr.ts` bu çalışmada değiştirilmedi.
Yenilikler sayfasının Türkçesi (`gui/data/whatsnew/whatsnew-tr.html`) bu rapordaki üslup kurallarına göre yeniden yazıldı ve örnek alınabilir.

## 1. Özet

| Konu | Durum |
|---|---|
| Katalogdaki metin | 18.369; boş veya "unfinished" işaretli kayıt yok |
| Kodda karşılığı bulunan | 16.322; kalan 2.047 kayıt `lupdate`'e göre eski (bkz. 5) |
| Katalogda hiç olmayan arayüz metni | En az 40, tamamı aşağıda (bkz. 2) |
| Terim tutarsızlığı | 17 satır, çoğunda iki veya daha çok karşılık (bkz. 3) |
| Üslup sorunu | Ağırlıkla 26–31 Aralık'ta eklenen `Knobs`, `KnobEffects` ve `optimizestudio::Page` bağlamları (bkz. 4) |

**Asıl sorun kalite kaybıdır.** Metinler daha kolay anlaşılsın diye sadeleştirilirken teknik anlam ve profesyonel dil zayıfladı. Hedef, sade
**ve** profesyonel bir dildir: bir kullanıcı metni ilk okuyuşta anlamalı, bir uzman da aynı metni eksik veya yanlış bulmamalıdır.

## 2. Eksik çeviriler

Bu metinler `tr()` içinde değildir ve katalogda karşılıkları yoktur; Türkçe arayüzde İngilizce görünür. Düzeltme iki adımdır: metni `tr()` ile
sarmak, ardından çevirisini kataloğa eklemek. Satır numaraları yukarıdaki commit içindir.

| Yer (`gui/src/`) | Metin | Önerilen çeviri |
|---|---|---|
| `fwattrtab.cpp:506` | Firmware OC unavailable: | Donanım yazılımı hız aşırtması kullanılamıyor: |
| `fwattrtab.cpp:547` | Stored in the BIOS, applied at the next boot. Asks for the administrator password. | BIOS'a kaydedilir, sonraki açılışta uygulanır. Yönetici parolası istenir. |
| `fwattrtab.cpp:608` | %1 change(s) saved — reboot to apply | %1 değişiklik kaydedildi. Uygulamak için yeniden başlatın. |
| `fwattrtab.cpp:1215` | … not written: | … yazılamadı: |
| `fwattrtab.cpp:1240` | No changes to apply. | Uygulanacak değişiklik yok. |
| `fwattrtab.cpp:1283` | Some writes failed | Bazı değerler yazılamadı |
| `fwattrtab.cpp:1342` | acpi_call needed | acpi_call gerekli |
| `fwattrtab.cpp:1371` | WMI write failed | WMI yazma işlemi başarısız oldu |
| `healthtab.cpp:960` | Scan failed: | Tarama başarısız oldu: |
| `hometab.cpp:581` | Apply the boot presets again from the next boot on. … | Açılış ön ayarlarını sonraki açılıştan itibaren yeniden uygular. … |
| `hometab.cpp:584` | Apply the automatic scene at login again. Fix the scene's curves first. | Oturum açılışındaki otomatik sahneyi yeniden etkinleştirir. Önce sahnenin eğrilerini düzeltin. |
| `hometab.cpp:2160` | Which GPU drives the internal display — … | Dahili ekranı hangi GPU'nun sürdüğünü belirler; … |
| `hometab.cpp:2179` | Hybrid-mode behaviour of the NVIDIA GPU … | NVIDIA GPU'nun Hibrit kipteki davranışı … |
| `hometab.cpp:2187` | Rescans the PCI bus if the NVIDIA GPU is missing … | NVIDIA GPU bulunamadığında PCI veri yolunu yeniden tarar … |
| `hometab.cpp:2254` | Keyboard backlight level (the same setting Fn+Space cycles). | Klavye aydınlatma düzeyi (Fn+Boşluk ile değişen ayar). |
| `hometab.cpp:2431` | The embedded controller's own Full Speed mode … | Gömülü denetleyicinin (EC) kendi Tam Hız kipi … |
| `hometab.cpp:2470` | Return every fan to Auto … | Tüm fanları Otomatik'e döndürür … |
| `hometab.cpp:2996` | (detected from RPM; cannot be cleared from this kernel) | (devirden algılandı; bu çekirdekten kapatılamaz) |
| `netpage.cpp:158` | One snapshot through pkexec: also names the processes of other users … | pkexec ile tek seferlik görüntü: diğer kullanıcıların süreçlerini de adlandırır … |
| `netpage.cpp:221` | Select a connection of a Wine / .exe program (shown in purple). | Bir Wine / .exe programına ait bağlantı seçin (mor gösterilir). |
| `netpage.cpp:329` | Delete the log of blocked connections? | Engellenen bağlantıların günlüğü silinsin mi? |
| `netpage.cpp:391` | Delete the connection log? | Bağlantı günlüğü silinsin mi? |
| `netpage.cpp:465` | Paste or load a list of addresses, CIDR blocks and ranges; … | Adres, CIDR bloğu ve aralık listesi yapıştırın veya yükleyin; … |
| `netpage.cpp:469` | Published address lists (e.g. FireHOL) … | Yayımlanmış adres listeleri (örneğin FireHOL) … |
| `netpage.cpp:503` | Remove group | Grubu kaldır |
| `netpage.cpp:510` | Remove all… | Tümünü kaldır… |
| `netpage.cpp:686` | A Windows program (Wine, Proton, any runner) that is not on the whitelist … | İzin listesinde bulunmayan bir Windows programı (Wine, Proton veya başka bir çalıştırıcı) … |
| `netpage.cpp:689` | Private, link-local and multicast addresses … are not guarded. | Özel, bağlantı yerel ve çoklu yayın adresleri … korunmaz. |
| `netpage.cpp:691` | While on, the daemon writes every new connection … | Açıkken hizmet her yeni bağlantıyı günlüğe yazar … |
| `netpage.cpp:845` | netguard-helper is not installed. | netguard-helper kurulu değil. |
| `netpage.cpp:1198` | · root snapshot (not refreshing) | · root görüntüsü (yenilenmiyor) |
| `netpage.cpp:1338` | remote port; local port %1 | uzak bağlantı noktası; yerel bağlantı noktası %1 |
| `netpage.cpp:1385` | on, but the daemon is not running | açık, ancak hizmet çalışmıyor |
| `netpage.cpp:1385` | on, but not active in the running daemon — restart it | açık, ancak çalışan hizmette etkin değil; hizmeti yeniden başlatın |
| `netpage.cpp:1628` | Copy address | Adresi kopyala |
| `netpage.cpp:1631` | Blacklist its /64 subnet · Blacklist subnet | /64 alt ağını engelle · Alt ağı engelle |
| `netpage.cpp:1632`, `1639` | Blacklist the owner's whole network… · Blacklist network | Sahibinin tüm ağını engelle… · Ağı engelle |
| `nvidiatab.cpp:2257` | Delete profile '…'? This cannot be undone. | "…" profili silinsin mi? Bu işlem geri alınamaz. |
| `nvregdialog.cpp:328` | Not written: | Yazılamadı: |
| `optimizetab.cpp:1149` | scene not found | sahne bulunamadı |
| `optimizetab.cpp:4407` | Changed by something other than Centurion since it applied them: | Centurion uyguladıktan sonra başka bir program tarafından değiştirilenler: |

Liste, pencere öğelerine doğrudan verilen metinlerin taranmasıyla çıkarıldı. Yardımcı programların (Rust) hata iletileri ve bir değişkende
birleştirilen metinler taramanın dışında kaldı; bunlar arayüz Türkçe açılarak elle denetlenmelidir. Belgelerden yalnızca `KNOBS.md`, sürüm notları ve
`TUTORIAL_TR.md` Türkçedir; `HANDBOOK.md` ve `README.md` yalnızca İngilizcedir.

## 3. Terim listesi

Sayılar, İngilizce terimi içeren çevirilerin katalogdaki yaklaşık dağılımıdır (31 Aralık). Koyu yazılan karşılık kullanılmalıdır.

| İngilizce | Kullanılacak | Katalogda ayrıca geçenler |
|---|---|---|
| firmware | **donanım yazılımı** (113) | firmware (214), ürün yazılımı (13), aygıt yazılımı (12), bellenim (1) |
| preset | **ön ayar** (201) | preset (37), hazır ayar (7) |
| Autotune | **otomatik ayar** (32) | Autotune (36) |
| kernel | **çekirdek** (569) | kernel (121) |
| core (CPU) | **çekirdek**; kernel ile karışırsa "işlemci çekirdeği" | core (18) |
| helper | **yardımcı program** | helper (34), yardımcı (101) |
| service | **hizmet** (28) | servis (36) |
| device | **aygıt** (389) | cihaz (42) |
| adapter (ağ) | **bağdaştırıcı** (36) | adaptör (43); "adaptör" yalnızca güç adaptörüdür |
| throughput | **iş hacmi** (46) | verim (14), aktarım (4) |
| power limit | **güç sınırı** (60) | güç limiti (25) |
| swap | **takas** (73) | swap (36) |
| stock | **fabrika ayarı**; düğmelerde mevcut "Stoka dön" birlikte değiştirilmeli | stok (161), varsayılan (81), fabrika (22) |
| watchdog | **gözcü** (3) | watchdog (10), bekçi (3) |
| Keep (deneme düğmesi) | **Tut** | Koru, Kalsın |
| boot guard | **açılış koruması** | Boot Guard, çevrilmemiş adlar |
| undervolt, offset, boost, EPP, C-state | **olduğu gibi** (offset: "ofset") | voltaj düşürme (10), gerilim düşürme (1) |

Aynı düğmenin sayfadan sayfaya farklı adlandırılması en belirgin örnektir: **Keep** Optimizasyon'da "Tut", AMD GPU sayfasında "Koru", eski
Optimizasyon görünümünde "Kalsın" olarak geçer. **Firmware** sayfası "Donanım yazılımı", ağ sayfasındaki sütun "Aygıt yazılımı"dır.

## 4. Üslup: sade, ama profesyonel

**Kurallar**

1. Kullanıcıya **siz** diye hitap edin. "Sen" dili ve buyruk kipinin kısa biçimi (seç, bas, gez) açıklama cümlelerinde kullanılmaz. Düğme ve menü
   adları kısa kalır: Uygula, Kaydet, Seç….
2. Teknik anlamı koruyun. Kaynaktaki birim, koşul, sınır ve uyarı çeviride de bulunmalıdır.
3. Terimi benzetmeyle değiştirmeyin. Yerleşik terimi kullanın, gerekiyorsa kısa bir açıklama ekleyin.
4. Canlı varlık benzetmelerinden kaçının: disk "dinlenmez", aygıt "istemez", program "söylemez".
5. Tam cümle kurun. "Uzunu diski dinlendirir" gibi öznesi eksik kısaltmalar yazmayın.
6. Gündelik sözcüklerden kaçının: epey, iyice, bir şey, öteki, kötü işler, işe yarar.
7. Kısa tutun. Profesyonel dil, uzun veya ağdalı dil demek değildir.
8. Kaynak İngilizce metin de belirsizse (`Knobs` başlıklarında sık görülür) önce kaynağı düzeltin, sonra çevirin.

**Kötü ve iyi çeviri örnekleri** (sol sütun şu an katalogdadır)

| Bağlam | Kaynak | Mevcut çeviri | Önerilen çeviri |
|---|---|---|---|
| Knobs | Who runs, and for how long | Sıra kimde, ne kadar sürer | Görev sırası ve zaman dilimi |
| Knobs | Who picks the clock: the CPU itself or the kernel | Saati kim seçer: işlemcinin kendisi mi, çekirdek mi | Saat hızını işlemcinin mi, çekirdeğin mi belirleyeceği |
| Knobs | Longer lets the drive rest but risks more unsaved data in a crash (1/100 s) | Uzunu diski dinlendirir ama çökmede daha çok veri kaybettirebilir (1/100 s) | Uzun aralık disk etkinliğini azaltır, ancak bir çökmede daha fazla veri kaybına yol açabilir (1/100 sn) |
| Knobs | auto lets idle SATA disks sleep | auto, boştaki SATA diskleri uyutur | auto, boştaki SATA disklerini düşük güç durumuna geçirir |
| Knobs | Suspend devices together | Aygıtları birlikte uyut | Aygıtları eşzamanlı askıya al |
| Knobs | Tidy memory ahead | Belleği önceden toparla | Belleği önceden birleştir (compaction) |
| Knobs | Promise more memory than there is | Var olandan çok bellek sözü ver | Fiziksel bellekten fazlasını ayırmaya izin ver (overcommit) |
| Knobs | Largest pipe | En büyük boru | En büyük boru hattı (pipe) boyutu |
| Knobs | Sign of life: attempts | Yaşam işareti: deneme | Keepalive: yoklama sayısı |
| Knobs | One receipt for a batch | Toplu alındı bildirimi | Birleştirilmiş alındı bildirimi (ACK) |
| Knobs | Larger groups mean fewer interrupts between cores; 0 returns each at once | Büyük grup, çekirdekler arasında daha az kesme demek; 0 hepsini hemen geri verir | Büyük gruplar çekirdekler arası kesmeleri azaltır; 0 değeri her tamponu bekletmeden iade eder |
| Knobs | Off saves much power when the modem is not used | Modem kullanılmıyorsa kapatmak epey güç kazandırır | Modem kullanılmıyorsa kapatmak güç tüketimini belirgin biçimde azaltır |
| KnobEffects | Intel cards may sleep between voice packets; some access points handle it badly. | Intel kartlar ses paketleri arasında uyuyabilir; bazı erişim noktaları bunu kötü işler. | Intel kartlar ses paketleri arasında güç tasarrufu durumuna geçebilir; bazı erişim noktaları bununla uyumlu çalışmaz. |
| KnobEffects | It is marked as risky, so you decide. | Riskli olarak işaretli, bu yüzden kararı sen verirsin. | Riskli olarak işaretlendiği için karar size bırakılır. |
| KnobEffects | much better · a little better | çok iyi · biraz iyi | çok daha iyi · biraz daha iyi (karşılaştırma anlamı kaybolmuş) |
| optimizestudio::Page | What do you want to set? | Neyi ayarlamak istiyorsun? | Hangi ayarı arıyorsunuz? |
| optimizestudio::Page | How often the kernel looks for hardware errors. Useful while an undervolt is being tested. | Çekirdeğin donanım hatalarına ne sıklıkla baktığı. Voltaj düşürme denenirken işe yarar. | Çekirdeğin donanım hatalarını denetleme sıklığı. Undervolt denemelerinde yararlıdır. |
| OptimizeTab | Risky settings are among them: %1. A bad value would be written before you can sign in. | Aralarında riskli ayarlar var: %1. Kötü bir değer sen oturum açamadan yazılır. | Seçim riskli ayarlar içeriyor: %1. Hatalı bir değer, oturum açmanızdan önce yazılır. |
| OptimizeTab | Nobody confirmed the risky settings in time, so their old values are back. | Riskli ayarları kimse zamanında onaylamadı, bu yüzden eski değerleri geri geldi. | Riskli ayarlar süresi içinde onaylanmadığı için eski değerlerine döndürüldü. |
| healthcenter | All-core clocks well under the single-core maximum are normal; … | … tek çekirdek üst sınırının epey altında olması normaldir; … güç veya sıcaklık limiti demektir | … tek çekirdek üst sınırının belirgin biçimde altında olması normaldir; … güç veya sıcaklık sınırına işaret eder |

**"Sen" diliyle yazılmış metinler** (tümü "siz" diline çevrilmeli)

| Bağlam | Aranacak ifade |
|---|---|
| `optimizestudio::Page` | "sana bırakır" (4 metin), "kaydedersen" (3), "yazabilirsin" (3), "işlemcine, belleğine, disklerine" (2), "kararı sen verirsin", "Neyi ayarlamak istiyorsun?", "geri alabilirsin", "geri değiştirebilirsin", "devam edebilirsin", "Yeniden başlatsan da", "sen oturum açamadan" |
| `KnobEffects` | "sana bırakır", "sana bırakılır", "kararı sen verirsin", "senin kararın", "Değiştirirsen", "%1 değerine çıkarırsan", "Açarsan", "Kapatırsan", "%1 yaparsan" |
| `WorkloadNote` | "sana bırakılır", "senin için önemli" |
| `OptimizeTab`, `RyzenTab` | "sen oturum açamadan" |
| `DgpuPage` | "bir süreç seç … kendi kullanıcına ait … kapatabilirsin" |
| `WifiChannelView` | "yalnızca senin ağını hatırlıyor" |
| `RuntimeHealth`, `ReactiveLighting`, `LightingTab`, `KeyboardView`, `CoSearchDialog` | Açıklama cümlesinde "seç", "bas", "gez" |

## 5. Yöntem ve öneriler

- **Öncelik sırası:** (1) bölüm 2'deki eksikler, (2) "sen" dili, (3) Keep, firmware, preset ve servis terimleri, (4) `Knobs` ile `KnobEffects`
  bağlamlarının (1.121 + 159 metin) baştan sona gözden geçirilmesi.
- **`lupdate`:** PySide6-Essentials ile gelen sürümü geçici bir kopya üzerinde çalıştırın. 489 metni yanlışlıkla eksik gösterir; bunlar başka bir ad
  alanındaki (`appearance`, `WifiTab`, `optimizetexts`, `tunerefusal`, `overviewcards` …) bağlamla kataloğa kayıtlıdır. `lupdate`'in yeniden yazdığı `.ts` dosyasını
  commit etmeyin.
- **Eski kayıtlar:** `lupdate` 2.047 kaydı kullanılmıyor sayar. Bir bölümü yukarıdaki yanlış saptamalardan, bir bölümü çalışma anında gelen metinlerden kaynaklanır.
  Doğrulamadan silmeyin.
- **Denetim:** `python3 gui/tests/translation_tr_test.py` ve `ctest -R i18n`. Bu testler eksik çeviriyi ve bozuk `%1` yer tutucularını bulur; üslubu
  ve `tr()` dışındaki metinleri denetlemez.
- **Kabul ölçütü:** arayüz Türkçe açıldığında bölüm 2'deki metinlerin hiçbiri İngilizce görünmez, "sen" dili aramaları sonuç vermez ve terim
  listesindeki her kavramın tek karşılığı vardır.
