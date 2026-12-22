# ZenSMU özellikleri ve CPU testleri: kalan işler (22 Aralık 2026)

`claude/stoic-bell-fjhdce` dalındaki `ZENSMU_DEVIR_2026-12-22_TR.md` notunun devamıdır ve onun yerine geçer; o dosya
`main`'e alınmadı. Yalnız ZenSMU'dan alınan işleri ve CPU testini kapsar.

## 1. Bu turda kapananlar

| İş | Commit |
|---|---|
| Kısa çekirdek başına test artık "uzun doğrulama" sayılmıyor: toplam süre test edilen CPU sayısına bölünüyor. Eski kayıtlar da düzelir; CPU listesi olmayan kayıt toplamda 20 dakikaya ulaşıyorsa "length unknown" | `db2a403` |
| Ryzen Curve rozetinin ipucu yükün tam adını yazıyor; yinelenen "Recently used" çevirisi silindi | `d6329ec` |
| `fftram` / `mem` yanlış sonuç verir ve makine denetimi hatası ya da kilitlenme olmazsa rozet sarı "⚠ RAM veya çekirdek" | `e60b4c9` |

Bu listede açık kod işi kalmadı. Kalanların hepsi gerçek donanım veya dış kaynak ister.

## 2. Gerçek donanımda kabul

**Hiçbiri yapılmadı.** Hedef: Legion Pro 7 16AFR10H, Ryzen 9 9955HX3D. CPU yükleri ve `cpu_uncap` yalnız kullanıcının
izniyle, açık işler kaydedildikten sonra çalıştırılmalı.

| # | Kontrol | Beklenen |
|---|---|---|
| 1 | Bellek penceresi: GDM, komut hızı, power-down, yenileme modu, AOD değerleri | BIOS'takiyle aynı |
| 2 | tMRD ve tMOD (`crates/centurion-helpers/src/memory_spd.rs`) | Bölüm 3'e bakın |
| 3 | `cpu_uncap` | Sınır kalkar; boost, governor, EPP ve en düşük saat eski değerinde kalır |
| 4 | CPU profili olan sahne uygulanır, bir şey değiştirilmez | SMU limit uyarısı **çıkmaz**. Limit dışarıdan değişirse çıkar, geri yazılmaz |
| 5 | Sağlık → güç sınırları → "Bu Sınırları Neler Değiştirebilir" | Makinedeki `bios_limit`, `amd_pmf`, `nvidia-powerd` durumuyla aynı |
| 6 | CPU testi, her yük 1 dk, stok eğri | Geçer. ZenSMU yüklerinin saat, güç ve sıcaklığını not edin; hiç ölçülmedi |
| 7 | CPU testi: çekirdekler arası geçiş ve güç sınırı, 10 dk | Geçer; güç sınırı yükü PPT'ye dayanır |
| 8 | CO Search → Kendi testiniz, örneğin `mprime -t` | Tur sonunda kullanıcı olarak çalışır, süre dolunca alt süreçleriyle kapanır |
| 9 | Tekrarlı doğrulama sırasında kesinti | Arama sürdürülür, çöken değer kaydedilmiş olur |
| 10 | NPU güç modu | Bu makinede `amdxdna` yoksa satır gizli. Yazma, NPU'su olan başka bir makine ister |
| 11 | 16 çekirdek × 3 dk testten sonra Sağlık → Eğri kararlılığı geçmişi | Satırda "kısa tarama" eki; ipucunda "… s per CPU, … s in total · short scan" |
| 12 | Kayıtlı bir profil adıyla uygulanıp test edilir, sonra Ryzen Curve açılır | Rozet doğru renkte, metni kesilmez, ipucunda yükün tam adı var |

Sarı rozet için gerçek hata üretmeyin. Metnin sığdığı, yedeği alınmış `~/.local/state/centurion/cpustress.json` içindeki
bir kaydın `verdict` alanını `fail`, `load` alanını `mem`, `faults` alanını `0` yaparak görülebilir; sonra yedek geri konur.

## 3. Doğrulanamayanlar

- **tMRD / tMOD sırası:** ZenSMU'dan alındı. Eldeki okumada ikisi de 40, tMRDPDA ve tMODPDA da 32 olduğu için hangisinin
  hangisi olduğu anlaşılamıyor. `irusanov/ZenStates-Core` deposuna erişim reddedildi. İki değerin farklı olduğu bir
  okuma ya da bu depoya erişim gerekli.
- **MCE birim adları:** ancak gerçek bir bellek denetleyicisi, Fabric veya SMU kaydıyla sınanabilir. Hata üretmeye çalışmayın.
- **Varsayım:** ani yük değişimi ve çekirdekler arası geçiş, kararsız bir offset'i diğer yüklerden önce yakalar.
  Karşılaştırmak için bilinen kararsız bir offset gerekir.

## 4. Bilinen sınırlar

- Rozet yalnız profilin en son biten testini gösterir. Önce SSE, sonra `mem` hata verirse sarı görünür; SSE hatası
  geçmiş listesinde kalır.
- Çöken veya uygulama kapanınca yarım kalan testin kaydında `seconds`, çekirdek başına planlanan süredir; gerçekte ne
  kadar çalıştığı bilinmez, ama etiket bu planlanan süreye göre verilir.
- Durdurulan bir testte toplam süre bütün CPU'lara bölünür; sırası gelmeyen çekirdekler ayrıca belirtilmez.

## 5. Verilmiş kararlar, yeniden açmayın

- UMC'ye doğrudan zamanlama yazılmaz; bellek salt okunur.
- SMU limitleri otomatik geri yazılmaz, yalnız uyarı verilir.
- L3 bank hataları otomatik olarak çekirdek hatası sayılmaz.
- `fftram` ve `mem` CO Search'e girmez: hata RAM'den de gelebilir.
- ZenSMU yükleri aynı çekirdekte ikinci koşuyla değil, başka çekirdeklerin referansıyla karşılaştırılır.
- Kullanıcının kendi stres komutu root olarak çalışmaz.
- RAM kullanan yüklerin hatası rozette sarıdır; makine denetimi hatası, kilitlenme ve çökme kırmızı kalır.
- `experimental`, `main` ile aynı commit'te tutulur; `main` yalnız kullanıcının onayıyla ilerler.

## 6. Doğrulama

```bash
cmake -S gui -B build -DCMAKE_BUILD_TYPE=Debug -DCENTURION_BUILD_TESTS=ON && cmake --build build
```

```bash
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -j6
```

```bash
python3 gui/tests/translation_tr_test.py
```

```bash
cargo test --workspace --locked --no-fail-fast
```

Rust testlerini `nohup` ile başlatmayın: `every_stop_signal_ends_the_session_and_nohup_is_kept` SIGHUP yok sayıldığı için
yanlışlıkla kırılır.
