# ZenSMU özellikleri ve CPU testleri: kalan işler (22 Aralık 2026)

`claude/stoic-bell-fjhdce` dalındaki `ZENSMU_DEVIR_2026-12-22_TR.md` notunun devamıdır ve onun yerine geçer; o dosya
`main`'e alınmadı. Yalnız ZenSMU'dan alınan işleri ve CPU testini kapsar.

## 1. Bu turda kapananlar

| İş | Commit |
|---|---|
| Kısa çekirdek başına test artık "uzun doğrulama" sayılmıyor: toplam süre test edilen CPU sayısına bölünüyor. Eski kayıtlar da düzelir; CPU listesi olmayan kayıt toplamda 20 dakikaya ulaşıyorsa "length unknown" | `db2a403` |
| Ryzen Curve rozetinin ipucu yükün tam adını yazıyor; yinelenen "Recently used" çevirisi silindi | `d6329ec` |
| `fftram` / `mem` yanlış sonuç verir ve makine denetimi hatası ya da kilitlenme olmazsa rozet sarı "⚠ RAM veya çekirdek" | `e60b4c9` |
| tMRD / tMOD sırası `irusanov/ZenStates-Core` kaynağıyla doğrulandı (aşağıya bakın); değer değişmedi, kod yorumu güncellendi | `64ce709` |
| tWrWrSd artık 6 bit okunuyor (`0x224`, 13:8; önceden 4 bit). 15'in üstündeki değer kırpılmıyor, `safe_floor()` da düşmüyor. Testi: `twrwrsd_above_15_is_not_cut` | `07ce443` |
| BIOS zamanlama düzenleyicisi: izin verilen aralığın dışındaki kayıtlı değer olduğu gibi gösteriliyor ve kullanıcı değiştirmedikçe yazılmıyor (önceden sınıra çekilip başka bir değişiklikle birlikte yazılıyordu; Auto kayıtlar dahil). Yazılabilen aralık değişmedi. Testi: `memorydialog` | bu satırla aynı commit |

**tMRD / tMOD:** ZenStates-Core `Dictionaries/DDR5Dictionary.cs`, `0x50234`: MRD 5:0, MOD 13:8, MRDPDA 21:16, MODPDA 29:24.
`memory_spd.rs` içindeki sırayla aynı. Kaynak, kullanıcının verdiği `ZenStates-Core-master.zip` dosyasıdır (sürümü zip'te yazmıyor).
Aynı karşılaştırmada çıkan farklardan yalnız tWrWrSd düzeltildi; kalanlar bölüm 3'tedir ve kodda **değiştirilmedi**.

## 2. Gerçek donanımda kabul

**Hiçbiri yapılmadı.** Hedef: Legion Pro 7 16AFR10H, Ryzen 9 9955HX3D. CPU yükleri ve `cpu_uncap` yalnız kullanıcının
izniyle, açık işler kaydedildikten sonra çalıştırılmalı.

| # | Kontrol | Beklenen |
|---|---|---|
| 1 | Bellek penceresi: GDM, komut hızı, power-down, yenileme modu, AOD değerleri | BIOS'takiyle aynı. Power-down ve yenileme modu için bölüm 3'e bakın |
| 2 | tMRD ve tMOD, ZenTimings ile karşılaştırma (isteğe bağlı; sıra kaynaktan doğrulandı) | Aynı değerler |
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

## 3. Açık kod kararları: ZenStates-Core ile farklar

**23 Aralık 2026: A, B, C ve E kaynaktaki gibi kodlandı; D için yalnız açık / kapalı gösteriliyor** (testler:
`trfc_comes_from_the_populated_chip_select`, `phywrd_and_stag_field_widths`, `refresh_modes`). Aşağıdaki tablo işten önceki
durumdur. Gerçek bellekte denenmedi. Bellek P-state'i (`0xD6C`) bilerek eklenmedi: BIOS düzenleyicisinin güvenli alt
sınırları bu değerlere dayanır; düşük bir P-state okunursa sınır da düşerdi.

Hepsi `crates/centurion-helpers/src/memory_spd.rs` içinde. Eldeki 9955HX3D okumasında sonuç değiştirmezler (A–B) ya da o
okumada ilgili kayıt yoktur (C–E). Fark tek kaynağa dayanır; hangisinin doğru olduğu donanımda görülmedi.

| # | Alan | Centurion | ZenStates-Core | Etki |
|---|---|---|---|---|
| A | tPHYWRD (`0x258`) | 31:24 | 26:24 (29:28 = PARINL) | PARINL sıfır değilse yanlış gösterilir; yalnız gösterim |
| B | tSTAG (`0x250`) | 23:16 | 26:16 | 256 ve üstü kırpılır; yalnız gösterim |
| C | tRFC1 / tRFC2 | Yalnız `0x260` (CS0) | İlk etkin CS'nin yazmacı (`0x260 + 4 × CS`) | CS0 boşsa yanlış değer. `controller_modes` içindeki "as tRFC1/tRFC2 above" yorumu da bu yüzden doğru değil |
| D | Power-down türü (`0x12C`, bit 29) | 0 active, 1 precharge | "0 = Full, 1 = Partial ?" (kaynak da emin değil) | Etiket yanlış olabilir; açık/kapalı bilgisi (bit 28) iki tarafta aynı |
| E | Yenileme modu (`0x12C`) | Yalnız 18:16; 2 değeri "2x" sayılır | 18:16 ile bit 1 ve 19: Normal, FGR, Mixed, Per-Bank Only; 2 ayrılmış | Banka başına yenileme gösterilmiyor |

ZenStates-Core ayrıca `0x200–0x2DF` yazmaçlarını etkin bellek P-state'ine göre (`0xD6C`, bit 2:0) okur; Centurion hep P-state 0'ı
okur. Kaynak bunu APU'lar için gerekli görüyor; `read_umc()` family 0x19 ve üstü APU'larda da çalışır.

## 4. Doğrulanamayanlar

- **MCE birim adları:** ZenStates-Core'da MCE çözümü yok, oradan doğrulanamaz. Ancak gerçek bir bellek
  denetleyicisi, Fabric veya SMU kaydıyla sınanabilir. Hata üretmeye çalışmayın.
- **Varsayım:** ani yük değişimi ve çekirdekler arası geçiş, kararsız bir offset'i diğer yüklerden önce yakalar.
  Karşılaştırmak için bilinen kararsız bir offset gerekir.

## 5. Bilinen sınırlar

- Rozet yalnız profilin en son biten testini gösterir. Önce SSE, sonra `mem` hata verirse sarı görünür; SSE hatası
  geçmiş listesinde kalır.
- Çöken veya uygulama kapanınca yarım kalan testin kaydında `seconds`, çekirdek başına planlanan süredir; gerçekte ne
  kadar çalıştığı bilinmez, ama etiket bu planlanan süreye göre verilir.
- Durdurulan bir testte toplam süre bütün CPU'lara bölünür; sırası gelmeyen çekirdekler ayrıca belirtilmez.

## 6. Verilmiş kararlar, yeniden açmayın

- UMC'ye doğrudan zamanlama yazılmaz; bellek salt okunur.
- SMU limitleri otomatik geri yazılmaz, yalnız uyarı verilir.
- L3 bank hataları otomatik olarak çekirdek hatası sayılmaz.
- `fftram` ve `mem` CO Search'e girmez: hata RAM'den de gelebilir.
- ZenSMU yükleri aynı çekirdekte ikinci koşuyla değil, başka çekirdeklerin referansıyla karşılaştırılır.
- Kullanıcının kendi stres komutu root olarak çalışmaz.
- RAM kullanan yüklerin hatası rozette sarıdır; makine denetimi hatası, kilitlenme ve çökme kırmızı kalır.
- `experimental`, `main` ile aynı commit'te tutulur; `main` yalnız kullanıcının onayıyla ilerler.

## 7. Doğrulama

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
