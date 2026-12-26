# Intel undervolt aracı: denetim turu ve devir notu (2026-12-23)

Başlangıç: `371655a`. Dallar: `claude/determined-cerf-r2673k` (ilk tur), `claude/ecstatic-allen-x5okwa` (açık maddeler). Kapsam: `intel_uv.rs`, `intel_uv_daemon.rs`, `intel_uv_search.rs`,
iki ikili dosya ve `gui/src/inteltab.cpp`.

**Hiçbir şey gerçek Intel donanımında denenmedi.** Çalışma ortamında Intel MSR yoktu; doğrulama kod karşılaştırması ve birim
testleridir. Açık maddelerin ilki budur.

## Adres denetimi

Karşılaştırılan kaynaklar: [intel-undervolt](https://github.com/kitsunyan/intel-undervolt),
[undervolt.py](https://github.com/georgewhewell/undervolt), [throttled](https://github.com/erpalma/throttled),
[UnderVolter](https://github.com/wesmar/UnderVolter), [nwinfo `ioctl/ocmb.h`](https://github.com/a1ive/nwinfo/blob/master/ioctl/ocmb.h),
[CapFrameX](https://github.com/CXWorld/CapFrameX) ve [Linux çekirdeği](https://github.com/torvalds/linux)
(`intel_tcc.c`, `intel_tcc_cooling.c`, `turbostat.c`, `turbo_max_3.c`, `msr-index.h`, `intel_rapl_*`). Yalnızca bilgi alındı, kod alınmadı.

| Yazılan adres | Sonuç |
|---|---|
| `0x150` voltaj komutu `0x11`, okuma `0x10`, ofset biti 31:21 | Tüm kaynaklarla aynı |
| `0x150` düzlem 0, 1, 2 | Tüm kaynaklarla aynı |
| `0x150` düzlem 3 ve 4 | **Kaynaklar çelişiyor.** Üç Linux aracı: 3 = System Agent, 4 = Analog I/O. nwinfo ve UnderVolter: 3 = ayrılmış / GT Unslice, 4 = System Agent. 255HX'te 3'ün "desteklenmiyor" yanıtı ve 6'nın MemSS çıkması ikinci listeye uyuyor. Adlar değişti, yazılan numaralar değişmedi |
| `0x150` düzlem 6 (MemSS) ve 7 (NGU) | nwinfo (6 = bellek denetleyicisi) ve CapFrameX (7 = NGU) ile aynı |
| `0x150` IccMax `0x16`/`0x17` | Komut ve 11 bitlik alan doğru. **Parametre çelişkili:** throttled düzlem numarası, nwinfo türevi araçlar ve UnderVolter VR adresi gönderiyor. VR adresi ise "cache" (2) System Agent hattı olabilir. Önlem aşağıda |
| `0x1A2` TCC ofseti, bit 29:24 | Aynı. **Eksikti:** bit 31 kilidi (`intel_tcc_cooling.c`) |
| `0x610` ve `0x606` | Aynı |
| MCHBAR+`0x59A0` | Aynı. Aygıt tablosu eksikti |
| `0x1FC` bit 0 (BD PROCHOT) ve bit 1 (C1E) | Aynı |
| `0x64B` cTDP, bit 31 kilidi | Aynı |
| `0x1AD` turbo oranları, `0xCE` bit 28/29/30 izinleri | Aynı |
| `0xE2` paket C-state sınırı, bit 15 kilidi | Aynı; Haswell ve sonrası istemci işlemcilerde kodlama sığdan derine sıralı |
| `0x64F` / `0x690`, `0x6B0`, `0x6B1` (kayıt temizleme) | `0x6B0`/`0x6B1` her modelde okunup temizleniyordu; artık yalnızca bilinen modellerde |
| `0x607`/`0x608` | CapFrameX ile aynı, yalnızca Arrow Lake'te |

## Düzeltilenler

Güvenlik:
- Cache ve iGPU IccMax değeri, stok değeri çekirdekle aynı değilse stokun üstüne çıkarılamıyor. Önceden HX sınıfında 300 A'e kadar izin vardı.
- IccMax en az 5 A. Önceden 0,25 A açılış profiline yazılabiliyordu.
- TCC kilidi görülüyor ve gösteriliyor. Haswell/Broadwell'de 29:28 bitlerine dokunulmuyor.
- BIOS'un koyduğu pozitif ofset, "0 mV" ve sıfırlama ile silinmiyor.
- GUI ile servisin yazmaları tek kilit altında; birinin geri alması diğerinin değerini ezemez.
- Geri alma, IccMax "sınırsız" bitini de geri koyuyor.

Hatalar:
- Sınıfı bilinmeyen işlemcide (ör. K ve U serisi) IccMax düşürülünce stok değere dönülemiyordu.
- Sıfırlama ve güç kaynağı değişimi cTDP, C1E, PL4 ve turbo oranlarını geri almıyordu.
- Sıcaklık alarmı: denetim, yeniden uygulama aralığına (10 dakikaya kadar) bağlıydı; yeniden uygulama PL1/PL2'yi kısa süre
  yükseltiyordu; alarm sırasında prizden pile geçilirse prizin sınırları geri geliyordu; servis durunca düşük sınırlar kalıyordu.
- `uvsearch` Arrow Lake'te başlamıyordu (olmayan düzlem okuma hatası sayılıyordu).
- "Reset voltages" ipucu yapılan işi yanlış anlatıyordu.

Performans:
- Servis, zaten istenen değeri taşıyan yazmaçlara ve sysfs dosyalarına yazmıyor. Kazanç ölçülmedi.
- Canlı izleme, işlemci başına MSR dosyalarını her örnekte yeniden açmıyor. CLI izleme kullanmadığı tabloyu toplamıyor.

## Çalıştırılan denetimler

- `cargo test -p centurion-helpers` (kitaplık, ikililer, tümleşik testler) ve `cargo clippy --workspace -D warnings`: temiz.
- GUI Qt 6 ile derlendi; `inteltrial`, `i18n` ve bütün `*_static_test.py` testleri geçti. GUI'nin öteki C++ testleri koşulmadı.
- Intel sekmesinin iki sayfası, örnek değerlerle çizilen ekran görüntülerinde denetlendi.

## İkinci tur: açık maddeler

Madde 4, 5 ve 6 kapandı. Madde 2'nin okuma aracı eklendi, kararı donanım çıktısını bekliyor.

- **Tam geri alma (4).** PP0, HWP alt/üst yüzdesi, EPP, uncore, paket C-state sınırı, MCHBAR kopyası ve IccMax "sınırsız" biti
  ilk yazmadan önce `intel-stock.json` içine alınıyor; sıfırlama ve güç kaynağı değişimi bunları geri koyuyor.
  EPP, düzenleyici "performance" iken atlanır (çekirdek başka değeri reddeder). Kilitli MCHBAR kopyası geri konamaz, uyarı verilir.
  Kayıt ilk yazmadan önce alınır: bu sürümden önce yazılmış bir değer varsa, stok kaydı ancak yeniden başlatınca doğru olur.
- **MCHBAR yazması tutmazsa (5)** ve kopya daha düşük sınırlıyorsa sonuç uyarı olur: CLI'da `WRN`, GUI günlüğünde ve geçiş
  listesinde uyarı, hangi sınırın kaç W'ta kaldığıyla.
- **Türkçe (6).** Intel sekmesinin ipuçları, açıklamaları ve durum satırları çevrildi. Kutu başlıkları, düzlem
  adları ve açılır liste seçenekleri de sonradan çevrildi. Profile yazılan adlar (EPP değerleri, `switch`, `package`) İngilizce kalır.
- **IccMax parametresi (2).** `probe-fabric` artık `iccmax` altında VR topolojisini (`0x04`, yayımlanmış iki bit düzeniyle) ve
  0–7 adreslerinin IccMax değerini gösteriyor. Yalnızca okur; araç bu yanıttan sonuç çıkarmaz.

Bu sırada bulunan iki hata da düzeltildi:
- Sıfırlama, aynalanan MCHBAR kopyasını geri koymuyordu.
- Priz ve pil profillerinin paket C-state sınırı farklıysa, yükseltme reddedildiği için kaynak değişimi bütün profili geri alıyordu.
  Artık üretici yazılımının sınırına kadar çıkılabiliyor.

`tests/test_nov2026_security_fixes_static.py` ilk turdan beri düşüyordu (kaynak metni değişmişti, denetlediği kural bozulmamıştı); güncellendi.

Denetimler: `cargo test -p centurion-helpers` ve `cargo clippy --workspace --all-targets -- -D warnings` temiz; GUI derlendi; `report-features`,
`inteltrial`, `i18n`, bütün `*_static_test.py` ve çeviri testi geçti; sekmenin iki sayfası Türkçe çizilip bakıldı. Gerçek donanımda denenmedi.

## Üçüncü tur: donanım beklemeyen özellikler

- **MSR yazması engelliyken** (Secure Boot / lockdown, `msr.allow_writes=off`) PL1/PL2 `powercap`, TCC ofseti çekirdek sürücüsü
  üzerinden yazılıyor; geri alma, sıfırlama ve sıcaklık alarmı da aynı yolu kullanıyor. Voltaj, IccMax, turbo, cTDP, C1E, BD PROCHOT,
  C-state için çekirdekte böyle bir yol yok. `powercap` clamp, etkinleştirme ve kilit bitlerini değiştiremez: istenirse hiçbir şey
  yazılmadan reddedilir. Kesirli zaman pencereleri (ör. 2,44 ms) çekirdekte yuvarlanır; bu, uyarı olarak görünür. MCHBAR kopyası
  bu durumda yazılmaz, daha düşük sınırlıyorsa uyarı verilir.
- **Geçerli sınır satırı:** min(MSR, MCHBAR) ve hangisinin kıstığı; GUI'de ve `centurion-intel-uv read` çıktısında.
- **Stok ve şimdiki değerler** penceresi (Intel sekmesi, alt düğmeler).
- **`uvsearch --idle S`** (varsayılan 60 s, 0 = yok): her adımda yük testinden sonra sürenin yarısı çekirdekten çekirdeğe kısa yükler,
  yarısı boşta bekleme. Eski sürümde başlamış bir arama bu evre olmadan sürer.
- **`uvsearch start --plane gpu`:** iGPU düzlemi `centurion-gpustress core` ile aranıyor; GPU kilitlenmesi de adımı düşürür.
  Yalnızca "iGPU" düzlemi yazılır, "iGPU Unslice" değil.
- Düzeltildi: `uvsearch start`, doğrulanmamış bir geri dönüş kaydını silip geçiyordu; artık önce onun kurtarılmasını istiyor.
- Düzeltildi: GUI'de C-state sınırı bir kez düşürülünce kutu eski sınıra çıkarılamıyordu.

Birim testleri ve lavapipe ile (yazılım Vulkan) denendi; Intel donanımında ve lockdown altında denenmedi.

## Üçüncü tur: simülasyon (2026-12-26)

`docs/qa/intel-uv-2026-12-26/run.sh` gerçek `intel-uv-helper`, servis, `uvsearch` ve gerçek sayfayı sahte bir Intel işlemciyle çalıştırır.
Haswell, Coffee Lake, Rocket Lake sınıfı, Raptor Lake HX, Arrow Lake HX ve doğrulanmamış Meteor Lake modelleri var. 30 helper/servis senaryosu ve
9 sayfa senaryosu geçiyor. Aynı senaryolar eski kodda aşağıdaki hataları gösterdi.

| No | Önem | Bulgu | Düzeltme |
|---|---|---|---|
| IU-01 | Yüksek | Sıfırlama (sayfa, tepsi) ve çökme koruması servise haber vermiyordu: servis PL1/PL2/TCC'yi birkaç saniyede, voltajı fiş değişiminde ya da uyanınca geri yazıyordu. | İstek "hold" ile gider. Yeni açılış profili kaydedilince ya da yeniden başlatınca servis yeniden devralır. Otomatik deneme geri alımı bilerek hold göndermez. |
| IU-02 | Yüksek | Servis yokken uyanma kancası, sahnenin ya da sıfırlamanın üzerine açılış profilini yazıyordu. | Önce hold kaydına bakılır. |
| IU-03 | Orta | BIOS yazmayı durum koduyla reddedince hiçbir şey değişmediği hâlde sonuç "bilinmiyor" oluyordu; servis yeniden denemeyi hemen bırakıyordu. | Eski değerini koruyan yazmaç geri alınmış sayılır, yeniden yazılmaz. |
| IU-04 | Orta | Deneme sürerken tepsiden uygulanan profil, denemenin süresi dolunca sıfırlanıyordu. | Deneme bitene kadar reddedilir (yalnızca kod okuması). |
| IU-05 | Orta | PL1, PL2 ve TCC kutusu işaretlenince 55 W / 90 W / 0 °C öneriliyordu; yalnızca işaretleyip uygulamak sınırı değiştiriyordu. | Canlı değer öneriliyor. |
| IU-06 | Orta | Okuma hatası sayfadaki düzlemleri gizliyor, düzenlenen değerleri siliyor ve "okundu" yazıyordu. | Hata yazılır, sayfa olduğu gibi kalır. |
| IU-07 | Düşük | Profil olmayan güç kaynağına geçiş "Bağlam geçişleri" listesine yazılmıyordu. | Yazılıyor. |
| IU-08 | Düşük | ThrottleStop içe aktarımı, sınırlanan değer yerine dosyadaki değeri yazıyordu. | Girilen değer de yazılır (yalnızca kod okuması). |

**Simülasyonun kanıtladığı:** kodlama, geri alma, stoka dönüş, servis, uyanma, alarm, karantina, arama, eşzamanlı yazma ve tanınmayan
işlemciye hiç yazmama. **Kanıtlamadığı:** gerçek BIOS kilitlerinin yanıtı, IccMax parametresinin anlamı, düzlem 5, Arrow Lake HX'in MCHBAR
kimliği, EC'nin davranışı ve bir ofsetin gerçekten kararlı olup olmadığı. Sahte işlemci belgelere göre yazıldı; belge yanlışsa simülasyon
da yanlıştır.

Bilerek değiştirilmedi: PL1'in PL2'den büyük girilmesi uyarısız kabul ediliyor. Servis çalışırken elle uygulanan PL1/PL2/TCC, servisin
sonraki yazmasında açılış profiline döner; sayfa artık bunu günlükte söylüyor.

## Açık maddeler

Hepsi 255HX'i bekliyor.

1. **Gerçek donanım denemesi.** Sırayla: `centurion-intel-uv read`; `probe-fabric` (3. düzlemin durum kodu 2 ya da 5 olmalı,
   başkaysa `uvsearch` yine başlamaz); küçük ofsetle uygula ve sıfırla; `/run/centurion/intel-stock.json` içeriği; PP0, EPP, uncore
   ve C-state için uygula ve sıfırla, `read` çıktısı başlangıçla aynı olmalı; sıcaklık alarmını düşük eşikle dene; `uvsearch start`; `uvsearch start --plane gpu`; Secure Boot açıkken PL1/PL2 ve TCC yaz, sıfırla.
2. **IccMax parametresi.** `probe-fabric` çıktısındaki `iccmax` bölümü, yazılan 0, 1, 2 numaralarının düzlem mi VR adresi mi olduğunu
   göstermeli. VR adresiyse "cache" satırı kaldırılmalı.
3. **Düzlem 5** (L2 Atom / E-çekirdek) hibrit işlemcilerde yazılmıyor. `probe-fabric` okuyor; doğrulanınca eklenebilir.

## Yeni özellik fikirleri

| Fikir | Neden | Ön koşul |
|---|---|---|
| E-çekirdek turbo sınırı (`0x650`) | `0x1AD` hibritte yalnızca P-çekirdekleri sınırlar | Bayt düzeninin gerçek işlemcide doğrulanması |
| E-çekirdek/L2 voltaj ofseti (düzlem 5) | 12. kuşak ve sonrası için en büyük eksik | Madde 3 |
| V/F noktası başına ofset (`0x11`, nokta 1..N) | Boşta kararlı, yükte derin ofset | 10. kuşak HX/K ve sonrası; nokta tablosu okunmalı |
| AVX oran ofseti (`0x1A`/`0x1B`) | AVX yükünde güç ve ısı düşer | Komutun kuşağa göre anlamı doğrulanmalı |
