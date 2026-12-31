# Knob envanteri (kalibrasyon ve autotune)

## 30 Aralık 2026 güncellemesi

Toplam 594 ayar tanımı var. Bu sürümde eklenen iki satır elle seçilir; yerleşik profiller, kalibrasyon ve Autotune bunları seçmez. Çekirdeğin sunmadığı dosyanın satırı görünmez.

| Sayfa | Anahtar | Kapsam ve sınırlar |
|---|---|---|
| Kernel Tuning | `kernel.watchdog_cpumask` | Kilitlenme algılayıcısının izlediği işlemciler: hepsi, bir CCD ya da P / E çekirdekleri. Dışarıda kalan işlemcideki takılma bildirilmez. |
| Network Tuning | `net.tcp_ecn_option` | 0–2. Yalnız `net.tcp_ecn` 3, 4 veya 5 iken etkilidir. |

Değişen satırlar: `net.tcp_ecn` Accurate ECN olan çekirdekte 5'e kadar gider, ötekilerde sınır 2'dir. `cpu.rapl_pl1` ve `cpu.rapl_pl2` satırlarının üst sınırı donanım yazılımının `ppt_pl1_spl` / `ppt_pl2_sppt` aralığından gelir; aralık yoksa sınır, işlemcinin anma gücü (TDP) ile açılıştaki değerin büyüğüdür, ikisi de bilinmiyorsa yazılmaz. Bu iki satır MSR ve MMIO değerlerinden düşük olanını gösterir. `pci.link_cap*` satırları, bağlantı noktasından yavaş bir aygıtı sınırlama saymaz.

## 26 Aralık 2026 güncellemesi

Toplam 592 ayar tanımı vardı; 223 satır ikinci turda eklendi, listesi [en sonda](#elle-ayarlanan-satırlar-223). Bu bölüm ilk turu (362) anlatır. Değerler çekirdek kaynağından ve belgelerinden seçildi; etkileri henüz bir makinede ölçülmedi.

| Sayfa | Anahtar | Kapsam ve sınırlar |
|---|---|---|
| Optimize → CPU | `cpu.epp`, `cpu.epp_ccd{0,1}`, `cpu.epp_pcore`, `cpu.epp_ecore` | Çekirdek sayısal EPP kabul ediyorsa (amd-pstate 7.1+, `hwp_epp` olan intel_pstate) 64, 96 ve 160 da seçilebilir. Önayar 0–255 arası her tam sayıyı tutabilir. |
| Optimize → Memory | `thp.mthp_shmem_64k` | Yeni satır. Paylaşılan bellek için 64 KB sayfa. Autotune yalnızca ölçümle seçer; `always` ölçülmez. |
| Optimize → Scheduler | `kernel.rcu_expedited`, `kernel.rcu_normal` | Yeni satırlar. `rcu_normal=1` ötekini etkisiz bırakır. Autotune, önyükleme parametresi yokken açık kalmış `rcu_expedited` değerini 0 yapar. |
| Optimize → Scheduler | `wq.affinity_scope` | `cache_shard` eklendi (7.1'den beri çekirdek varsayılanı). |
| Optimize → Scheduler | `sched.feat_next_buddy` | Kural kaldırıldı, yalnızca ölçüm açar. |
| Optimize → Storage | `fs.f2fs_cp_interval_s` | Yeni satır. Bağlı bütün F2FS bölümleri, 10–600 s. Uzun aralıkta çökme anında kaybolabilecek iş artar. |
| Optimize → Storage | `fs.f2fs_wb_interval_ms` | Yeni satır. Bağlı bütün F2FS bölümleri, 100–30.000 ms, çekirdek 7.4+. |
| Optimize → Network | `net.mt76_{runtime_pm,deep_sleep,idle_timeout}` | Network Tuning sayfasından taşındı. İlk ikisi için kural var: Gaming kapatır, PowerSave açar. Kablosuz güç kilidi açıkken bu ikisi açılamaz. |

Kalibrasyona iki anahtar girdi: `thp.mthp_shmem_64k` ve `cpu.epp_dies`. İkincisi tabloda satırı olmayan bir ölçüm anahtarıdır; iki CCD'ye aynı EPP değerini yazar.

## 22 Aralık 2026 güncellemesi

Toplam 357 ayar tanımı vardı. Yeni satır: `npu.power_mode` (Optimize → Devices), `amdxdna` sürücüsünün beş güç modu. NPU'su olmayan işlemcide görünmez. Yerleşik profiller, kalibrasyon ve Autotune bu değeri seçmez.

## 21 Aralık 2026 güncellemesi

Toplam 356 ayar tanımı vardı. Bu sürümde eklenen 33 satırı elle seçebilirsiniz. Yerleşik profiller, kalibrasyon ve Autotune bu yeni değerleri seçmez. Çekirdeğin sunmadığı dosyanın satırı görünmez.

| Sayfa | Anahtar | Kapsam ve sınırlar |
|---|---|---|
| Network Tuning | `net.tcp_rmem_max`, `net.tcp_wmem_max` | `tcp_rmem` / `tcp_wmem` üçüncü değeri. Diğer iki değer olduğu gibi kalır. |
| Network Tuning | `net.tcp_rto_min_us`, `net.tcp_fin_timeout`, `net.tcp_keepalive_{time,intvl,probes}` | TCP süreleri ve yoklama sayısı. |
| Network Tuning | `net.tcp_comp_sack_{delay_ns,slack_ns,nr,rtt_percent}` | Seçmeli onayların birleştirilmesi. |
| Network Tuning | `net.skb_defer_max`, `net.rfs_flow_entries`, `net.rfs_flow_cnt` | Ertelenen tampon bırakma ve RFS. RFS için iki satır birlikte gerekir. |
| Storage Tuning | `blk.async_depth`, `blk.io_timeout_ms`, `blk.discard_max_bytes`, `blk.write_cache` | Discard boyutu her diskin donanım sınırına ve birim boyutuna göre denetlenir. `write_cache=through` veri kaybı riski taşır. |
| Kernel Tuning | `vm.overcommit_memory`, `vm.overcommit_ratio`, `vm.admin_reserve_kbytes`, `vm.user_reserve_kbytes` | Bellek taahhüdü. `overcommit_kbytes` ayarlıyken oran satırı görünmez. |
| Kernel Tuning | `vm.lowmem_reserve_ratio_dma32`, `vm.nr_hugepages`, `fs.fuse_max_pages_limit`, `kernel.watchdog_thresh`, `sched.tunable_scaling` | `lowmem_reserve_ratio` dizisinde yalnızca DMA32 sütunu değişir. |
| Optimize → Devices | `pm.sync_on_suspend`, `pm.async`, `pm.image_size`, `pm.hibernate_threads`, `snd.acp_pdm_gain`, `nvme.temp_warn_c` | NVMe uyarısı 40–95 °C. Disk tam kelvine yuvarlar; 0,5 °C'ye kadar fark aynı değer sayılır. |

`queue/io_poll` eklenmedi: güncel çekirdekler bu dosyaya yazılanı yok sayar.

## 18 Aralık 2026 güncellemesi

Toplam 322 ayar tanımı var. Bu sürümde eklenen 16 satırı elle seçebilirsiniz. Yerleşik profiller, kalibrasyon ve Autotune bu yeni değerleri seçmez. Aşağıdaki aralıklar Centurion’un kabul ettiği değerlerdir. Bir satırın kullanılabilirliği çekirdeğin sunduğu dosyalara ve aygıt kimliğinin doğrulanabilmesine bağlıdır.

| Sayfa | Anahtar | Kapsam ve sınırlar |
|---|---|---|
| Optimize → Storage | `blk.nvme{1,2}.max_sectors_kb` | Disk başına tek istek boyutu. En az 4 KiB, en çok donanım sınırı veya 1.048.576 KiB. Mantıksal blok boyutuna hizalı olmalıdır. |
| Optimize → Storage | `blk.nvme{1,2}.iostats` | Disk başına G/Ç sayaçlarını açar veya kapatır. İzleme sırasında açık tutun. |
| Kernel Tuning | `vm.numa_stat` | NUMA tahsis sayaçları. Kapatmak sayaçları sıfırlar. Ayarı geri almak geçmiş sayımları geri getirmez. |
| Kernel Tuning | `vm.min_slab_ratio`, `vm.min_unmapped_ratio` | Yerel geri kazanım eşikleri, %0–100. `zone_reclaim_mode=0` iken arayüz bu değerleri etkisiz olarak gösterir. |
| Storage Tuning | `f2fs.fs{1,2}.gc_max_sleep_time` | Bölüm başına normal çöp toplama döngüsünün en uzun beklemesi, 1–600.000 ms. Alt sınırı Optimize → Storage içindeki aynı bölümden seçin. |
| Network Tuning | `net.tx_queue_len` | Fiziksel ağ arayüzlerinin tümünde 16–16.384 paket. Kuyruk disiplininin kendi sınırı olabilir. |
| Network Tuning | `net.dev_weight_rx_bias`, `net.dev_weight_tx_bias` | RPS ve gönderim işleme bütçeleri için ayrı ayrı 1–8 çarpanı. |
| Network Tuning | `net.tcp_tso_rtt_log` | 0–31. Sıfır, TCP TSO boyutunun gidiş dönüş süresine göre ayarlanmasını kapatır. |
| Network Tuning | `net.tcp_rcvbuf_low_rtt` | TCP alım tamponunun daha yavaş büyüdüğü gidiş dönüş süresi eşiği, 0–100.000 µs. |
| Network Tuning | `net.tcp_pingpong_thresh`, `net.tcp_backlog_ack_defer` | İstek ve yanıt sınıflandırması için 1–255 alışveriş. Soket kuyruğunda toplu onay için 0 veya 1. |

Genel `blk.max_sectors_kb` veya `blk.iostats` seçiliyse aynı özelliğin disk satırları atlanır. NVMe istek boyutunda donanım sınırını aşan veya blok boyutuna uymayan değerler yazılmadan reddedilir. F2FS alt ve üst sınırları birlikte denetlenir. Geri alma sırasında diğer sınırla çelişen tek bir değer geri yüklenmez. Bu durumda iki sınırı birlikte geri alın.

Canlı değerin üzerinde bekleyin. F2FS üst sınırında okunabilen boş ve kirli segment sayıları, bekleyen discard komutları ve en kısa bekleme görünür. `vm.vfs_cache_pressure` satırında çekirdek paydayı sunuyorsa oran da görünür. Eksik sayaçlar sıfır olarak gösterilmez.

## 16 Aralık 2026 güncellemesi

16 Aralık sürümünde 306 ayar tanımı vardı. Aşağıdaki eski envanter tarihsel bir özettir. Bir ayarın görünmesi donanım, çekirdek yapılandırması ve okuma yetkisine bağlıdır. Bu 15 satır elle seçilir. Yerleşik profiller değişmedi. Sayısal aralıklar Centurion sınırlarıdır.

| Sayfa | Anahtar | Değer ve kapsam |
|---|---|---|
| Optimize → Storage | `blk.nvme{1,2}.nomerges` | Sürücü başına 0 tam birleştirme, 1 basit denetim, 2 kapalı |
| Optimize → Storage | `blk.nvme{1,2}.wbt_lat_usec` | Sürücü başına 0–1.000.000 µs, 0 kısıtlamayı kapatır |
| Kernel Tuning | `fs.inotify.max_queued_events` | Yeni inotify örneklerinde 1.024–262.144 olay |
| Kernel Tuning | `fs.aio_max_nr` | Linux AIO için 65.536–1.048.576 istek, io_uring kapsam dışı |
| Network Tuning | `net.tcp_moderate_rcvbuf` | TCP alım tamponunu otomatik büyütme, 0 veya 1 |
| Network Tuning | `net.tcp_min_tso_segs`, `net.tcp_tso_win_divisor` | 1–64, TCP gönderim gruplarını etkiler |
| Storage Tuning | `f2fs.fs{1,2}.readdir_ra` | Her F2FS bölümünde dizin okurken inode ön okuması, 0 veya 1. Kalibrasyon, `live.iostat_enable` ile birlikte, yalnız `--dir` klasörünün durduğu bölümde ölçer; autotune seçmez |
| Storage Tuning | `f2fs.fs{1,2}.gc_idle_interval`, `f2fs.fs{1,2}.discard_idle_interval` | Bölüm başına 1–60 saniye. Discard satırının etkisi arka plan discard desteğine bağlıdır. |

Genel `blk.nomerges` ve `blk.wbt_lat_usec` satırları seçilirse karşılık gelen disk satırları atlanır. NVMe sırası denetleyici seri numarası ve ad alanına göre belirlenir. Linux aygıt numarasına bakarak tahmin etmeyin.

**F2FS profil geçişi.** Eski sıralama `features` gibi genel dizinleri de sayıyordu. Yeni sıralama `free_segments` sunan bağlı örnekleri dizin adına göre sıralar. Eski `f2fs.fs{1,2}.{gc_idle,iostat_enable,min_gc_sleep_time}` ayarları yanlış bölüme yazılmaması için atlanır. İlgili profilleri açın, bölüm adını doğrulayın ve gerekiyorsa `f2fs.fs{1,2}.live.{gc_idle,iostat_enable,gc_min_sleep_time}` satırlarını yeniden seçip kaydedin. Bağlı bölümler veya sıraları değişirse profili yeniden kontrol edin.

**Veri toplama.** `bash lpm-collect.sh --tuning-only -o DIR` var olan dizine `lpm-tuning.tar.gz` yazar. Farklı ölçümler için farklı dizin kullanın. Normal toplama da aynı üç ayar dosyasını içerir. `missing` ve `unavailable` değerlerini sıfır kabul etmeyin. Sayaçları aynı açılıştaki iki ölçümün farkıyla yorumlayın. Paylaşmadan önce arşivi gözden geçirin. Tam toplama, özellikle root ile alınan ham ACPI (BIOS) tabloları, cihaza özgü bilgi içerebilir.

---

Kaynak koddan üretildi (2026-11-01; 2026-11-23: 13 EEVDF feature biti, /sys dökümünden 37 knob ve MC/PKG sched domain satırları eklendi; 2026-11-25: /sys dökümünden 6 knob daha, elle işlendi): `tune::TUNABLES`, `calib::EXCLUDED`, `calib::phases_for`, `calib::dev_key`; autotune sütunu `autotune.rs`'in test dışı kodunda knobun adının geçip geçmediğine göre.

- **Kalibrasyon**: evet = tasarım oturumunda ölçülür (makineye göre atlanma koşulu parantez içinde).
- Her knob, dosyası bu makinede/çekirdekte yoksa atlanır (ör. `cpu.epp_boost` yalnız yamalı çekirdekte).
- **Faz[test]**: knobun kendi test listesi. Idle/load tasarım koşuları her koşuda CPU paketini (oyun döngüsü, kare süreleri, single/multi, işler) ve bellek probunu (fault, TLB, RSS) birlikte çalıştırır; köşeli parantez tek-knob (`--oat`) modunu ve süre tahminini belirler.
- **Autotune**: *ölçüm (joint)* = ortak modelden seçilir; *kural + ölçüm* = kural ön bilgidir, ölçüm güvenle aksini gösterirse ezer; *yalnız kural* = ölçülmeden kuralla; — = hiç ayarlanmaz (yalnız elle).
- Birleşik knoblar (`thp`, `vm.dirty`, `launch.slice_us`, `cpu.epp_dies`) TUNABLES dışında tanımlıdır; `thp` 5 mod, idle+load; `vm.dirty` IO fazı; `cpu.epp_dies` birden çok CCD varken iki CCD'nin EPP'si, idle+load.

Not (tahminli 223 satır hariç, onların kendi tablosu var; içlerinden `effects::MEASURED` listesindeki 30 satır da ölçülür ve autotune sonucu izler): Autotune sütunu "—" olan ve hiçbir yerleşik presette geçmeyen satırlar (`tune::HOME_NETWORK/STORAGE/KERNEL`) Optimizasyonlar sekmesinde değil, Sağlık > Sistem araçları > Ağ / Depolama / Çekirdek ayarları sayfalarında görünür.

Özet: 266 knob · kalibre + autotune 146 · yalnız autotune kuralı 45 · hiçbiri 75 (son iki gruptan 7 satır ölçülür, sonucu yalnız raporda görünür)

## CPU (38)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `cpu.pstate_status` | evet [tek başına] | idle[güç+cpu] load[cpu] | yalnız kural (ölçüm raporda) |  |
| `cpu.intel_pstate_status` | evet [tek başına] | idle[güç+cpu] load[cpu] | yalnız kural (ölçüm raporda) |  |
| `cpu.dynamic_epp` | hayır | — | yalnız kural | hands EPP to the kernel: rewrites every EPP row (structural) |
| `cpu.governor` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.epp` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.epp_boost` | evet [Amd] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.boost` | evet [X3D'de hayır: frekans CCD'si ölçülür] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.min_freq` | evet | idle[cpu+power] | kural + ölçüm |  |
| `cpu.floor_freq` | evet [CPPC Performance Priority] | load[cpu] | kural + ölçüm (Gaming: yalnız kural) |  |
| `cpu.governor_ccd0` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.governor_ccd1` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.epp_ccd0` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.epp_ccd1` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.boost_ccd0` | evet [Amd, X3D: yalnız frekans CCD'si] | idle[cpu+power] | kural + ölçüm |  |
| `cpu.boost_ccd1` | evet [Amd, X3D: yalnız frekans CCD'si] | idle[cpu+power] | kural + ölçüm |  |
| `cpu.max_freq_ccd0` | evet [X3D] | idle[cpu+power] | kural + ölçüm (yalnız Desktop) |  |
| `cpu.max_freq_ccd1` | evet [X3D] | idle[cpu+power] | kural + ölçüm (yalnız Desktop) |  |
| `cpu.hwp_dynamic_boost` | evet [Intel] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.max_perf_pct` | evet [Intel] | idle[cpu+power] load[cpu] | ölçüm (Gaming ve Throughput hariç) |  |
| `cpu.min_perf_pct` | evet [Intel] | idle[cpu+power] | ölçüm (joint) |  |
| `cpu.epb` | evet [Intel] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.epp_pcore` | evet [Intel] | idle[cpu+power] load[cpu] | kural + ölçüm (Gaming: yalnız kural) |  |
| `cpu.epp_ecore` | evet [Intel] | idle[cpu+power] load[cpu] | kural + ölçüm (Gaming: yalnız kural) |  |
| `cpu.max_freq_pcore` | hayır | — | — | core-type role (structural) |
| `cpu.max_freq_ecore` | hayır | — | — | core-type role (structural) |
| `cpu.uncore_max_khz` | evet [Intel] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.uncore_min_khz` | evet [Intel] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.rapl_pl1` | hayır | — | — | firmware power limit |
| `cpu.rapl_pl2` | hayır | — | — | firmware power limit |
| `cpu.tcc_offset` | hayır | — | — | thermal limit |
| `cpu.x3d_mode` | evet [Amd] | idle[cpu+power] | kural + ölçüm |  |
| `cpu.idle_governor` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.cstate_max` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.wake_latency_us` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.schedutil_rate_limit_us` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `clock.source` | hayır | — | yalnız kural | repair only (structural) |
| `cpu.smt` | evet [tek başına; yalnız açıkken] | idle[güç+cpu] load[cpu] | yalnız kural (ölçüm raporda) |  |
| `cpu.ccd_park` | hayır | — | yalnız kural | takes CPUs offline |

## Memory (64)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `thp.enabled` | hayır | — | yalnız kural (birleşik knob üzerinden) | tested as the thp group |
| `thp.shmem_enabled` | evet | idle[mem] load[mem] | ölçüm (joint) |  |
| `thp.defrag` | evet | load[mem] | kural + ölçüm |  |
| `thp.khugepaged_defrag` | hayır | — | — | acts only when no free 2 MB block is left |
| `thp.mthp_16k` | hayır | — | yalnız kural (birleşik knob üzerinden) | thp group |
| `thp.mthp_32k` | hayır | — | yalnız kural (birleşik knob üzerinden) | thp group |
| `thp.mthp_64k` | hayır | — | yalnız kural (birleşik knob üzerinden) | thp group |
| `thp.mthp_128k` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `thp.mthp_256k` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `thp.mthp_512k` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `thp.mthp_1m` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `thp.mthp_shmem_64k` | evet | idle[mem] load[mem] | ölçüm (joint) |  |
| `thp.khp_max_ptes_none` | evet (THP kapalıysa atlanır) | idle[khugepaged] | kural + ölçüm |  |
| `thp.khp_pages_to_scan` | hayır | — | yalnız kural | khugepaged's pace: minutes |
| `thp.khp_scan_sleep_ms` | hayır | — | yalnız kural | khugepaged's pace: minutes |
| `thp.khp_max_ptes_swap` | evet (THP kapalıysa veya takas yoksa atlanır) | idle[khugepaged] | kural + ölçüm |  |
| `thp.khp_alloc_sleep_ms` | hayır | — | — | a pause of a minute |
| `mm.lru_gen` | evet | idle[mem+cpu] load[mem+cpu] | kural + ölçüm |  |
| `mm.lru_gen_min_ttl` | evet | load[mem] | kural + ölçüm |  |
| `mm.ksm_run` | hayır | — | yalnız kural | no effect without mergeable memory |
| `mm.ksm_advisor` | hayır | — | — | no effect without mergeable memory |
| `thp.khp_max_ptes_shared` | evet (THP kapalıysa atlanır) | idle[khugepaged] | ölçüm (joint) |  |
| `thp.use_zero_page` | evet | load[mem] | ölçüm (joint) |  |
| `vm.compact_unevictable_allowed` | evet | load[mem] | ölçüm (joint) |  |
| `vm.dirtytime_expire_seconds` | hayır | — | — | 12 h timestamp age: longer than a run, unmeasurable |
| `vm.max_map_count` | hayır | — | yalnız kural | a limit, not a cost |
| `vm.swappiness` | evet (swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `vm.compaction_proactiveness` | evet | load[mem] | kural + ölçüm |  |
| `vm.watermark_boost_factor` | evet | load[mem] | kural + ölçüm |  |
| `vm.watermark_scale_factor` | evet | load[mem] | kural + ölçüm |  |
| `vm.min_free_kbytes` | evet | load[mem] | kural + ölçüm |  |
| `vm.zone_reclaim_mode` | evet (tek NUMA düğümünde atlanır) | load[mem] | kural + ölçüm |  |
| `vm.page_lock_unfairness` | evet | load[mem] | ölçüm (joint) |  |
| `vm.stat_interval` | evet | idle[cpu+power] | ölçüm (joint) |  |
| `vm.page_cluster` | evet (swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `vm.dirty_background_ratio` | hayır | — | — (birleşik knob üzerinden) | vm.dirty |
| `vm.dirty_ratio` | hayır | — | — (birleşik knob üzerinden) | tested as vm.dirty |
| `vm.dirty_background_bytes` | hayır | — | yalnız kural (birleşik knob üzerinden) | vm.dirty |
| `vm.dirty_bytes` | hayır | — | yalnız kural (birleşik knob üzerinden) | vm.dirty |
| `vm.dirty_writeback_centisecs` | hayır | — | — | periodic flush every 5-15 s: longer than a run, unmeasurable |
| `vm.dirty_expire_centisecs` | hayır | — | — | 30-60 s data age: longer than a run, unmeasurable |
| `vm.vfs_cache_pressure` | evet | load[mem] | kural + ölçüm |  |
| `zswap.enabled` | evet (zram varsa / swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `zswap.compressor` | evet (zram varsa / swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `zswap.max_pool_percent` | evet (zram varsa / swap yoksa atlanır) | load[mem] | ölçüm (joint) |  |
| `zswap.shrinker_enabled` | evet (zram varsa / swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `vm.defrag_mode` | evet | load[mem] | ölçüm (joint) |  |
| `thp.shrink_underused` | evet | load[mem] | ölçüm (joint) |  |
| `zswap.accept_threshold` | evet (zram varsa / swap yoksa atlanır) | load[mem] | ölçüm (joint) |  |
| `vm.percpu_pagelist_high_fraction` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `vm.extfrag_threshold` | evet | load[mem] | ölçüm (joint) |  |
| `mm.fault_around_bytes` | evet | load[mem] | ölçüm (joint) |  |
| `mm.tlb_single_page_flush_ceiling` | evet | load[mem] | ölçüm (joint) |  |
| `vm.laptop_mode` | evet | load[mem] | ölçüm (joint) |  |
| `vm.oom_kill_allocating_task` | hayır | — | — | behaviour, not performance |
| `fs.inotify.max_user_instances` | hayır | — | — | a limit, not a cost |
| `fs.inotify.max_user_watches` | hayır | — | — | a limit, not a cost |
| `mm.ksm_use_zero_pages` | hayır | — | — | no effect without mergeable memory |
| `mm.ksm_smart_scan` | hayır | — | — | no effect without mergeable memory |
| `mm.ksm_pages_to_scan` | hayır | — | — | no effect without mergeable memory |
| `mm.ksm_sleep_ms` | hayır | — | — | no effect without mergeable memory |
| `mm.damon_reclaim` | hayır | — | — | reclaims pages idle for 2 min: longer than a run, unmeasurable |
| `kernel.numa_promote_rate_limit` | hayır | — | — | memory tiering only |
| `mm.swap_vma_readahead` | evet | load[mem] | ölçüm (joint) |  |

## Scheduler (78)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `sched.ext` | evet [tek başına; scx_* kuruluysa; modlarıyla: `lavd.gaming` …] | idle[güç+cpu] load[mem+cpu] | — (ölçüm raporda) |  |
| `kernel.split_lock_mitigate` | hayır | — | yalnız kural | no split locks in the benchmarks: unmeasurable |
| `kernel.watchdog` | hayır | — | yalnız kural | never disabled |
| `kernel.nmi_watchdog` | evet | idle[cpu+power] | kural + ölçüm |  |
| `kernel.rcu_expedited` | evet (nohz_full yoksa) | idle[RCU+power] | kural + ölçüm |  |
| `kernel.rcu_normal` | evet (nohz_full yoksa) | idle[RCU+power] | ölçüm (joint) |  |
| `kernel.numa_balancing` | evet (tek NUMA düğümünde atlanır) | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.timer_migration` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.sched_autogroup` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.cfs_bandwidth_slice_us` | hayır | — | — | only with CPU quotas |
| `kernel.sched_util_clamp_min_rt_default` | hayır | — | yalnız kural | RT tasks only |
| `kernel.sched_energy_aware` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.sched_schedstats` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `sched.itmt` | hayır | — | yalnız kural | preferred cores go to the load phase's ballast, not to the probes (structural) |
| `sched.preempt` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `sched.base_slice_ns` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.min_base_slice_ns` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.migration_cost_ns` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `sched.nr_migrate` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.cgroup_mode` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_balance` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_aggr_tolerance` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_imb_pct` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_overload_pct` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_next_buddy` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_run_to_parity` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.sched_bore` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_inherit_type` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_smoothness` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_penalty_offset` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_penalty_scale` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_cache_lifetime` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.yield_type` | evet [Project C] | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.infinity_smt_divisor` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_preempt_short` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_delay_dequeue` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_hrtick` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_sis_util` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_ttwu_queue` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_cache_hot_buddy` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_place_lag` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_place_deadline_initial` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_place_rel_deadline` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_wakeup_preemption` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_pick_buddy` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_delay_zero` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_wa_idle` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_wa_weight` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_wa_bias` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_util_est` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_attach_age_load` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_nontask_capacity` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_lb_min` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_ni_random` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_ni_rate` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_hrtick_dl` | hayır | — | — | SCHED_DEADLINE entities only |
| `sched.feat_paranoid_avg` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `wq.affinity_scope` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `wq.cpumask` | evet [X3D veya hibrit] | idle[cpu] load[mem+cpu] | kural + ölçüm (Gaming: yalnız kural) |  |
| `irq.affinity` | evet [X3D veya hibrit; irqbalance çalışmıyorken] | idle[cpu] load[mem+cpu] | kural + ölçüm (Gaming: yalnız kural) |  |
| `irq.nvidia` | evet [`irq.affinity` gibi; prizde, NVIDIA kartı uyanıkken] | idle[güç+GPU beklemesi] | ölçüm (Gaming: yok) |  |
| `irq.nvme` | evet [X3D veya hibrit; irqbalance çalışmıyorken] | io[storage] | ölçüm (Gaming: seçilmez) | yalnız taşınabilen kesmeler yazılır |
| `irq.nvme1`, `irq.nvme2` | evet [birden çok sürücü; yalnız test edilen disk] | io[storage] | — | ölçülür, seçimi elle; `irq.nvme` seçiliyse atlanır |
| `sched.llc_epoch_period` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_epoch_affinity_timeout` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.numa_scan_size_mb` | hayır | — | — | single NUMA node: no effect |
| `sched.numa_scan_period_min_ms` | hayır | — | — | single NUMA node: no effect |
| `sched.numa_scan_period_max_ms` | hayır | — | — | single NUMA node: no effect |
| `sched.numa_scan_delay_ms` | hayır | — | — | single NUMA node: no effect |
| `sched.numa_hot_threshold_ms` | hayır | — | — | memory tiering only |
| `sched.rseq_slice_ext_nsec` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_rt_runtime_us` | evet [6.12+; yalnız 950000 ile sınırsız] | idle[cpu] load[mem+cpu] | — (ölçüm raporda) |  |
| `kernel.sched_rr_timeslice_ms` | hayır | — | — | SCHED_RR programs only: none in the benchmarks |
| `sched.mc_imbalance_pct` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.mc_min_interval` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.mc_max_interval` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.mc_busy_factor` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.pkg_imbalance_pct` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.pkg_min_interval` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.pkg_max_interval` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.pkg_busy_factor` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |

## Storage (22)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `blk.scheduler` | evet | io[io] | kural + ölçüm |  |
| `blk.wbt_lat_usec` | evet | io[io] | kural + ölçüm |  |
| `blk.read_ahead_kb` | evet | io[io] | kural + ölçüm |  |
| `blk.rq_affinity` | evet | io[io] | kural + ölçüm |  |
| `blk.nomerges` | evet | io[io] | kural + ölçüm |  |
| `blk.iostats` | evet | io[io] | kural + ölçüm |  |
| `blk.add_random` | evet | io[io] | kural + ölçüm |  |
| `fs.f2fs_cp_interval_s` | hayır | — | yalnız kural | periodic checkpoint every 60 s: longer than a run, unmeasurable |
| `fs.f2fs_wb_interval_ms` | hayır | — | yalnız kural | periodic metadata writeback: too rare for a run to resolve |
| `blk.nr_requests` | evet | io[io] | kural + ölçüm |  |
| `blk.max_sectors_kb` | evet | io[io] | ölçüm (joint) |  |
| `blk.kyber_read_lat_ns` | hayır | — | — | elevator tunable: manual only |
| `blk.kyber_write_lat_ns` | hayır | — | — | elevator tunable: manual only |
| `blk.dl_read_expire_ms` | hayır | — | — | elevator tunable: manual only |
| `blk.dl_write_expire_ms` | hayır | — | — | elevator tunable: manual only |
| `blk.dl_fifo_batch` | hayır | — | — | elevator tunable: manual only |
| `blk.dl_writes_starved` | hayır | — | — | elevator tunable: manual only |
| `blk.bfq_low_latency` | hayır | — | — | elevator tunable: manual only |
| `blk.bfq_slice_idle_ms` | hayır | — | — | elevator tunable: manual only |
| `btrfs.discard_iops_limit` | hayır | — | — | background TRIM pacing: the storage suite never waits for it |
| `btrfs.discard_kbps_limit` | hayır | — | — | background TRIM pacing: the storage suite never waits for it |
| `btrfs.discard_max_size` | hayır | — | — | background TRIM pacing: the storage suite never waits for it |

## Network (32)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `net.tcp_congestion` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `net.default_qdisc` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `net.wifi_power_save` | ayrı komut | `--wifi-probe` | kural + ölçüm | ana oturumda ölçülmez |
| `net.rtw88_no_deep_sleep`, `net.rtw89_no_sleep`, `net.iwlwifi_uapsd` | ayrı komut [bu sürücülerde] | `--wifi-probe --only ANAHTAR` | yalnız ölçüm | ana oturumda ölçülmez; her değişiklikte Wi-Fi yeniden bağlanır |
| `net.tcp_slow_start_after_idle` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.tcp_mtu_probing` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.netdev_max_backlog` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.tcp_notsent_lowat` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.tcp_fastopen` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.gro_flush_timeout` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.napi_defer_hard_irqs` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.busy_poll` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.busy_read` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.napi_threaded` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.wifi_aql_enable` | hayır | — | — | no calibration phase for this group |
| `net.wifi_aql_threshold` | hayır | — | — | no calibration phase for this group |
| `net.wifi_napi_threaded` | hayır | — | — | no calibration phase for this group |
| `net.mt76_runtime_pm` | hayır | — | yalnız kural | no calibration phase for this group |
| `net.mt76_idle_timeout` | hayır | — | — | no calibration phase for this group |
| `net.mt76_deep_sleep` | hayır | — | yalnız kural | no calibration phase for this group |
| `bt.conn_min_interval` | hayır | — | — | no calibration phase for this group |
| `bt.conn_max_interval` | hayır | — | — | no calibration phase for this group |
| `net.netdev_budget` | hayır | — | — | no calibration phase for this group |
| `net.netdev_budget_usecs` | hayır | — | — | no calibration phase for this group |
| `net.dev_weight` | hayır | — | — | no calibration phase for this group |
| `net.gro_normal_batch` | hayır | — | — | no calibration phase for this group |
| `net.tcp_limit_output_bytes` | hayır | — | — | no calibration phase for this group |
| `net.tcp_autocorking` | hayır | — | — | no calibration phase for this group |
| `net.tcp_pacing_ss_ratio` | hayır | — | — | no calibration phase for this group |
| `net.tcp_pacing_ca_ratio` | hayır | — | — | no calibration phase for this group |
| `net.tcp_ecn` | hayır | — | — | no calibration phase for this group |
| `net.rmem_max` | hayır | — | — | no calibration phase for this group |
| `net.wmem_max` | hayır | — | — | no calibration phase for this group |

## Devices (28)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `pci.aspm` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `pci.aspm_links` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `pci.aspm_nvme1`, `pci.aspm_nvme2`, `pci.aspm_network` | hayır | — | — | `pci.aspm_links` seçiliyse atlanır; `off` bağlantının uykusunu kapatır |
| `nvme1.temp_warn_c`, `nvme2.temp_warn_c` | hayır | — | — | `nvme.temp_warn_c` seçiliyse atlanır |
| `pm.mem_sleep` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `pm.ec_no_wakeup` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `pm.freeze_filesystems` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `pm.disk_events_poll_ms` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `pci.latency_timer` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `snd.hda_power_save` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `snd.hda_power_save_controller` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `usb.autosuspend` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `usb.autosuspend_ms` | evet (yalnız pilde) | dev[power] | ölçüm (joint) |  |
| `net.wol` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `net.eee` | evet (yalnız pilde) | dev[power] | ölçüm (joint) |  |
| `rf.bluetooth` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `rf.wlan` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `rf.wwan` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `gpu.amdgpu_abm` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `disk.apm_0` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `disk.apm_1` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `disk.apm_2` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `disk.apm_3` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.ahci_runtime_timeout` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.ahci_disk_runtime` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.ahci_port_runtime` | evet (yalnız pilde) | dev[power] | ölçüm (joint) |  |
| `gpu.amdgpu_dpm` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `gpu.intel_max_mhz` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `gpu.intel_min_mhz` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `gpu.intel_slpc_profile` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |

## Power (4)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `pm.pci_runtime` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.usb_runtime` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.sata_alpm` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.nvme_latency_us` | evet (yalnız pilde) | dev[power+wake] | kural + ölçüm |  |

## Stability (1)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `mce.check_interval` | hayır | — | — | grup kalibrasyon kapsamı dışında |

## Elle ayarlanan satırlar (223)

`crates/centurion-helpers/src/effects.rs` tablosu. `effects::MEASURED` listesindeki 30 satır dışında kalibrasyon bunları ölçmez. Autotune ölçülmeyenleri araştırılmış tahminle tartar ve eşiği geçeni önerebilir; riskli olanları ve elle değiştirdiklerinizi size bırakır ([AUTOTUNE_ESTIMATES.md](AUTOTUNE_ESTIMATES.md)). Etkiler Linux 7.4 kaynağından ve belgelerinden çıkarılmış **tahmindir, hiçbiri
makinede ölçülmedi**: −3…+3, artı her zaman daha iyi demektir (güç +1 = daha az güç). "Varsayılan" çekirdeğin kendi değeridir; "—" makineye göre değişir. Dosyası olmayan makinede satır
görünmez. Sayfa: hız ve güç üzerinde etkisi olmayanlar ile o sayfadaki bir anahtarın parçaları Sistem araçları'ndadır (34 satır), gerisi Optimize → Tümü'dedir (189 satır).

| Knob | Ad | Sayfa | Varsayılan | Değer → tahmini etki |
|---|---|---|---|---|
| `net.rmem_default` | Varsayılan alım tamponu | Optimize | 212992 | 1048576 → işlem hacmi +1, kararlılık +1, bellek −1; 65536 → bellek +1, işlem hacmi −1, kararlılık −1 |
| `net.wmem_default` | Varsayılan gönderim tamponu | Optimize | 212992 | 1048576 → işlem hacmi +1, bellek −1; 65536 → bellek +1, işlem hacmi −1 |
| `net.optmem_max` | Soket seçenek belleği | Optimize | 131072 | 524288 → işlem hacmi +1, bellek −1; 20480 → bellek +1, işlem hacmi −1 |
| `net.high_order_alloc_disable` | Yalnızca küçük ağ sayfaları | Optimize | 0 | 1 → işlem hacmi −1, bellek +1 |
| `net.mem_pcpu_rsv` | Çekirdek başına ağ belleği payı | Optimize | 256 | 1024 → işlem hacmi +1, bellek −1 |
| `net.netdev_tstamp_prequeue` | Paketleri gelişte damgala | Optimize | 1 | 0 → işlem hacmi +1, gecikme −1 |
| `net.txrehash` | Zaman aşımında yeni yol | Ağ ayarları | 1 | 0 → kararlılık −1 |
| `net.txq_reselection_ms` | Gönderim kuyruğu değiştirme aralığı | Optimize | 1000 | 5000 → kararlılık +1, işlem hacmi −1; 100 → işlem hacmi +1, kararlılık −1; 0 → işlem hacmi −1 |
| `net.qdisc_max_burst` | Kuyruğa girmeyi bekleyen paket | Optimize | 1000 | 4000 → işlem hacmi +1, gecikme −1, bellek −1; 250 → gecikme +1, işlem hacmi −1 |
| `net.udp_rmem_min` | Güvenceli UDP alım tamponu | Ağ ayarları | 4096 | 16384 → kararlılık +1, bellek −1 |
| `net.unix_max_dgram_qlen` | Yerel ileti kuyruğu | Optimize | 10 | 512 → gecikme +1, işlem hacmi +1, bellek −1; 5 → gecikme −1, işlem hacmi −1 |
| `net.bql_limit_max` | Ağ kartında bekleyen bayt | Optimize | 1879048192 | 100000 → gecikme +1, işlem hacmi −1 |
| `net.bridge_nf_iptables` | Köprü trafiğinde güvenlik duvarı | Optimize | 1 | 0 → işlem hacmi +1, güç +1, kararlılık −2 |
| `net.somaxconn` | Kabul kuyruğu sınırı | Ağ ayarları | 4096 | 16384 → kararlılık +1, bellek −1; 1024 → bellek +1, kararlılık −1 |
| `net.tcp_max_syn_backlog` | Yarı açık bağlantı kuyruğu | Ağ ayarları | — | 8192 → kararlılık +1, bellek −1; 256 → bellek +1, kararlılık −1 |
| `net.tcp_synack_retries` | Yeni bağlantıya yanıt denemesi | Ağ ayarları | 5 | 2 → bellek +1, kararlılık −1; 7 → kararlılık +1, bellek −1 |
| `net.tcp_timestamps` | TCP zaman damgaları | Optimize | 1 | 0 → gecikme −1, kararlılık −2 |
| `net.tcp_sack` | Seçmeli onaylar | Optimize | 1 | 0 → işlem hacmi −2, gecikme −2 |
| `net.tcp_dsack` | Yinelenen paket bildirimi | Optimize | 1 | 0 → işlem hacmi −1 |
| `net.tcp_early_retrans` | Son paketin erken yinelenmesi | Optimize | 3 | 0 → gecikme −2 |
| `net.tcp_recovery` | Kayıp algılama kipi | Optimize | 1 | 3 → gecikme +1, işlem hacmi −1; 5 → işlem hacmi +1, gecikme −1 |
| `net.tcp_frto` | Sahte zaman aşımını tanıma | Optimize | 2 | 0 → işlem hacmi −1 |
| `net.tcp_thin_linear_timeouts` | Küçük akışlarda hızlı yineleme | Optimize | 0 | 1 → gecikme +1 |
| `net.tcp_syn_linear_timeouts` | Hızlı bağlantı denemeleri | Optimize | 4 | 6 → gecikme +1; 2 → gecikme −1; 0 → gecikme −1 |
| `net.tcp_syn_retries` | Bağlantı denemesi sayısı | Optimize | 6 | 3 → gecikme +1, kararlılık −1; 8 → kararlılık +1, gecikme −1 |
| `net.tcp_retries2` | Kopan bağlantıya sabır | Optimize | 15 | 8 → gecikme +1, kararlılık −1; 20 → kararlılık +1, gecikme −1 |
| `net.tcp_rto_max_ms` | Yinelemeler arası en uzun bekleme | Optimize | 120000 | 10000 → gecikme +2, güç −1 |
| `net.tcp_reordering` | Başta izin verilen sıra karışması | Optimize | 3 | 10 → işlem hacmi +1, gecikme −1 |
| `net.tcp_max_reordering` | İzin verilen en çok sıra karışması | Optimize | 300 | 1000 → işlem hacmi +1, gecikme −1; 100 → gecikme +1, işlem hacmi −1 |
| `net.tcp_min_rtt_wlen` | En düşük gecikmenin hatırlanması | Optimize | 300 | 60 → gecikme +1, işlem hacmi −1; 600 → işlem hacmi +1, gecikme −1; 0 → işlem hacmi −1, kararlılık −1 |
| `net.tcp_shrink_window` | Pencerenin küçülmesine izin | Ağ ayarları | 0 | 1 → bellek +1, kararlılık −1 |
| `net.tcp_no_metrics_save` | Eski bağlantı hızını unut | Optimize | 0 | 1 → kararlılık +1, işlem hacmi −1 |
| `net.tcp_no_ssthresh_metrics_save` | Eski hız sınırını unut | Optimize | 1 | 0 → işlem hacmi −1 |
| `net.tcp_tw_reuse` | Kapanan portları yeniden kullan | Ağ ayarları | 2 | 1 → bellek +1, kararlılık −1; 0 → kararlılık +1, bellek −1 |
| `net.tcp_retrans_collapse` | Yinelenen paketleri birleştir | Optimize | 1 | 0 → işlem hacmi −1 |
| `net.tcp_fastopen_blackhole_s` | Fast Open sorun molası | Optimize | 0 | 3600 → kararlılık +1, gecikme −1 |
| `net.tcp_ecn_fallback` | ECN olmadan yeniden dene | Ağ ayarları | 1 | 0 → kararlılık −2 |
| `net.tcp_base_mss` | İlk yoklama boyutu | Optimize | 1024 | 1220 → işlem hacmi +1, kararlılık −1; 512 → kararlılık +1, işlem hacmi −1 |
| `net.tcp_probe_interval` | Boyut yoklamaları arası süre | Optimize | 600 | 120 → işlem hacmi +1, kararlılık −1; 3600 → kararlılık +1, işlem hacmi −1 |
| `net.ip_early_demux` | Erken soket bulma | Optimize | 1 | 0 → işlem hacmi −1, güç −1, gecikme −1 |
| `net.tcp_early_demux` | Erken soket bulma · TCP | Optimize | 1 | 0 → işlem hacmi −1, güç −1 |
| `net.udp_early_demux` | Erken soket bulma · UDP | Optimize | 1 | 0 → gecikme −1, güç −1 |
| `net.cubic_hystart` | CUBIC: dikkatli başlangıç | Optimize | 1 | 0 → işlem hacmi +1, gecikme −2 |
| `net.cubic_fast_convergence` | CUBIC: başkalarına yer ver | Optimize | 1 | 0 → işlem hacmi +1, gecikme −1 |
| `net.cubic_tcp_friendliness` | CUBIC: en az klasik hız | Optimize | 1 | 0 → işlem hacmi −1 |
| `conntrack.acct` | Bağlantı başına bayt say | Optimize | 0 | 1 → işlem hacmi −1, bellek −1 |
| `conntrack.timestamp` | Bağlantı zamanlarını kaydet | Optimize | 0 | 1 → işlem hacmi −1, bellek −1 |
| `conntrack.events` | Bağlantı olayları | Optimize | 2 | 0 → işlem hacmi +1, kararlılık −1; 1 → işlem hacmi −1, bellek −1 |
| `conntrack.checksum` | İzlemeden önce paketi doğrula | Optimize | 1 | 0 → işlem hacmi +1, kararlılık −1 |
| `conntrack.tcp_established_s` | Sessiz TCP bağlantısı süresi | Ağ ayarları | 432000 | 86400 → bellek +1, kararlılık −1; 864000 → kararlılık +1, bellek −1 |
| `conntrack.udp_s` | UDP kaydı süresi | Ağ ayarları | 30 | 60 → kararlılık +1, bellek −1; 15 → bellek +1, kararlılık −1 |
| `conntrack.udp_stream_s` | UDP akışı süresi | Ağ ayarları | 120 | 300 → kararlılık +1, bellek −1; 60 → bellek +1, kararlılık −1 |
| `conntrack.max` | En çok izlenen bağlantı | Ağ ayarları | — | 524288 → kararlılık +1, bellek −1; 65536 → bellek +1, kararlılık −1 |
| `net.mac80211_beacon_loss` | İzin verilen kayıp işaret | Optimize | 7 | 15 → kararlılık +1, gecikme −1; 5 → gecikme +1, kararlılık −1 |
| `net.mac80211_probe_wait_ms` | Erişim noktasını bekleme | Optimize | 500 | 1000 → kararlılık +1, gecikme −1; 250 → gecikme +1, kararlılık −1 |
| `net.mac80211_probe_tries` | Bırakmadan önceki denetim | Optimize | 5 | 8 → kararlılık +1, gecikme −1; 3 → gecikme +1, kararlılık −1 |
| `net.rtw88_no_deep_sleep` | Realtek: derin uyku yok (rtw88) | Optimize | 0 | 1 → gecikme +1, kararlılık +1, güç −1 |
| `net.rtw89_no_sleep` | Realtek: düşük güç yok (rtw89) | Optimize | 0 | 1 → gecikme +1, kararlılık +1, güç −1 |
| `net.iwlwifi_uapsd` | Intel: U-APSD güç tasarrufu kapalı | Optimize | 3 | 0 → güç +1, gecikme −1, kararlılık −1 |
| `net.mwifiex_no_amsdu` | Marvell: paket birleştirme yok | Optimize | 0 | 1 → gecikme +1, işlem hacmi −1 |
| `kernel.hung_task_timeout_s` | Takılan görev bildirimi | Çekirdek ayarları | 120 | 300 → güç +1, kararlılık −1; 60 → kararlılık +1, güç −1; 0 → güç +1, kararlılık −2 |
| `kernel.hung_task_check_s` | Takılan görev denetim aralığı | Çekirdek ayarları | 0 | 60 → kararlılık +1, güç −1 |
| `kernel.soft_watchdog` | Yazılım kilitlenme bekçisi | Optimize | 1 | 0 → gecikme +1, güç +1, kararlılık −2 |
| `kernel.task_delayacct` | Görev başına bekleme kaydı | Optimize | 0 | 1 → gecikme −1, işlem hacmi −1 |
| `kernel.bpf_stats` | BPF çalışma süresi sayaçları | Optimize | 0 | 1 → işlem hacmi −1, gecikme −1 |
| `kernel.sched_rt_period_us` | Gerçek zaman dönemi | Optimize | 1000000 | 2000000 → işlem hacmi +1, gecikme −1, kararlılık −1 |
| `kernel.rcu_first_fqs` | RCU: ilk denetim | Optimize | — | 10 → güç +1, gecikme −1, bellek −1; 1 → gecikme +1, bellek +1, güç −1 |
| `kernel.rcu_next_fqs` | RCU: sonraki denetimler | Optimize | — | 10 → güç +1, gecikme −1, bellek −1; 1 → gecikme +1, bellek +1, güç −1 |
| `kernel.rcu_wake_from_gp` | RCU: bekleyeni doğrudan uyandır | Optimize | — | 1 → gecikme +1; 0 → gecikme −1 |
| `wq.cpu_intensive_us` | Uzun çekirdek işleri kenara | Optimize | 10000 | 5000 → gecikme +1, işlem hacmi −1; 30000 → işlem hacmi +1, gecikme −1; 0 → gecikme −1, kararlılık −1 |
| `wq.writeback_nice` | Diske yazmanın önceliği | Optimize | 0 | 5 → gecikme +1, işlem hacmi −1, bellek −1; -5 → işlem hacmi +1, bellek +1, gecikme −1 |
| `wq.writeback_strict` | Yazmayı kendi önbellek grubunda tut | Optimize | 0 | 1 → güç +1, işlem hacmi −1 |
| `sched.feat_rt_push_ipi` | Gerçek zaman: kesmeyle iste | Optimize | — | 1 → gecikme +1, güç −1; 0 → gecikme −1, güç +1 |
| `sched.feat_rt_runtime_share` | Gerçek zaman: süre ödünç al | Optimize | 0 | 1 → gecikme +1, kararlılık −2 |
| `cpu.umwait_c02` | Bekleyen programlar için hafif uyku | Optimize | 1 | 0 → gecikme +1, güç −1 |
| `cpu.umwait_max_time` | En uzun hafif uyku | Optimize | 100000 | 200000 → güç +1, gecikme −1; 50000 → gecikme +1, güç −1; 0 → güç +1, kararlılık −1 |
| `cpu.intel_ee` | Tutumlu turbo | Optimize | — | 1 → güç +1, işlem hacmi −1, gecikme −1; 0 → işlem hacmi +1, gecikme +1, güç −2 |
| `cpu.intel_c1_demotion` | Hafif boşta durumu yeğle | Optimize | — | 1 → gecikme +1, güç −1; 0 → güç +1, gecikme −1 |
| `cpu.acpi_latency_factor` | Boşta kalma eşiği | Optimize | 2 | 4 → gecikme +1, güç −1; 1 → güç +1, gecikme −1 |
| `cpu.ondemand_up_threshold` | ondemand: tam hız için yük | Optimize | — | 60 → gecikme +1, işlem hacmi +1, güç −2; 98 → güç +1, gecikme −1, işlem hacmi −1 |
| `cpu.ondemand_sampling_us` | ondemand: bakma aralığı | Optimize | — | 4000 → gecikme +1, güç −1; 40000 → güç +1, gecikme −1 |
| `cpu.ondemand_down_factor` | ondemand: tam hızda kal | Optimize | 1 | 10 → işlem hacmi +1, gecikme +1, güç −1 |
| `cpu.ondemand_io_busy` | ondemand: disk bekleme yük sayılsın | Optimize | — | 1 → gecikme +1, işlem hacmi +1, güç −1; 0 → güç +1, işlem hacmi −1 |
| `cpu.ondemand_powersave_bias` | ondemand: tasarrufa yaslan | Optimize | 0 | 100 → güç +1, işlem hacmi −1, gecikme −1 |
| `cpu.conservative_up_threshold` | conservative: hızlanma yükü | Optimize | 80 | 60 → gecikme +1, işlem hacmi +1, güç −1; 95 → güç +1, gecikme −1, işlem hacmi −1 |
| `cpu.conservative_down_threshold` | conservative: yavaşlama yükü | Optimize | 20 | 40 → güç +1, gecikme −1; 10 → gecikme +1, güç −1 |
| `cpu.conservative_freq_step` | conservative: basamak boyu | Optimize | 5 | 20 → gecikme +1, işlem hacmi +1, güç −1; 3 → güç +1, gecikme −1 |
| `kvm.halt_poll_ns` | Sanal makineler: uyanık bekle | Optimize | 200000 | 400000 → gecikme +1, güç −1; 50000 → güç +1, gecikme −1; 0 → güç +2, gecikme −1, işlem hacmi −1 |
| `kvm.halt_poll_grow_start` | Sanal makineler: ilk bekleme | Optimize | 10000 | 50000 → gecikme +1, güç −1; 5000 → güç +1, gecikme −1 |
| `kvm.halt_poll_shrink` | Sanal makineler: beklemeyi kısalt | Optimize | 2 | 4 → güç +1, gecikme −1; 0 → güç +1, gecikme −1 |
| `kvm.guest_halt_poll_ns` | Sanal makine içinde: uyanık bekle | Optimize | 200000 | 400000 → gecikme +1, güç −1; 50000 → güç +1, gecikme −1; 0 → güç +1, gecikme −1 |
| `vm.oom_dump_tasks` | Bellek bitince görevleri listele | Optimize | 1 | 0 → gecikme +1, kararlılık −1 |
| `vm.vfs_cache_pressure_denom` | Dosya adı önbelleği ince ölçeği | Optimize | 100 | 1000 → gecikme +1, bellek −2 |
| `vm.nr_overcommit_hugepages` | İstendikçe ek büyük sayfa | Optimize | 0 | 1024 → işlem hacmi +1, bellek −1 |
| `vm.nr_hugepages_1g` | Ayrılmış 1 GB sayfalar | Optimize | 0 | 4 → işlem hacmi +1, bellek −3 |
| `vm.hugetlb_optimize_vmemmap` | Büyük sayfa kayıtlarını küçült | Optimize | 0 | 1 → bellek +1, işlem hacmi −1 |
| `fs.dentry_negative` | Silinen dosya adlarını unut | Optimize | 0 | 1 → bellek +1, işlem hacmi −1 |
| `fs.pipe_user_pages_soft` | Kullanıcı başına boru belleği | Optimize | 16384 | 65536 → işlem hacmi +1, bellek −1; 4096 → bellek +1, işlem hacmi −1; 0 → işlem hacmi +1, kararlılık −1 |
| `fs.pipe_max_size` | En büyük boru | Optimize | 1048576 | 4194304 → işlem hacmi +1, bellek −1 |
| `mm.numa_demotion` | Soğuk sayfaları yavaş belleğe taşı | Optimize | 0 | 1 → işlem hacmi +1, bellek +1, gecikme −1 |
| `mm.weighted_interleave_auto` | Bant genişliğine göre bellek payı | Optimize | 1 | 0 → işlem hacmi −1 |
| `thp.shmem_16k` | Paylaşılan bellekte 16 KB sayfa | Optimize | never | within_size → işlem hacmi +1, bellek −1; advise → işlem hacmi +1 |
| `thp.shmem_32k` | Paylaşılan bellekte 32 KB sayfa | Optimize | never | within_size → işlem hacmi +1, bellek −1; advise → işlem hacmi +1 |
| `thp.shmem_128k` | Paylaşılan bellekte 128 KB sayfa | Optimize | never | within_size → işlem hacmi +1, bellek −1; advise → işlem hacmi +1 |
| `thp.shmem_256k` | Paylaşılan bellekte 256 KB sayfa | Optimize | never | within_size → işlem hacmi +1, bellek −1; advise → işlem hacmi +1 |
| `thp.shmem_512k` | Paylaşılan bellekte 512 KB sayfa | Optimize | never | within_size → işlem hacmi +1, bellek −2; advise → işlem hacmi +1, bellek −1 |
| `thp.shmem_1m` | Paylaşılan bellekte 1 MB sayfa | Optimize | never | within_size → işlem hacmi +1, bellek −2; advise → işlem hacmi +1, bellek −1 |
| `mm.ksm_max_page_sharing` | KSM: sayfa başına ortak | Çekirdek ayarları | 256 | 1024 → bellek +1, gecikme −1; 64 → gecikme +1, bellek −1 |
| `mm.ksm_merge_across_nodes` | KSM: düğümler arası birleştir | Çekirdek ayarları | 1 | 0 → işlem hacmi +1, bellek −1 |
| `mm.ksm_chain_prune_ms` | KSM: temizlik aralığı | Çekirdek ayarları | 2000 | 10000 → güç +1, bellek −1; 500 → bellek +1, güç −1 |
| `mm.ksm_advisor_max_cpu` | KSM danışmanı: en çok işlemci | Çekirdek ayarları | 70 | 20 → güç +1, gecikme +1, bellek −1; 90 → bellek +1, güç −1 |
| `mm.ksm_advisor_target_s` | KSM danışmanı: tarama süresi | Çekirdek ayarları | 200 | 600 → güç +1, bellek −1; 60 → bellek +1, güç −2 |
| `mm.ksm_advisor_min_pages` | KSM danışmanı: en az sayfa | Çekirdek ayarları | 500 | 2000 → bellek +1, güç −1; 100 → güç +1, bellek −1 |
| `mm.ksm_advisor_max_pages` | KSM danışmanı: en çok sayfa | Çekirdek ayarları | 30000 | 60000 → bellek +1, güç −1; 5000 → güç +1, gecikme +1, bellek −1 |
| `damon.reclaim_min_age_us` | Erken geri kazanım: soğuma süresi | Çekirdek ayarları | 120000000 | 600000000 → gecikme +1, bellek −1; 30000000 → bellek +1, gecikme −1 |
| `damon.reclaim_quota_bytes` | Erken geri kazanım: saniyede bayt | Çekirdek ayarları | 134217728 | 536870912 → bellek +1, gecikme −1; 33554432 → gecikme +1, bellek −1; 0 → bellek +1, gecikme −2 |
| `damon.reclaim_quota_ms` | Erken geri kazanım: saniyede süre | Çekirdek ayarları | 10 | 50 → bellek +1, güç −1, gecikme −1; 5 → güç +1, bellek −1; 0 → bellek +1, güç −2, gecikme −1 |
| `damon.reclaim_skip_anon` | Erken geri kazanım: yalnızca dosya | Çekirdek ayarları | 0 | 1 → gecikme +1, bellek −1 |
| `damon.reclaim_start_free` | Erken geri kazanım: başlama eşiği | Çekirdek ayarları | 400 | 500 → bellek +1, gecikme −1, güç −1; 250 → gecikme +1, güç +1, bellek −1 |
| `mm.damon_lru_sort` | Belleği kullanıma göre sırala | Çekirdek ayarları | 0 | 1 → işlem hacmi +1, gecikme +1, güç −1 |
| `damon.lru_hot_permille` | Bellek sıralama: sıcak eşiği | Çekirdek ayarları | 500 | 700 → bellek +1, gecikme −1; 200 → gecikme +1, bellek −1 |
| `damon.lru_cold_age_us` | Bellek sıralama: soğuma süresi | Çekirdek ayarları | 120000000 | 600000000 → gecikme +1, bellek −1; 30000000 → bellek +1, gecikme −1 |
| `damon.lru_quota_ms` | Bellek sıralama: saniyede süre | Çekirdek ayarları | 10 | 50 → işlem hacmi +1, güç −1; 5 → güç +1, işlem hacmi −1; 0 → güç −2, gecikme −1 |
| `zram.writeback_batch` | zram: tek seferde yazılan sayfa | Optimize | 32 | 128 → işlem hacmi +1, bellek −1; 8 → bellek +1, işlem hacmi −1 |
| `zram.writeback_limit_on` | zram: diske yazmayı sınırla | Çekirdek ayarları | 0 | 1 → depolama +2, bellek −1 |
| `disk.bdi_strict_limit` | Disk başına anında kirli sınır | Optimize | 0 | 1 → gecikme +1, bellek +1, işlem hacmi −1 |
| `disk.bdi_max_ratio` | Disk başına en çok kirli veri | Optimize | 100 | 25 → gecikme +1, bellek +1, işlem hacmi −1 |
| `disk.dl_front_merges` | mq-deadline: öne ekle | Optimize | 1 | 0 → gecikme +1, işlem hacmi −1 |
| `disk.dl_prio_aging_ms` | mq-deadline: düşük önceliğin sabrı | Optimize | 10000 | 2000 → kararlılık +1, gecikme −1; 30000 → gecikme +1, kararlılık −1 |
| `disk.bfq_back_seek_max` | BFQ: en büyük geri adım | Optimize | 16384 | 65536 → işlem hacmi +1, gecikme −1; 0 → gecikme +1, işlem hacmi −1 |
| `disk.bfq_back_seek_penalty` | BFQ: geri adımın bedeli | Optimize | 2 | 1 → işlem hacmi +1, gecikme −1; 4 → gecikme +1, işlem hacmi −1 |
| `disk.bfq_fifo_sync_ms` | BFQ: okumanın en uzun beklemesi | Optimize | 125 | 60 → gecikme +1, işlem hacmi −1; 250 → işlem hacmi +1, gecikme −1 |
| `disk.bfq_fifo_async_ms` | BFQ: yazmanın en uzun beklemesi | Optimize | 250 | 1000 → gecikme +1, bellek −1; 125 → bellek +1, gecikme −1 |
| `disk.bfq_timeout_sync_ms` | BFQ: en uzun sıra | Optimize | — | 60 → gecikme +1, işlem hacmi −1; 250 → işlem hacmi +1, gecikme −1 |
| `disk.bfq_max_budget` | BFQ: sıra başına veri | Optimize | 0 | 32768 → işlem hacmi +1, gecikme −1; 4096 → gecikme +1, işlem hacmi −1 |
| `disk.bfq_strict` | BFQ: kesin paylar | Optimize | 0 | 1 → gecikme +1, işlem hacmi −3 |
| `disk.iostats_passthrough` | Doğrudan komutları da say | Optimize | 0 | 1 → işlem hacmi −1 |
| `disk.sata_queue_depth` | SATA ve SCSI kuyruk derinliği | Optimize | — | 8 → gecikme +1, işlem hacmi −1; 1 → kararlılık +1, işlem hacmi −2, gecikme −1 |
| `disk.sata_ramp_up_ms` | Kuyruğun toparlanma süresi | Optimize | 120000 | 30000 → işlem hacmi +1, kararlılık −1; 300000 → kararlılık +1, işlem hacmi −1 |
| `disk.scsi_eh_timeout_s` | Her onarım adımında bekleme | Optimize | 10 | 5 → gecikme +1, kararlılık −1; 30 → kararlılık +1, gecikme −1 |
| `disk.sata_ncq_prio` | SATA öncelikli komutlar | Optimize | 0 | 1 → gecikme +1, işlem hacmi −1 |
| `disk.sata_devslp_ms` | SATA derin uykuya geçiş | Optimize | 1000 | 200 → güç +1, gecikme −1; 5000 → gecikme +1, güç −1 |
| `nvme.apst_primary_ms` | NVMe hafif uykuya geçiş | Optimize | 100 | 50 → güç +1, gecikme −1; 500 → gecikme +1, güç −1 |
| `nvme.apst_primary_tol_us` | NVMe hafif uyku: uyanma sınırı | Optimize | 15000 | 5000 → gecikme +1, güç −1; 30000 → güç +1, gecikme −1; 0 → gecikme +1, güç −2 |
| `nvme.apst_secondary_ms` | NVMe derin uykuya geçiş | Optimize | 2000 | 500 → güç +1, gecikme −1; 10000 → gecikme +1, güç −1 |
| `nvme.apst_secondary_tol_us` | NVMe derin uyku: uyanma sınırı | Optimize | 100000 | 25000 → gecikme +1, güç −1; 0 → gecikme +1, kararlılık +1, güç −2 |
| `nvme.poll_queues` | NVMe yoklama kuyrukları | Optimize | 0 | 2 → gecikme +2, güç −1 |
| `nvme.write_queues` | Yalnızca yazma için NVMe kuyrukları | Optimize | 0 | 4 → gecikme +1, işlem hacmi −1 |
| `nvme.sgl_threshold` | NVMe dağınık liste eşiği | Optimize | 32768 | 8192 → işlem hacmi +1, kararlılık −1; 0 → işlem hacmi −1, kararlılık +1 |
| `nvme.iopolicy` | NVMe yol seçimi | Optimize | numa | round-robin → işlem hacmi +1, gecikme −1; queue-depth → işlem hacmi +1, gecikme +1 |
| `raid.stripe_cache` | RAID 5/6 şerit önbelleği | Optimize | 256 | 4096 → işlem hacmi +2, bellek −1; 128 → bellek +1, işlem hacmi −1 |
| `raid.group_threads` | RAID 5/6 iş parçacıkları | Optimize | 0 | 4 → işlem hacmi +2, güç −1 |
| `raid.preread_bypass` | RAID 5/6: önce tam şeritler | Optimize | 1 | 8 → işlem hacmi +1, gecikme −1; 0 → işlem hacmi +1, gecikme −1 |
| `raid.skip_copy` | RAID 5/6: kopyalamadan yaz | Optimize | 0 | 1 → işlem hacmi +1, güç +1, kararlılık −1 |
| `raid.sync_min_kbps` | RAID onarımı: en az hız | Optimize | 1000 | 50000 → kararlılık +1, gecikme −1, işlem hacmi −1 |
| `raid.sync_max_kbps` | RAID onarımı: en çok hız | Optimize | 200000 | 1000000 → kararlılık +1, gecikme −1; 50000 → gecikme +1, kararlılık −1 |
| `crypt.max_read` | Şifreleme: en büyük okuma | Optimize | 0 | 1048576 → işlem hacmi +1, gecikme −1; 65536 → gecikme +1, işlem hacmi −1 |
| `crypt.max_write` | Şifreleme: en büyük yazma | Optimize | 0 | 1048576 → işlem hacmi +1, gecikme −1; 65536 → gecikme +1, işlem hacmi −1 |
| `fs.ext4_inode_readahead` | ext4: önden okunan dosya kaydı | Optimize | 32 | 128 → işlem hacmi +1, bellek −1; 8 → bellek +1, işlem hacmi −1; 0 → işlem hacmi −2, bellek +1 |
| `fs.ext4_stream_req` | ext4: küçük dosya sınırı | Optimize | 16 | 64 → işlem hacmi +1, depolama −1; 4 → depolama +1, işlem hacmi −1 |
| `fs.ext4_group_prealloc` | ext4: küçük dosyalara ayrılan yer | Optimize | 512 | 2048 → işlem hacmi +1, depolama −1; 128 → depolama +1, işlem hacmi −1 |
| `fs.ext4_max_to_scan` | ext4: en uzun yer araması | Optimize | 200 | 50 → gecikme +1, işlem hacmi −1; 1000 → işlem hacmi +1, gecikme −1 |
| `fs.ext4_min_to_scan` | ext4: en kısa yer araması | Optimize | 10 | 50 → işlem hacmi +1, gecikme −1; 2 → gecikme +1, işlem hacmi −1 |
| `fs.ext4_linear_groups` | ext4: sırayla aranan grup | Optimize | 4 | 16 → işlem hacmi +1, gecikme −1; 0 → gecikme +1, işlem hacmi −1 |
| `fs.ext4_prefetch` | ext4: önden okunan boş alan haritası | Optimize | — | 128 → gecikme +1, bellek −1; 0 → gecikme −1 |
| `fs.ext4_zeroout_kb` | ext4: boşlukları sıfırla doldur | Optimize | 32 | 128 → işlem hacmi +1, depolama −1, gecikme −1; 0 → depolama +1, işlem hacmi −1 |
| `fs.ext4_sb_update_s` | ext4: istatistik yazma aralığı | Optimize | 3600 | 86400 → depolama +1, güç +1 |
| `fs.xfs_syncd_cs` | XFS: üst veri yazma aralığı | Optimize | 3000 | 12000 → güç +1, depolama +1, kararlılık −1; 1000 → kararlılık +1, güç −1 |
| `fs.xfs_prealloc_s` | XFS: yedek yeri tut | Optimize | 300 | 1800 → işlem hacmi +1; 60 → işlem hacmi −1 |
| `fs.btrfs_reclaim_pct` | btrfs: yarı boş alanları topla | Depolama ayarları | 0 | 30 → kararlılık +1, depolama −2, güç −1 |
| `fs.btrfs_dynamic_reclaim` | btrfs: gerekince topla | Depolama ayarları | 0 | 1 → kararlılık +2, depolama −1 |
| `fs.btrfs_periodic_reclaim` | btrfs: düzenli topla | Depolama ayarları | 0 | 1 → gecikme +1, depolama −1 |
| `fs.btrfs_read_policy` | btrfs: hangi kopya okunur | Optimize | pid | round-robin → işlem hacmi +1, gecikme −1 |
| `fs.btrfs_scrub_max` | btrfs: denetim hız sınırı | Optimize | 0 | 209715200 → gecikme +1, kararlılık −1 |
| `fs.f2fs_ram_thresh` | F2FS: kayıtlar için bellek | Optimize | 1 | 4 → gecikme +1, işlem hacmi +1, bellek −1 |
| `fs.f2fs_dirty_nats` | F2FS: yazılmamış blok kaydı | Optimize | 10 | 20 → depolama +1, işlem hacmi +1, kararlılık −1; 5 → kararlılık +1, depolama −1 |
| `fs.f2fs_min_fsync` | F2FS: küçük kayıt yerinde | Optimize | 8 | 32 → gecikme +1, işlem hacmi −1; 2 → işlem hacmi +1, gecikme −1 |
| `fs.f2fs_victim_search` | F2FS: temizlik öncesi arama | Optimize | 4096 | 16384 → depolama +1, gecikme −1; 1024 → gecikme +1, depolama −1 |
| `fs.f2fs_idle_s` | F2FS: boşta sayılma süresi | Optimize | 5 | 15 → gecikme +1, kararlılık −1; 2 → kararlılık +1, gecikme −1 |
| `fs.f2fs_no_gc_sleep_ms` | F2FS: temizken dinlenme | Optimize | 300000 | 900000 → güç +1, kararlılık −1; 60000 → kararlılık +1, güç −1 |
| `fs.f2fs_discard_batch` | F2FS: tur başına discard | Optimize | 8 | 32 → işlem hacmi +1, gecikme −1; 4 → gecikme +1, işlem hacmi −1 |
| `fs.f2fs_discard_gran` | F2FS: en küçük discard | Optimize | 16 | 64 → gecikme +1, depolama −1; 1 → depolama +1, gecikme −1 |
| `fs.f2fs_discard_io_aware` | F2FS: yalnızca sakinken discard | Optimize | 1 | 0 → gecikme −1, depolama +1 |
| `fs.f2fs_discard_min_ms` | F2FS: en kısa discard arası | Optimize | 50 | 200 → gecikme +1, depolama −1; 20 → depolama +1, gecikme −1 |
| `fs.f2fs_discard_mid_ms` | F2FS: yoğunken ara | Optimize | 500 | 2000 → gecikme +1, güç +1, depolama −1; 200 → depolama +1, gecikme −1 |
| `fs.f2fs_discard_max_ms` | F2FS: en uzun discard arası | Optimize | 60000 | 300000 → güç +1, depolama −1; 20000 → depolama +1, güç −1 |
| `fs.f2fs_discard_urgent` | F2FS: dolunca acele et | Optimize | 80 | 90 → gecikme +1, depolama −1; 60 → depolama +1, gecikme −1 |
| `fs.f2fs_umount_discard_s` | F2FS: kapanışta discard | Optimize | 5 | 1 → gecikme +1, depolama −1; 15 → depolama +1, gecikme −1 |
| `fs.f2fs_seq_ra` | F2FS: ardışık dosyada önden okuma | Optimize | 2 | 8 → işlem hacmi +1, bellek −1 |
| `fs.f2fs_wb_dirty` | F2FS: üst veri yazma eşiği | Optimize | 8192 | 32768 → işlem hacmi +1, kararlılık −1, bellek −1; 2048 → kararlılık +1, bellek +1, işlem hacmi −1; 0 → kararlılık −1, bellek −1 |
| `fuse.max_bgreq` | FUSE: arka plan istekleri | Optimize | — | 4096 → işlem hacmi +1, bellek −1; 64 → bellek +1, işlem hacmi −1 |
| `fuse.congestion` | FUSE: yavaşlama eşiği | Optimize | — | 3072 → işlem hacmi +1, bellek −1; 48 → gecikme +1, bellek +1, işlem hacmi −1 |
| `fuse.uring` | FUSE: io_uring bağlantısı | Optimize | 0 | 1 → işlem hacmi +1, gecikme +1, kararlılık −1 |
| `smb.dir_cache_s` | SMB: klasör listesi önbelleği | Optimize | 30 | 120 → gecikme +1, bellek −1; 10 → bellek +1, gecikme −1; 0 → bellek +1, gecikme −2 |
| `smb.oplocks` | SMB: açık dosyaları önbellekle | Optimize | 1 | 0 → işlem hacmi −2, gecikme −2, kararlılık +1 |
| `nfs.congestion_kb` | NFS: yoldaki veri | Optimize | — | 262144 → işlem hacmi +1, bellek −1, gecikme −1; 32768 → gecikme +1, işlem hacmi −1 |
| `nfs.max_slots` | NFS 4: aynı anda istek | Optimize | 64 | 180 → işlem hacmi +1, bellek −1; 16 → bellek +1, işlem hacmi −1 |
| `nfs.delegations` | NFS 4: yerelde tutulan dosya | Optimize | 5000 | 20000 → gecikme +1, işlem hacmi +1, bellek −1; 1000 → bellek +1, gecikme −1 |
| `sunrpc.tcp_max_slots` | NFS 3: aynı anda istek | Optimize | 65536 | 128 → gecikme +1, kararlılık +1, işlem hacmi −1 |
| `usb.lpm_u1_u2` | USB 3 bağlantı uykusu | Optimize | u1_u2 | u1 → gecikme +1, güç −1; 0 → gecikme +1, kararlılık +1, güç −1 |
| `usb.mouse_poll_ms` | Fare yoklama aralığı | Optimize | 0 | 1 → gecikme +1, güç −1; 8 → güç +1, gecikme −1 |
| `usb.joystick_poll_ms` | Oyun kolu yoklama aralığı | Optimize | 0 | 1 → gecikme +1, güç −1; 8 → güç +1, gecikme −1 |
| `usb.keyboard_poll_ms` | Klavye yoklama aralığı | Optimize | 0 | 1 → gecikme +1, güç −1; 8 → güç +1, gecikme −1 |
| `usb.usbfs_memory_mb` | USB programları için bellek | Optimize | 16 | 256 → işlem hacmi +1, kararlılık +1, bellek −1; 0 → işlem hacmi +1, kararlılık −1 |
| `usb.storage_delay_s` | USB diskin hazırlanma süresi | Optimize | 1 | 5 → kararlılık +1, gecikme −1; 0 → gecikme +1, kararlılık −1 |
| `pci.clkpm` | PCIe saat uykusu | Optimize | — | 0 → gecikme +1, kararlılık +1, güç −1 |
| `gpu.vblank_off_ms` | Ekran kesmesi süresi | Optimize | 5000 | 1000 → güç +1; 0 → gecikme +1, güç −1 |
| `gpu.output_poll` | 10 saniyede bir ekran ara | Optimize | 1 | 0 → gecikme +1, güç +1, kararlılık −1 |
| `gpu.i915_heartbeat_ms` | Intel grafik: sağlık denetimi | Optimize | 2500 | 10000 → işlem hacmi +1, kararlılık −1; 0 → işlem hacmi +1, kararlılık −2 |
| `gpu.i915_preempt_ms` | Intel grafik: yol verme süresi | Optimize | 640 | 7500 → kararlılık +1, gecikme −1; 200 → gecikme +1, kararlılık −1; 0 → gecikme −2 |
| `gpu.i915_timeslice_ms` | Intel grafik: sıra süresi | Optimize | 1 | 5 → işlem hacmi +1, gecikme −1; 0 → işlem hacmi +1, gecikme −2 |
| `gpu.i915_busywait_ns` | Intel grafik: uyanık bekle | Optimize | 8000 | 50000 → gecikme +1, güç −1; 0 → güç +1, gecikme −1 |
| `gpu.i915_ignore_eff` | Intel grafik: verimli hızın altı | Optimize | 0 | 1 → güç +1, gecikme −1, işlem hacmi −1 |
| `gpu.i915_boost_mhz` | Intel grafik: hızlandırma hızı | Optimize | — | 800 → güç +1, gecikme −2 |
| `gpu.xe_timeslice_us` | Intel grafik (xe): sıra süresi | Optimize | 1000 | 5000 → işlem hacmi +1, gecikme −1; 500 → gecikme +1, işlem hacmi −1 |
| `gpu.xe_preempt_us` | Intel grafik (xe): yol verme süresi | Optimize | 640000 | 5000000 → kararlılık +1, gecikme −1; 200000 → gecikme +1, kararlılık −1 |
| `gpu.xe_d3cold_mb` | Intel ekran kartı: tam kapanma | Optimize | 300 | 100 → gecikme +1, güç −1; 0 → gecikme +1, güç −2 |
| `gpu.amd_smartshift` | AMD SmartShift: güç kime | Optimize | 0 | 50 → işlem hacmi +1, gecikme −1; -50 → gecikme +1, işlem hacmi −1 |
| `gpu.amdgpu_moverate` | AMD grafik: bellek taşıma sınırı | Optimize | -1 | 64 → işlem hacmi +1, gecikme −1 |
| `bat.cache_ms` | Pil okumasının saklanması | Optimize | 1000 | 10000 → güç +1, gecikme +1; 0 → güç −1, gecikme −1 |
| `amd.pmf_metrics_ms` | AMD platform: örnekleme aralığı | Optimize | 1000 | 5000 → güç +1, gecikme −1; 500 → gecikme +1, güç −1 |
| `amd.pmf_actions_ms` | AMD Smart PC: karar aralığı | Optimize | 1000 | 5000 → güç +1, gecikme −1; 500 → gecikme +1, güç −1 |
| `snd.acp_power_gating` | AMD mikrofon: boştayken kapat | Optimize | 0 | 1 → güç +1, gecikme −1 |

## Araştırılmış etkiler (156)

`crates/centurion-helpers/src/effects_tuned.rs` tablosu: kalibrasyonun ölçebildiği satırlar ve yalnızca ağırlık grafiğinde görünecek olanlar. Değerler belgelerden ve yayımlanmış testlerden
çıkarılmış **tahmindir, hiçbiri bu makinede ölçülmedi**; gerçek ölçüm varsa o geçerlidir. Kaynak yönü destekler, büyüklük (−3…+3) yorumdur. Artı her zaman daha iyidir. Bu satırlar
kalibrasyondan çıkarılmaz. "Belge" = belge veya kaynak kod, "yayın" = yayımlanmış ölçüm. Birden çok adı olan satırlar aynı kaydı paylaşır. `cpu.min_freq` kaydı yalnız AMD içindir. Varsayılanı
"—" olan satırda etki, makinenin açılıştaki değerine göre okunmalıdır. `sched.preempt` için `none` ve `voluntary` yalnız çekirdek sunuyorsa görünür; x86 için Linux 7.3 yalnız `full` ve `lazy` kabul eder. `vm.laptop_mode` Linux 7.0'dan beri etkisizdir.

| Knob | Varsayılan | Değer → tahmini etki | Dayanak |
|---|---|---|---|
| `cpu.governor`, `cpu.governor_ccd0`, `cpu.governor_ccd1` | — | performance → gecikme +1, işlem hacmi +1, güç −2 | [belge](https://docs.kernel.org/admin-guide/pm/cpufreq.html) |
| `cpu.epp`, `cpu.epp_ccd0`, `cpu.epp_ccd1` | — | performance → gecikme +1, işlem hacmi +1, güç −2; balance_power → gecikme −1, işlem hacmi −1, güç +1; power → gecikme −2, işlem hacmi −2, güç +2 | [belge](https://docs.kernel.org/admin-guide/pm/amd-pstate.html) |
| `cpu.epp_pcore`, `cpu.epp_ecore` | — | performance → gecikme +1, işlem hacmi +1, güç −2; balance_power → gecikme −1, işlem hacmi −1, güç +1; power → gecikme −2, işlem hacmi −2, güç +2 | [belge](https://docs.kernel.org/admin-guide/pm/intel_pstate.html) |
| `cpu.epp_boost` | 0 | 1 → gecikme +2, güç −1 | [yayın](https://lkml.iu.edu/2607.3/07278.html) |
| `cpu.boost`, `cpu.boost_ccd0`, `cpu.boost_ccd1` | 1 | 0 → gecikme −1, işlem hacmi −2, güç +2 | [belge](https://docs.kernel.org/admin-guide/pm/cpufreq.html) |
| `cpu.min_freq` | lowest_nonlinear | cpuinfo_min → işlem hacmi −1 | [yayın](https://patchew.org/linux/20241017053927.25285-1-Dhananjay.Ugwekar@amd.com) |
| `cpu.max_freq_ccd0`, `cpu.max_freq_ccd1`, `cpu.max_freq_pcore`, `cpu.max_freq_ecore` | — | 3000000 → gecikme −1, işlem hacmi −2, güç +2 | [belge](https://docs.kernel.org/admin-guide/pm/cpufreq.html) |
| `cpu.hwp_dynamic_boost` | 0 | 1 → gecikme +1, güç −1 | [belge](https://docs.kernel.org/admin-guide/pm/intel_pstate.html) |
| `cpu.max_perf_pct` | 100 | 80 → gecikme −1, işlem hacmi −2, güç +2 | [belge](https://docs.kernel.org/admin-guide/pm/intel_pstate.html) |
| `cpu.min_perf_pct` | — | 50 → gecikme +1, güç −2 | [belge](https://docs.kernel.org/admin-guide/pm/intel_pstate.html) |
| `cpu.epb` | 6 | 0 → gecikme +1, işlem hacmi +1, güç −2; 15 → gecikme −1, işlem hacmi −2, güç +2 | [belge](https://docs.kernel.org/admin-guide/pm/intel_epb.html) |
| `cpu.uncore_max_khz` | — | 2000000 → gecikme −1, işlem hacmi −1, güç +1 | [belge](https://docs.kernel.org/admin-guide/pm/intel_uncore_frequency_scaling.html) |
| `cpu.uncore_min_khz` | — | 2000000 → gecikme +1, güç −1 | [belge](https://docs.kernel.org/admin-guide/pm/intel_uncore_frequency_scaling.html) |
| `cpu.rapl_pl1` | — | 35 → işlem hacmi −1, güç +2; 120 → işlem hacmi +1, güç −2 | [yayın](https://arxiv.org/html/2506.16046v1) |
| `cpu.rapl_pl2` | — | 65 → işlem hacmi −1, güç +1; 160 → işlem hacmi +1, güç −1 | [yayın](https://arxiv.org/html/2506.16046v1) |
| `cpu.tcc_offset` | — | 10 → işlem hacmi −1, güç +1 | [belge](https://docs.kernel.org/driver-api/thermal/intel_dptf.html) |
| `cpu.cstate_max` | all | 1 → gecikme +2, güç −2; 2 → gecikme +1, güç −1 | [belge](https://docs.kernel.org/admin-guide/pm/cpuidle.html) |
| `cpu.wake_latency_us`, `cpu.wake_latency_ccd0`, `cpu.wake_latency_ccd1` | 0 | 20 → gecikme +1, güç −2 | [belge](https://docs.kernel.org/admin-guide/pm/cpuidle.html) |
| `cpu.schedutil_rate_limit_us` | — | 10000 → gecikme −1, işlem hacmi +1; 500 → gecikme +1, işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/pm/cpufreq.html) |
| `cpu.smt` | on | off → işlem hacmi −2 | [yayın](https://www.tomshardware.com/pc-components/cpus/zen-4-smt-focused-testing-suggests-intel-made-a-mistake-ditching-hyper-threading-on-lunar-lake) |
| `thp.enabled` | always | madvise → işlem hacmi −1, bellek +2; never → işlem hacmi −2, bellek +2 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.shmem_enabled` | never | advise → işlem hacmi +1; within_size → işlem hacmi +1, bellek −1; always → işlem hacmi +1, bellek −2 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.defrag` | madvise | always → gecikme −2, işlem hacmi +1; defer → gecikme +1, işlem hacmi −1; defer+madvise → işlem hacmi +1; never → gecikme +1, işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.khugepaged_defrag` | 1 | 0 → gecikme +1, işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.mthp_16k`, `thp.mthp_32k`, `thp.mthp_64k`, `thp.mthp_128k`, `thp.mthp_256k` | never | madvise → işlem hacmi +1; always → işlem hacmi +1, bellek −1 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.mthp_512k`, `thp.mthp_1m` | never | madvise → işlem hacmi +1; always → işlem hacmi +1, bellek −2 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.mthp_shmem_64k` | never | advise → işlem hacmi +1; within_size → işlem hacmi +1, bellek −1; always → işlem hacmi +1, bellek −2 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.khp_max_ptes_none` | 511 | 64 → işlem hacmi −1, bellek +2 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.khp_pages_to_scan` | 4096 | 16384 → işlem hacmi +1, güç −1; 1024 → işlem hacmi −1, güç +1 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.khp_scan_sleep_ms` | 10000 | 60000 → işlem hacmi −1, güç +1; 1000 → işlem hacmi +1, güç −1 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.khp_max_ptes_swap` | 64 | 0 → işlem hacmi −1, bellek +1, depolama +1; 256 → işlem hacmi +1, bellek −1, depolama −1 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.khp_max_ptes_shared` | 256 | 0 → işlem hacmi −1, bellek +1 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `thp.use_zero_page`, `thp.shrink_underused` | 1 | 0 → bellek −1 | [belge](https://docs.kernel.org/admin-guide/mm/transhuge.html) |
| `mm.lru_gen` | 7 | 0 → işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/mm/multigen_lru.html) |
| `mm.lru_gen_min_ttl` | 0 | 1000 → gecikme +2, kararlılık −1 | [belge](https://docs.kernel.org/admin-guide/mm/multigen_lru.html) |
| `mm.ksm_run` | 0 | 1 → işlem hacmi −1, güç −1, bellek +2 | [belge](https://docs.kernel.org/admin-guide/mm/ksm.html) |
| `vm.compact_unevictable_allowed` | 1 | 0 → gecikme +1, işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.max_map_count` | 65530 | 1048576 → kararlılık +1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.compaction_proactiveness` | 20 | 0 → gecikme +1, işlem hacmi −1, güç +1; 60 → gecikme −1, işlem hacmi +1, güç −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.watermark_boost_factor` | 15000 | 0 → işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.watermark_scale_factor` | 10 | 125 → gecikme +1, bellek −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.min_free_kbytes` | — | 262144 → bellek −1, kararlılık +1; 16384 → bellek +1, kararlılık −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.page_cluster` | 3 | 0 → gecikme +1, işlem hacmi −1; 5 → gecikme −1, işlem hacmi +1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.dirty_background_ratio` | 10 | 5 → gecikme +1, işlem hacmi −1; 20 → gecikme −1, işlem hacmi +1 | [belge](https://documentation.suse.com/sles/15-SP6/html/SLES-all/cha-tuning-memory.html) |
| `vm.dirty_ratio` | 20 | 10 → gecikme +1, işlem hacmi −1; 40 → gecikme −1, işlem hacmi +1 | [belge](https://documentation.suse.com/sles/15-SP6/html/SLES-all/cha-tuning-memory.html) |
| `vm.dirty_background_bytes` | — | 67108864 → gecikme +1, işlem hacmi −1; 1073741824 → gecikme −1, işlem hacmi +1 | [belge](https://documentation.suse.com/sles/15-SP6/html/SLES-all/cha-tuning-memory.html) |
| `vm.dirty_bytes` | — | 268435456 → gecikme +1, işlem hacmi −1; 4294967296 → gecikme −1, işlem hacmi +1 | [belge](https://documentation.suse.com/sles/15-SP6/html/SLES-all/cha-tuning-memory.html) |
| `vm.dirty_writeback_centisecs` | 500 | 1500 → güç +1, kararlılık −1; 100 → güç −1, kararlılık +1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.dirty_expire_centisecs` | 3000 | 6000 → gecikme −1, işlem hacmi +1, kararlılık −1; 1000 → gecikme +1, işlem hacmi −1, kararlılık +1 | [belge](https://documentation.suse.com/sles/15-SP6/html/SLES-all/cha-tuning-memory.html) |
| `vm.vfs_cache_pressure` | 100 | 50 → gecikme +1, bellek −1; 200 → gecikme −1, işlem hacmi −1, bellek +1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `vm.defrag_mode` | 0 | 1 → işlem hacmi +1 | [belge](https://docs.kernel.org/admin-guide/sysctl/vm.html) |
| `zswap.enabled` | 0 | 1 → gecikme +1, güç −1, depolama +1 | [belge](https://docs.kernel.org/admin-guide/mm/zswap.html) |
| `zswap.compressor` | lzo | lz4 → gecikme +1; zstd → gecikme −1, bellek +1 | [yayın](https://lwn.net/Articles/751795/) |
| `zswap.max_pool_percent` | 20 | 40 → bellek −1, depolama +1; 10 → bellek +1, depolama −1 | [belge](https://docs.kernel.org/admin-guide/mm/zswap.html) |
| `zswap.shrinker_enabled` | 0 | 1 → bellek +1, depolama −1 | [belge](https://docs.kernel.org/admin-guide/mm/zswap.html) |
| `zswap.accept_threshold` | 90 | 100 → işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/mm/zswap.html) |
| `zram.1_mem_limit_bytes`, `zram.2_mem_limit_bytes` | 0 | 4294967296 → bellek +1, kararlılık −1 | [belge](https://docs.kernel.org/admin-guide/blockdev/zram.html) |
| `mm.fault_around_bytes` | 65536 | 4096 → işlem hacmi −1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/mm/memory.c) |
| `sched.ext_mode` | auto | gaming → gecikme +1, işlem hacmi −1; lowlatency → gecikme +1, işlem hacmi −1; powersave → gecikme −1, işlem hacmi −1, güç +1; server → gecikme −1, işlem hacmi +1 | [belge](https://wiki.cachyos.org/configuration/sched-ext/) |
| `kernel.split_lock_mitigate` | 1 | 0 → gecikme +1, işlem hacmi +1, kararlılık −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/kernel.html) |
| `kernel.watchdog` | 1 | 0 → gecikme +1, güç +1, kararlılık −2 | [belge](https://docs.kernel.org/admin-guide/sysctl/kernel.html) |
| `kernel.nmi_watchdog` | 1 | 0 → güç +1, kararlılık −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/kernel.html) |
| `kernel.rcu_expedited` | 0 | 1 → gecikme −1, güç −1 | [belge](https://docs.kernel.org/admin-guide/kernel-parameters.html) |
| `kernel.rcu_normal` | 0 | 1 → gecikme +1, güç +1 | [belge](https://docs.kernel.org/admin-guide/kernel-parameters.html) |
| `kernel.timer_migration` | 1 | 0 → güç −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/kernel.html) |
| `kernel.sched_autogroup` | — | 1 → gecikme +1; 0 → gecikme −1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/init/Kconfig) |
| `kernel.cfs_bandwidth_slice_us` | 5000 | 10000 → gecikme −1, işlem hacmi +1; 1000 → gecikme +1, işlem hacmi −1 | [belge](https://docs.kernel.org/scheduler/sched-bwc.html) |
| `kernel.sched_util_clamp_min_rt_default` | 1024 | 256 → gecikme −1, güç +1 | [belge](https://docs.kernel.org/scheduler/sched-util-clamp.html) |
| `kernel.sched_energy_aware` | 1 | 0 → güç −1 | [belge](https://docs.kernel.org/scheduler/sched-energy.html) |
| `kernel.sched_schedstats` | 0 | 1 → işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/sysctl/kernel.html) |
| `sched.itmt` | 1 | 0 → işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/pm/amd-pstate.html) |
| `sched.preempt` | lazy | none → gecikme −2, işlem hacmi +1; voluntary → gecikme −1, işlem hacmi +1; full → gecikme +1, işlem hacmi −1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/Kconfig.preempt) |
| `sched.base_slice_ns` | — | 1000000 → gecikme +1, işlem hacmi −1; 6000000 → gecikme −1, işlem hacmi +1 | [belge](https://docs.kernel.org/scheduler/sched-design-CFS.html) |
| `sched.min_base_slice_ns` | 2000000 | 1000000 → gecikme +1, işlem hacmi −1; 4000000 → gecikme −1, işlem hacmi +1 | [belge](https://docs.kernel.org/scheduler/sched-design-CFS.html) |
| `sched.nr_migrate` | 32 | 128 → gecikme −1, işlem hacmi +1; 8 → gecikme +1, işlem hacmi −1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/core.c) |
| `sched.llc_balance` | 1 | 0 → işlem hacmi −1 | [yayın](https://www.phoronix.com/review/cache-aware-scheduling-amd-turin/4) |
| `sched.llc_aggr_tolerance` | 1 | 0 → işlem hacmi −1 | [belge](https://lkml.iu.edu/2512.3/05189.html) |
| `sched.feat_run_to_parity` | 1 | 0 → gecikme +1, işlem hacmi −1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/features.h) |
| `sched.feat_preempt_short` | 1 | 0 → gecikme −1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/features.h) |
| `sched.feat_sis_util`, `sched.feat_ttwu_queue`, `sched.feat_cache_hot_buddy` | 1 | 0 → işlem hacmi −1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/kernel/sched/features.h) |
| `sched.feat_wakeup_preemption` | 1 | 0 → gecikme −2, işlem hacmi +1 | [belge](https://docs.kernel.org/scheduler/sched-design-CFS.html) |
| `sched.feat_util_est` | 1 | 0 → gecikme −1 | [belge](https://docs.kernel.org/scheduler/schedutil.html) |
| `kernel.sched_bore` | 1 | 0 → gecikme −1 | [belge](https://data.gpo.zugaina.org/CachyOS-kernels/sys-kernel/cachyos-kernel/files/7.1.5/sched-dev/0001-bore.patch) |
| `sched.rseq_slice_ext_nsec` | 5000 | 50000 → gecikme −1 | [belge](https://docs.kernel.org/userspace-api/rseq.html) |
| `blk.scheduler` | — | bfq → gecikme +1 | [belge](https://docs.kernel.org/block/bfq-iosched.html) |
| `blk.nvme1.scheduler`, `blk.nvme2.scheduler` | none | bfq → gecikme +1, işlem hacmi −2 | [belge](https://docs.kernel.org/block/bfq-iosched.html) |
| `blk.wbt_lat_usec`, `blk.nvme1.wbt_lat_usec`, `blk.nvme2.wbt_lat_usec` | — | 0 → gecikme −1, işlem hacmi +1 | [belge](https://docs.kernel.org/admin-guide/abi-stable.html) |
| `blk.rq_affinity`, `blk.nvme1.rq_affinity`, `blk.nvme2.rq_affinity` | 1 | 0 → işlem hacmi −1 | [belge](https://docs.kernel.org/admin-guide/abi-stable.html) |
| `blk.read_ahead_kb`, `blk.nvme1.read_ahead_kb`, `blk.nvme2.read_ahead_kb` | 128 | 512 → işlem hacmi +1, bellek −1; 32 → işlem hacmi −1, bellek +1 | [belge](https://documentation.suse.com/sles/15-SP6/html/SLES-all/cha-tuning-memory.html) |
| `net.tcp_congestion` | cubic | bbr → gecikme +1, işlem hacmi +1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/net/ipv4/Kconfig) |
| `net.default_qdisc` | pfifo_fast | fq_codel → gecikme +2 | [belge](https://man7.org/linux/man-pages/man8/tc-fq_codel.8.html) |
| `net.wifi_power_save` | — | 1 → gecikme −2, güç +1; 0 → gecikme +2, güç −1 | [yayın](https://www.ctrl.blog/entry/linux-wifi-dpm-latency) |
| `net.eee` | — | 1 → gecikme −1, güç +1; 0 → gecikme +1, güç −1 | [yayın](https://cse.usf.edu/~kchriste/energy/ieeeCommLetter11_1.pdf) |
| `rf.wlan` | 1 | 0 → güç +1 | [yayın](https://fedoraproject.org/wiki/SIGs/PowerManagement/WifiPowerConsumption) |
| `pci.aspm` | default | performance → gecikme +1, güç −2; powersave → gecikme −1, güç +1; powersupersave → gecikme −1, güç +2 | [belge](https://docs.redhat.com/en/documentation/red_hat_enterprise_linux/7/html/power_management_guide/aspm) |
| `pci.aspm_links` | — | l1 → gecikme −1, güç +1, kararlılık −1; l1ss → gecikme −1, güç +2, kararlılık −1 | [belge](https://docs.redhat.com/en/documentation/red_hat_enterprise_linux/7/html/power_management_guide/aspm) |
| `pci.aspm_nvme1`, `pci.aspm_nvme2`, `pci.aspm_network` | — | off → gecikme +1, güç −1; l1 → gecikme −1, güç +1; l1ss → gecikme −1, güç +2 | [belge](https://docs.redhat.com/en/documentation/red_hat_enterprise_linux/7/html/power_management_guide/aspm) |
| `pci.link_cap1`, `pci.link_cap2`, `pci.link_cap3`, `pci.link_cap4` | 0 | 1 → işlem hacmi −1; 2 → işlem hacmi −2 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/pci/pcie/bwctrl.c) |
| `pm.mem_sleep` | — | deep → güç +1; s2idle → güç −1 | [belge](https://docs.kernel.org/admin-guide/pm/sleep-states.html) |
| `pm.ec_no_wakeup` | 0 | 1 → güç +1 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/acpi/ec.c) |
| `pm.sync_on_suspend` | 1 | 0 → kararlılık −1 | [belge](https://docs.kernel.org/admin-guide/abi-testing.html) |
| `snd.hda_power_save` | — | 0 → gecikme +1, güç −1; 10 → gecikme −1, güç +1 | [belge](https://docs.kernel.org/sound/designs/powersave.html) |
| `snd.hda_power_save_controller` | — | 1 → gecikme −1, güç +1; 0 → gecikme +1, güç −1 | [belge](https://docs.kernel.org/sound/designs/powersave.html) |
| `usb.autosuspend` | 2 | -1 → gecikme +1, güç −1 | [belge](https://docs.kernel.org/driver-api/usb/power-management.html) |
| `usb.autosuspend_ms` | 2000 | -1 → gecikme +1, güç −1 | [belge](https://docs.kernel.org/driver-api/usb/power-management.html) |
| `gpu.amdgpu_abm` | 0 | 3 → güç +1 | [belge](https://linrunner.de/tlp/settings/graphics.html) |
| `gpu.amdgpu_dpm` | auto | low → gecikme −1, işlem hacmi −1, güç +1; high → gecikme +1, işlem hacmi +1, güç −2 | [belge](https://linrunner.de/tlp/settings/graphics.html) |
| `disk.apm_0`, `disk.apm_1`, `disk.apm_2`, `disk.apm_3` | — | 128 → gecikme −1, güç +1; 1 → gecikme −2, güç +2, kararlılık −1; 254 → gecikme +1, güç −1 | [belge](https://linrunner.de/tlp/settings/disks.html) |
| `pm.ahci_runtime_timeout` | — | 5000 → gecikme −1, güç +1; 60000 → gecikme +1, güç −1 | [belge](https://docs.kernel.org/power/runtime_pm.html) |
| `pm.ahci_disk_runtime`, `pm.ahci_port_runtime`, `pm.pci_runtime`, `pm.usb_runtime` | on | auto → gecikme −1, güç +1 | [belge](https://linrunner.de/tlp/settings/runtimepm.html) |
| `pm.sata_alpm` | — | max_performance → gecikme +1, güç −1; medium_power → gecikme −1, güç +1; med_power_with_dipm → gecikme −1, güç +1; min_power → gecikme −1, güç +2, kararlılık −1 | [belge](https://linrunner.de/tlp/settings/disks.html) |
| `pm.nvme_latency_us`, `pm.nvme1_latency_us`, `pm.nvme2_latency_us` | 100000 | 0 → gecikme +1, güç −2; 25000 → gecikme +1, güç −1 | [yayın](https://lkml.iu.edu/hypermail/linux/kernel/1609.2/00007.html) |
| `npu.power_mode` | default | low → işlem hacmi −1, güç +1; high → işlem hacmi +1, güç −1; turbo → işlem hacmi +1, güç −2 | [belge](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/accel/amdxdna/aie2_pm.c) |
| `mce.check_interval` | 300 | 10 → kararlılık +1 | [belge](https://docs.kernel.org/admin-guide/abi-testing.html) |

### Etkisi bilinmeyenler (107)

Yönünü destekleyen güvenilir bir kaynak bulunamadı ya da yön makineye veya iş yüküne göre değişiyor. Bunlara tahmin yazılmadı:
`cpu.pstate_status`, `cpu.intel_pstate_status`, `cpu.dynamic_epp`, `cpu.floor_freq`, `cpu.x3d_mode`, `cpu.idle_governor`, `cpu.ccd_park`, `clock.source`, `vm.swappiness`, `vm.zone_reclaim_mode`, `vm.laptop_mode`, `vm.page_lock_unfairness`, `vm.stat_interval`, `vm.percpu_pagelist_high_fraction`, `vm.extfrag_threshold`, `mm.tlb_single_page_flush_ceiling`, `mm.swap_vma_readahead`, `f2fs.fs1.live.iostat_enable`, `f2fs.fs1.live.gc_idle`, `f2fs.fs1.live.gc_min_sleep_time`, `f2fs.fs2.live.iostat_enable`, `f2fs.fs2.live.gc_idle`, `f2fs.fs2.live.gc_min_sleep_time`, `fs.f2fs_cp_interval_s`, `fs.f2fs_wb_interval_ms`, `sched.ext`, `kernel.numa_balancing`, `sched.migration_cost_ns`, `sched.cgroup_mode`, `sched.llc_imb_pct`, `sched.llc_overload_pct`, `sched.llc_epoch_period`, `sched.llc_epoch_affinity_timeout`, `kernel.sched_burst_inherit_type`, `kernel.sched_burst_smoothness`, `kernel.sched_burst_cache_lifetime`, `kernel.sched_burst_penalty_offset`, `kernel.sched_burst_penalty_scale`, `kernel.infinity_smt_divisor`, `sched.feat_delay_dequeue`, `sched.feat_delay_zero`, `sched.feat_place_lag`, `sched.feat_place_deadline_initial`, `sched.feat_place_rel_deadline`, `sched.feat_wa_bias`, `sched.feat_wa_idle`, `sched.feat_wa_weight`, `sched.feat_hrtick`, `sched.feat_next_buddy`, `sched.feat_pick_buddy`, `net.rps_cpus`, `wq.affinity_scope`, `sched.feat_ni_random`, `kernel.sched_rr_timeslice_ms`, `sched.feat_attach_age_load`, `sched.feat_nontask_capacity`, `sched.feat_lb_min`, `sched.feat_ni_rate`, `sched.feat_paranoid_avg`, `kernel.yield_type`, `sched.mc_imbalance_pct`, `sched.mc_min_interval`, `sched.mc_max_interval`, `sched.mc_busy_factor`, `sched.pkg_imbalance_pct`, `sched.pkg_min_interval`, `sched.pkg_max_interval`, `sched.pkg_busy_factor`, `wq.cpumask`, `irq.affinity`, `irq.nvme`, `irq.nvme1`, `irq.nvme2`, `irq.network`, `irq.nvidia`, `net.xps_cpus`, `net.mt76_runtime_pm`, `net.mt76_idle_timeout`, `net.mt76_deep_sleep`, `net.wol`, `blk.nomerges`, `blk.iostats`, `blk.add_random`, `blk.nr_requests`, `blk.max_sectors_kb`, `blk.nvme1.nomerges`, `blk.nvme1.iostats`, `blk.nvme1.nr_requests`, `blk.nvme1.max_sectors_kb`, `blk.nvme2.nomerges`, `blk.nvme2.iostats`, `blk.nvme2.nr_requests`, `blk.nvme2.max_sectors_kb`, `pm.freeze_filesystems`, `pm.async`, `pm.image_size`, `pm.hibernate_threads`, `pm.disk_events_poll_ms`, `pci.latency_timer`, `snd.acp_pdm_gain`, `nvme.temp_warn_c`, `nvme1.temp_warn_c`, `nvme2.temp_warn_c`, `rf.bluetooth`, `rf.wwan`, `gpu.intel_max_mhz`, `gpu.intel_min_mhz`, `gpu.intel_slpc_profile`.
