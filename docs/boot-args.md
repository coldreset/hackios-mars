# Boot-arguments

Made by `tools/boot-args.py --markdown`; CI fails if it is out of date with the source (`tools/boot-args.py --check`).

Every argument that the kernel, the loader or user space of this port reads, and which file reads it. **589 arguments**: 521 read by the kernel, 16 by the loader, 64 by user space (one is read in more than one place).

This is a catalogue of what exists and who reads it, not a manual. What an argument means is in the head of the file that reads it. The stable switches have a symbol in the configuration (`tools/hakios-config.py help SYMBOL`, `docs/configs.md`); the rest are the knobs of bring-up (a driver's steps, pauses, traces, test modes) and can change with the driver. Any of them can be given in a configuration with `CONFIG_BOOTARGS="name=value ..."`, which checks that each name is in this list.

Layers: **K** the kernel, **L** the loader, **U** user space (through `sysctl kern.bootargs`).

## GPU and display (80)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `adreno` | K | `hakios.adreno.c` | `CONFIG_ADRENO` |  |
| `adreno_blind` | K | `hakios.adreno.c` | `CONFIG_ADRENO_BLIND` |  |
| `adreno_dirty` | K | `hakios.adreno.c` | `CONFIG_ADRENO_DIRTY` |  |
| `adreno_fine` | K | `hakios.adreno.c` | `CONFIG_ADRENO_FINE` |  |
| `adreno_keep` | K | `hakios.adreno.c` | `CONFIG_ADRENO_KEEP` |  |
| `adreno_nomeasure` | K | `hakios.adreno.c` | `CONFIG_ADRENO_NOMEASURE` |  |
| `adreno_only` | K | `hakios.adreno.c` | `CONFIG_ADRENO_ONLY` |  |
| `adreno_pause` | K | `hakios.adreno.c` | `CONFIG_ADRENO_PAUSE` |  |
| `adreno_return` | K | `hakios.adreno.c` | `CONFIG_ADRENO_RETURN` |  |
| `adreno_skip` | K | `hakios.adreno.c` | `CONFIG_ADRENO_SKIP` |  |
| `adreno_speed` | K | `hakios.adreno.c` | `CONFIG_ADRENO_SPEED` |  |
| `adreno_stream1` | K | `hakios.adreno.c` | `CONFIG_ADRENO_STREAM1` |  |
| `adreno_watch` | K | `hakios.adreno.c` | `CONFIG_ADRENO_WATCH` |  |
| `display_probe` | K | `hakios.adreno.c` | `CONFIG_DISPLAY_PROBE` |  |
| `fb_beat` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_BEAT` |  |
| `fb_ca_hz` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_CA_HZ` |  |
| `fb_diff` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_DIFF` |  |
| `fb_filter` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_FILTER` |  |
| `fb_hz` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_HZ` |  |
| `fb_measure` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_MEASURE` |  |
| `fb_pri` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_PRI` |  |
| `fb_queue` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_QUEUE` |  |
| `fb_threads` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_THREADS` |  |
| `fbheight` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FBHEIGHT` |  |
| `fbscale` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FBSCALE` |  |
| `fbtrace` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FBTRACE` |  |
| `fbwidth` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FBWIDTH` |  |
| `glbin` | U | `eagl.c` | `CONFIG_GLBIN` |  |
| `glblit` | U | `eagl.c` | `CONFIG_GLBLIT` |  |
| `glcensus` | U | `eagl.c` | `CONFIG_GLCENSUS` |  |
| `glcopy` | U | `eagl.c` | `CONFIG_GLCOPY` |  |
| `glenv` | U | `eagl.c` | `CONFIG_GLENV` |  |
| `glfetch` | U | `eagl.c` | `CONFIG_GLFETCH` |  |
| `glframes` | U | `eagl.c` | `CONFIG_GLFRAMES` |  |
| `glgroup` | U | `eagl.c` | `CONFIG_GLGROUP` |  |
| `glnumbers` | U | `eagl.c` | `CONFIG_GLNUMBERS` |  |
| `glplain` | U | `eagl.c` | `CONFIG_GLPLAIN` |  |
| `glprecision` | U | `eagl.c` | `CONFIG_GLPRECISION` |  |
| `glprof` | U | `eagl.c` | `CONFIG_GLPROF` |  |
| `glquiet` | K | `hakios.gpu.cpp` | `CONFIG_GLQUIET` |  |
| `glshaders` | U | `eagl.c` | `CONFIG_GLSHADERS` |  |
| `glshow` | U | `eagl.c` | `CONFIG_GLSHOW` |  |
| `glshow_part` | U | `eagl.c` | `CONFIG_GLSHOW_PART` |  |
| `glshow_zoom` | U | `eagl.c` | `CONFIG_GLSHOW_ZOOM` |  |
| `glskip` | U | `eagl.c` | `CONFIG_GLSKIP` |  |
| `glslow` | U | `eagl.c` | `CONFIG_GLSLOW` |  |
| `glstill` | U | `eagl.c` | `CONFIG_GLSTILL` |  |
| `glsync` | U | `eagl.c` | `CONFIG_GLSYNC` |  |
| `gltrace` | U | `eagl.c` | `CONFIG_GLTRACE` |  |
| `gltrace_at` | U | `eagl.c` | `CONFIG_GLTRACE_AT` |  |
| `gltrace_corners` | U | `eagl.c` | `CONFIG_GLTRACE_CORNERS` |  |
| `gltrace_draws` | U | `eagl.c` | `CONFIG_GLTRACE_DRAWS` |  |
| `gltrace_frames` | U | `eagl.c` | `CONFIG_GLTRACE_FRAMES` |  |
| `gltrace_function` | U | `eagl.c` | `CONFIG_GLTRACE_FUNCTION` |  |
| `gltrace_lit` | U | `eagl.c` | `CONFIG_GLTRACE_LIT` |  |
| `gltrace_look` | U | `eagl.c` | `CONFIG_GLTRACE_LOOK` |  |
| `gltrace_place` | U | `eagl.c` | `CONFIG_GLTRACE_PLACE` |  |
| `gltrace_shaders` | U | `eagl.c` | `CONFIG_GLTRACE_SHADERS` |  |
| `gltrace_uniforms` | U | `eagl.c` | `CONFIG_GLTRACE_UNIFORMS` |  |
| `glwait` | U | `eagl.c` | `CONFIG_GLWAIT` |  |
| `gpu` | K | `hakios.adreno.c`, `hakios.wifi_pcie.c` | `CONFIG_GPU` |  |
| `gpu_cached` | K | `hakios.gpu.cpp` | `CONFIG_GPU_CACHED` |  |
| `gpu_exact` | K | `hakios.adreno.c` | `CONFIG_GPU_EXACT` |  |
| `gpu_flush` | K | `hakios.adreno.c` | `CONFIG_GPU_FLUSH` |  |
| `gpu_keep` | K | `hakios.gpu.cpp` | `CONFIG_GPU_KEEP` |  |
| `gpu_log` | K | `hakios.adreno.c` | `CONFIG_GPU_LOG` |  |
| `gpu_recover` | K | `hakios.adreno.c` | `CONFIG_GPU_RECOVER` |  |
| `metal` | KU | `HakiosMetal.m`, `MiniIOMobileFramebuffer.cpp` | `CONFIG_METAL` |  |
| `quiet` | K | `MiniIOMobileFramebuffer.cpp`, `hakios.focaltech.c` | `CONFIG_QUIET` |  |
| `rec_mb` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_MB` |  |
| `rec_ring` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_RING` |  |
| `rec_secs` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_SECS` |  |
| `rec_start` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_START` |  |
| `rec_step` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_STEP` |  |
| `surf_clear` | K | `MiniIOSurface.cpp` | `CONFIG_SURF_CLEAR` |  |
| `surf_wrap` | K | `MiniIOSurface.cpp` | `CONFIG_SURF_WRAP` |  |
| `surftrace` | K | `MiniIOSurface.cpp` | `CONFIG_SURFTRACE` |  |
| `surftrace_of` | K | `MiniIOSurface.cpp` | `CONFIG_SURFTRACE_OF` |  |
| `touch_lat` | KU | `HakiosMetalCA.m`, `MiniIOMobileFramebuffer.cpp`, `eagl.c`, `hakios.focaltech.c`, `hakios.goodix.c`, `hakios.gpu.cpp`, `hakios.input.c`, `inject.c`, `inject_sb.c` | `CONFIG_TOUCH_LAT` |  |
| `vblur` | U | `eagl.c` | `CONFIG_VBLUR` |  |

## Security stand-ins (1)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `privs` | K | `kern_minimac.c` | `CONFIG_PRIVS` |  |

## Wi-Fi (31)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `wifi` | K | `hakios.wifi.c` | `CONFIG_WIFI` |  |
| `wifi_again` | K | `hakios.wifi.c` | `CONFIG_WIFI_AGAIN` |  |
| `wifi_ask` | K | `hakios.wifi.c` | `CONFIG_WIFI_ASK` |  |
| `wifi_ba` | K | `lx_80211.c` | `CONFIG_WIFI_BA` | implied by wifi=1 |
| `wifi_cal` | K | `hakios.wlfw.c` | `CONFIG_WIFI_CAL` |  |
| `wifi_dirty` | K | `hakios.wifi.c` | `CONFIG_WIFI_DIRTY` |  |
| `wifi_file` | K | `hakios.wifi.c` | `CONFIG_WIFI_FILE` |  |
| `wifi_fine` | K | `hakios.wifi.c` | `CONFIG_WIFI_FINE` |  |
| `wifi_hold` | K | `lx_bus.c` | `CONFIG_WIFI_HOLD` |  |
| `wifi_irq` | K | `lx_bus.c` | `CONFIG_WIFI_IRQ` | implied by wifi=1 |
| `wifi_join` | K | `lx_bus.c` | `CONFIG_WIFI_JOIN` |  |
| `wifi_keep` | K | `hakios.wifi.c` | `CONFIG_WIFI_KEEP` | implied by wifi=1 |
| `wifi_listen` | K | `hakios.wifi.c` | `CONFIG_WIFI_LISTEN` |  |
| `wifi_loud` | K | `hakios.wifi.c` | `CONFIG_WIFI_LOUD` |  |
| `wifi_lx` | K | `hakios.wifi.c`, `lx_bus.c` | `CONFIG_WIFI_LX` | implied by wifi=1 (as 2) |
| `wifi_lx_step` | K | `lx_base.c` | `CONFIG_WIFI_LX_STEP` |  |
| `wifi_mac` | K | `hakios.wifi.c`, `hakios.wifi_pcie.c` | `CONFIG_WIFI_MAC` |  |
| `wifi_mission` | K | `hakios.wlfw.c` | `CONFIG_WIFI_MISSION` |  |
| `wifi_new` | K | `hakios.wifi.c` | `CONFIG_WIFI_NEW` |  |
| `wifi_pause` | K | `hakios.wifi.c` | `CONFIG_WIFI_PAUSE` |  |
| `wifi_quiet` | K | `lx_bus.c` | `CONFIG_WIFI_QUIET` |  |
| `wifi_radio_read` | K | `hakios.wifi.c` | `CONFIG_WIFI_RADIO_READ` |  |
| `wifi_ready` | K | `hakios.wlfw.c` | `CONFIG_WIFI_READY` |  |
| `wifi_return` | K | `hakios.wifi.c` | `CONFIG_WIFI_RETURN` |  |
| `wifi_scan` | K | `lx_bus.c` | `CONFIG_WIFI_SCAN` |  |
| `wifi_smmu` | K | `hakios.wifi.c` | `CONFIG_WIFI_SMMU` | implied by wifi=1 (as 2) |
| `wifi_station` | K | `lx_bus.c` | `CONFIG_WIFI_STATION` | implied by wifi=1 |
| `wifi_step` | K | `hakios.wifi.c` | `CONFIG_WIFI_STEP` |  |
| `wifi_wait` | K | `hakios.wifi.c` | `CONFIG_WIFI_WAIT` |  |
| `wifi_watch` | K | `hakios.wifi.c` | `CONFIG_WIFI_WATCH` |  |
| `wifi_wide` | K | `lx_80211.c` | `CONFIG_WIFI_WIDE` | implied by wifi=1 |

## Cellular (165)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `modem` | KU | `hakios.mpss.c`, `inject_tweaks.c` | `CONFIG_MODEM` |  |
| `modem_again` | K | `hakios.mpss.c` | `CONFIG_MODEM_AGAIN` |  |
| `modem_apn` | K | `hakios.mpss.c` | `CONFIG_MODEM_APN` |  |
| `modem_buffer` | K | `hakios.mpss.c` | `CONFIG_MODEM_BUFFER` |  |
| `modem_cell_probe` | K | `hakios.cell.c` | `CONFIG_MODEM_CELL_PROBE` |  |
| `modem_cell_probe_dst` | K | `hakios.cell.c` | `CONFIG_MODEM_CELL_PROBE_DST` |  |
| `modem_checkpoint` | K | `hakios.mpss.c` | `CONFIG_MODEM_CHECKPOINT` |  |
| `modem_checkpoint_read` | K | `hakios.mpss.c` | `CONFIG_MODEM_CHECKPOINT_READ` |  |
| `modem_data_nobind` | K | `hakios.mpss.c` | `CONFIG_MODEM_DATA_NOBIND` |  |
| `modem_data_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_DATA_OFF` |  |
| `modem_data_wait` | K | `hakios.mpss.c` | `CONFIG_MODEM_DATA_WAIT` |  |
| `modem_dbdump` | K | `hakios.mpss.c` | `CONFIG_MODEM_DBDUMP` |  |
| `modem_dpm_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_DPM_OFF` |  |
| `modem_draw_text` | K | `hakios.mpss.c` | `CONFIG_MODEM_DRAW_TEXT` |  |
| `modem_fs_probe` | K | `hakios.mpss.c` | `CONFIG_MODEM_FS_PROBE` |  |
| `modem_imem_boot` | K | `hakios.mpss.c` | `CONFIG_MODEM_IMEM_BOOT` |  |
| `modem_ims_apn` | K | `hakios.mpss.c` | `CONFIG_MODEM_IMS_APN` |  |
| `modem_ims_family` | K | `hakios.mpss.c` | `CONFIG_MODEM_IMS_FAMILY` |  |
| `modem_ims_modify` | K | `hakios.mpss.c` | `CONFIG_MODEM_IMS_MODIFY` |  |
| `modem_ims_pdn` | K | `hakios.mpss.c` | `CONFIG_MODEM_IMS_PDN` |  |
| `modem_ims_profile` | K | `hakios.mpss.c` | `CONFIG_MODEM_IMS_PROFILE` |  |
| `modem_init_image_size` | K | `hakios.mpss.c` | `CONFIG_MODEM_INIT_IMAGE_SIZE` |  |
| `modem_ipa` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA` |  |
| `modem_ipa_after` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_AFTER` |  |
| `modem_ipa_bus_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_BUS_OFF` |  |
| `modem_ipa_channels` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_CHANNELS` |  |
| `modem_ipa_clk_level` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_CLK_LEVEL` |  |
| `modem_ipa_clk_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_CLK_OFF` |  |
| `modem_ipa_cmd_dma_at` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_CMD_DMA_AT` |  |
| `modem_ipa_cmd_dma_size` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_CMD_DMA_SIZE` |  |
| `modem_ipa_cmd_probe` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_CMD_PROBE` |  |
| `modem_ipa_command_channel` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_COMMAND_CHANNEL` |  |
| `modem_ipa_command_ring` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_COMMAND_RING` |  |
| `modem_ipa_da` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_DA` |  |
| `modem_ipa_da_only` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_DA_ONLY` |  |
| `modem_ipa_data_off` | K | `hakios.ipa.c`, `hakios.mpss.c` | `CONFIG_MODEM_IPA_DATA_OFF` |  |
| `modem_ipa_data_post` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_DATA_POST` |  |
| `modem_ipa_data_pre` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_DATA_PRE` |  |
| `modem_ipa_data_trace` | K | `hakios.cell.c`, `hakios.ipa.c` | `CONFIG_MODEM_IPA_DATA_TRACE` |  |
| `modem_ipa_default_routes` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_DEFAULT_ROUTES` |  |
| `modem_ipa_direct_tables` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_DIRECT_TABLES` |  |
| `modem_ipa_force_pre_data` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_FORCE_PRE_DATA` |  |
| `modem_ipa_fw` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_FW` |  |
| `modem_ipa_fw_alloc` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_FW_ALLOC` |  |
| `modem_ipa_fw_at` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_FW_AT` |  |
| `modem_ipa_fw_io` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_FW_IO` |  |
| `modem_ipa_fw_size` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_FW_SIZE` |  |
| `modem_ipa_gsi_cleanup` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_GSI_CLEANUP` |  |
| `modem_ipa_gsi_enable` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_GSI_ENABLE` |  |
| `modem_ipa_gsi_regs` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_GSI_REGS` |  |
| `modem_ipa_gsi_uc_mcs` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_GSI_UC_MCS` |  |
| `modem_ipa_header_at` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_HEADER_AT` |  |
| `modem_ipa_header_io` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_HEADER_IO` |  |
| `modem_ipa_hold` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_HOLD` |  |
| `modem_ipa_init_hw` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_INIT_HW` |  |
| `modem_ipa_install_ul` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_INSTALL_UL` |  |
| `modem_ipa_item` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_ITEM` |  |
| `modem_ipa_legacy_vote` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_LEGACY_VOTE` |  |
| `modem_ipa_load_only` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_LOAD_ONLY` |  |
| `modem_ipa_low_dma` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_LOW_DMA` |  |
| `modem_ipa_mem_full` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_MEM_FULL` |  |
| `modem_ipa_mem_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_MEM_OFF` |  |
| `modem_ipa_mem_offset` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_MEM_OFFSET` |  |
| `modem_ipa_no_aggr` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_NO_AGGR` |  |
| `modem_ipa_no_attach` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_NO_ATTACH` |  |
| `modem_ipa_no_auth` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_NO_AUTH` |  |
| `modem_ipa_no_check` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_NO_CHECK` |  |
| `modem_ipa_no_endpoint` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_NO_ENDPOINT` |  |
| `modem_ipa_no_init` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_NO_INIT` |  |
| `modem_ipa_no_mem` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_NO_MEM` |  |
| `modem_ipa_no_probe` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_NO_PROBE` |  |
| `modem_ipa_no_status` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_NO_STATUS` |  |
| `modem_ipa_no_tables` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_NO_TABLES` |  |
| `modem_ipa_no_write` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_NO_WRITE` |  |
| `modem_ipa_only` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_ONLY` |  |
| `modem_ipa_pre_data` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_PRE_DATA` |  |
| `modem_ipa_probe_only` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_PROBE_ONLY` |  |
| `modem_ipa_qdss` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_QDSS` |  |
| `modem_ipa_quiet` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_QUIET` |  |
| `modem_ipa_raw` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_RAW` |  |
| `modem_ipa_reclock` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_RECLOCK` |  |
| `modem_ipa_regs` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_REGS` |  |
| `modem_ipa_revote_pre` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_REVOTE_PRE` |  |
| `modem_ipa_routes` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_ROUTES` |  |
| `modem_ipa_rp_ddr` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_RP_DDR` |  |
| `modem_ipa_rprobe` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_RPROBE` |  |
| `modem_ipa_rprobe_on` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_RPROBE_ON` |  |
| `modem_ipa_rx_dump` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_RX_DUMP` |  |
| `modem_ipa_shutdown_first` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SHUTDOWN_FIRST` |  |
| `modem_ipa_sizes` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SIZES` |  |
| `modem_ipa_skip_qmi` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SKIP_QMI` |  |
| `modem_ipa_skip_uc` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SKIP_UC` |  |
| `modem_ipa_smmu_after` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SMMU_AFTER` |  |
| `modem_ipa_smmu_check` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SMMU_CHECK` |  |
| `modem_ipa_smmu_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SMMU_OFF` |  |
| `modem_ipa_smmu_split` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SMMU_SPLIT` |  |
| `modem_ipa_sram` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SRAM` |  |
| `modem_ipa_sram_probe` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SRAM_PROBE` |  |
| `modem_ipa_status_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_STATUS_OFF` |  |
| `modem_ipa_stop_after_channels` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_STOP_AFTER_CHANNELS` |  |
| `modem_ipa_stop_after_start` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_STOP_AFTER_START` |  |
| `modem_ipa_stop_after_uc` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_STOP_AFTER_UC` |  |
| `modem_ipa_table_dump` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_TABLE_DUMP` |  |
| `modem_ipa_table_limit` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_TABLE_LIMIT` |  |
| `modem_ipa_tx_dump` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_TX_DUMP` |  |
| `modem_ipa_uc_dump` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_UC_DUMP` |  |
| `modem_ipa_uc_wait` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_UC_WAIT` |  |
| `modem_ipa_uc_zero` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_UC_ZERO` |  |
| `modem_ipa_ul_fallback` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_UL_FALLBACK` |  |
| `modem_ipa_wait` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_WAIT` |  |
| `modem_keep` | K | `hakios.mpss.c` | `CONFIG_MODEM_KEEP` |  |
| `modem_listen` | K | `hakios.mpss.c` | `CONFIG_MODEM_LISTEN` |  |
| `modem_load_state_first` | K | `hakios.mpss.c` | `CONFIG_MODEM_LOAD_STATE_FIRST` |  |
| `modem_nas_wait` | K | `hakios.mpss.c` | `CONFIG_MODEM_NAS_WAIT` |  |
| `modem_new` | K | `hakios.mpss.c` | `CONFIG_MODEM_NEW` |  |
| `modem_no_hash` | K | `hakios.mpss.c` | `CONFIG_MODEM_NO_HASH` |  |
| `modem_no_ipa_qmi` | K | `hakios.mpss.c` | `CONFIG_MODEM_NO_IPA_QMI` |  |
| `modem_no_nav` | K | `hakios.mpss.c` | `CONFIG_MODEM_NO_NAV` |  |
| `modem_no_tftp` | K | `hakios.mpss.c` | `CONFIG_MODEM_NO_TFTP` |  |
| `modem_online` | K | `hakios.mpss.c` | `CONFIG_MODEM_ONLINE` |  |
| `modem_pas_probe` | K | `hakios.mpss.c` | `CONFIG_MODEM_PAS_PROBE` |  |
| `modem_pause` | K | `hakios.mpss.c` | `CONFIG_MODEM_PAUSE` |  |
| `modem_pdc_query` | K | `hakios.mpss.c` | `CONFIG_MODEM_PDC_QUERY` |  |
| `modem_qmi_trace` | K | `hakios.mpss.c` | `CONFIG_MODEM_QMI_TRACE` |  |
| `modem_quiet_reads` | K | `hakios.mpss.c` | `CONFIG_MODEM_QUIET_READS` |  |
| `modem_read_probe` | K | `hakios.mpss.c` | `CONFIG_MODEM_READ_PROBE` |  |
| `modem_return` | K | `hakios.mpss.c` | `CONFIG_MODEM_RETURN` |  |
| `modem_rmtfs_blank` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_BLANK` |  |
| `modem_rmtfs_delay` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_DELAY` |  |
| `modem_rmtfs_halt` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_HALT` |  |
| `modem_rmtfs_max_sectors` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_MAX_SECTORS` |  |
| `modem_rmtfs_mirror` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_MIRROR` |  |
| `modem_rmtfs_rw_fake` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_RW_FAKE` |  |
| `modem_rmtfs_rw_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_RW_OFF` |  |
| `modem_rmtfs_silent_after` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_SILENT_AFTER` |  |
| `modem_rmtfs_zero_after` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_ZERO_AFTER` |  |
| `modem_settle_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_SETTLE_OFF` |  |
| `modem_setup_skip` | K | `hakios.mpss.c` | `CONFIG_MODEM_SETUP_SKIP` |  |
| `modem_share_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_SHARE_OFF` |  |
| `modem_share_test` | K | `hakios.mpss.c` | `CONFIG_MODEM_SHARE_TEST` |  |
| `modem_shutdown_first` | K | `hakios.mpss.c` | `CONFIG_MODEM_SHUTDOWN_FIRST` |  |
| `modem_sim_probe_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_SIM_PROBE_OFF` |  |
| `modem_sim_switch_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_SIM_SWITCH_OFF` |  |
| `modem_step` | K | `hakios.mpss.c` | `CONFIG_MODEM_STEP` |  |
| `modem_voice` | K | `hakios.mpss.c` | `CONFIG_MODEM_VOICE` |  |
| `modem_wait` | K | `hakios.mpss.c` | `CONFIG_MODEM_WAIT` |  |
| `modem_wda_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_WDA_OFF` |  |
| `modem_wda_qos` | K | `hakios.mpss.c` | `CONFIG_MODEM_WDA_QOS` |  |
| `modem_wds_profile_index` | K | `hakios.mpss.c` | `CONFIG_MODEM_WDS_PROFILE_INDEX` |  |
| `modem_wds_profile_query` | K | `hakios.mpss.c` | `CONFIG_MODEM_WDS_PROFILE_QUERY` |  |
| `mpss_setup_extra` | K | `hakios.mpss.c` | `CONFIG_MPSS_SETUP_EXTRA` |  |
| `mpss_setup_image` | K | `hakios.mpss.c` | `CONFIG_MPSS_SETUP_IMAGE` |  |
| `soc_cmd_db` | K | `hakios.mpss.c` | `CONFIG_SOC_CMD_DB` |  |
| `soc_gsi_base` | K | `hakios.ipa.c` | `CONFIG_SOC_GSI_BASE` |  |
| `soc_imem` | K | `hakios.mpss.c` | `CONFIG_SOC_IMEM` |  |
| `soc_ipa_base` | K | `hakios.ipa.c` | `CONFIG_SOC_IPA_BASE` |  |
| `soc_ipa_fw` | K | `hakios.mpss.c` | `CONFIG_SOC_IPA_FW` |  |
| `soc_ipa_sram` | K | `hakios.ipa.c` | `CONFIG_SOC_IPA_SRAM` |  |
| `soc_ipa_stream` | K | `hakios.mpss.c` | `CONFIG_SOC_IPA_STREAM` |  |
| `soc_ipa_stream_uc` | K | `hakios.mpss.c` | `CONFIG_SOC_IPA_STREAM_UC` |  |
| `soc_mpss_mem` | K | `hakios.mpss.c` | `CONFIG_SOC_MPSS_MEM` |  |
| `soc_mpss_size` | K | `hakios.mpss.c` | `CONFIG_SOC_MPSS_SIZE` |  |
| `soc_pas_ipa` | K | `hakios.mpss.c` | `CONFIG_SOC_PAS_IPA` |  |
| `soc_pas_mpss` | K | `hakios.mpss.c` | `CONFIG_SOC_PAS_MPSS` |  |
| `soc_smem` | K | `hakios.mpss.c`, `hakios.socinfo.c` | `CONFIG_SOC_SMEM` |  |

## Audio and battery (36)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `adsp` | K | `hakios.adsp.c` | `CONFIG_ADSP` |  |
| `adsp_again` | K | `hakios.adsp.c` | `CONFIG_ADSP_AGAIN` |  |
| `adsp_apr_trace` | K | `hakios.adsp.c` | `CONFIG_ADSP_APR_TRACE` |  |
| `adsp_apr_wait` | K | `hakios.adsp.c` | `CONFIG_ADSP_APR_WAIT` |  |
| `adsp_keep` | K | `hakios.adsp.c` | `CONFIG_ADSP_KEEP` |  |
| `adsp_listen` | K | `hakios.adsp.c` | `CONFIG_ADSP_LISTEN` |  |
| `adsp_memory` | K | `hakios.adsp.c` | `CONFIG_ADSP_MEMORY` |  |
| `adsp_new` | K | `hakios.adsp.c` | `CONFIG_ADSP_NEW` |  |
| `adsp_pause` | K | `hakios.adsp.c` | `CONFIG_ADSP_PAUSE` |  |
| `adsp_return` | K | `hakios.adsp.c` | `CONFIG_ADSP_RETURN` |  |
| `adsp_step` | K | `hakios.adsp.c` | `CONFIG_ADSP_STEP` |  |
| `adsp_wait` | K | `hakios.adsp.c` | `CONFIG_ADSP_WAIT` |  |
| `battery` | KL | `hakios.adsp.c`, `hakios.battery.c`, `loader.c` | `CONFIG_BATTERY` |  |
| `battery_shared_pa` | K | `hakios.battery.c` |  | the loader (the address of its charger page) |
| `battery_stop` | K | `hakios.battguard.c` | `CONFIG_BATTERY_STOP` |  |
| `battery_stop_poll` | K | `hakios.battguard.c` | `CONFIG_BATTERY_STOP_POLL` |  |
| `battmgr` | K | `hakios.adsp.c` | `CONFIG_BATTMGR` |  |
| `cs35l41` | K | `hakios.cs35l41.c` | `CONFIG_CS35L41` |  |
| `mic` | K | `hakios.mic.c` | `CONFIG_MIC` |  |
| `mic_adc` | K | `hakios.mic.c` | `CONFIG_MIC_ADC` |  |
| `mic_input` | K | `hakios.mic.c` | `CONFIG_MIC_INPUT` |  |
| `mic_main` | K | `hakios.mic.c` | `CONFIG_MIC_MAIN` |  |
| `mic_secs` | K | `hakios.mic.c` | `CONFIG_MIC_SECS` |  |
| `mic_tap` | K | `hakios.mic.c` | `CONFIG_MIC_TAP` |  |
| `mic_test` | K | `hakios.mic.c` | `CONFIG_MIC_TEST` |  |
| `rec_sound` | K | `hakios.audio.c` | `CONFIG_REC_SOUND` |  |
| `rec_sound_fed` | K | `hakios.audio.c` | `CONFIG_REC_SOUND_FED` |  |
| `rec_sound_mic` | K | `hakios.audio.c` | `CONFIG_REC_SOUND_MIC` |  |
| `sound` | K | `hakios.sound.c` | `CONFIG_SOUND` |  |
| `sound_below` | K | `hakios.sound.c` | `CONFIG_SOUND_BELOW` |  |
| `sound_gain` | K | `hakios.sound.c` | `CONFIG_SOUND_GAIN` |  |
| `sound_guard_as` | K | `hakios.sound.c` | `CONFIG_SOUND_GUARD_AS` |  |
| `sound_pause` | K | `hakios.sound.c` | `CONFIG_SOUND_PAUSE` |  |
| `sound_secs` | K | `hakios.sound.c` | `CONFIG_SOUND_SECS` |  |
| `speaker_probe` | K | `hakios.speaker.c` | `CONFIG_SPEAKER_PROBE` |  |
| `virtio_sound` | K | `hakios.virtio_sound.c` | `CONFIG_VIRTIO_SOUND` |  |

## Cameras (13)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `cam` | KL | `hakios.camera.c`, `loader.c` | `CONFIG_CAM` |  |
| `cam_after` | K | `hakios.camera.c` | `CONFIG_CAM_AFTER` |  |
| `cam_fake` | K | `hakios.camera.c` | `CONFIG_CAM_FAKE` |  |
| `cam_fake_fps` | K | `hakios.camera.c` | `CONFIG_CAM_FAKE_FPS` |  |
| `cam_frames` | K | `hakios.camera.c` | `CONFIG_CAM_FRAMES` |  |
| `cam_gain` | K | `hakios.camera.c` | `CONFIG_CAM_GAIN` |  |
| `cam_keep_mb` | K | `hakios.camera.c` | `CONFIG_CAM_KEEP_MB` |  |
| `cam_mode` | K | `hakios.camera.c` | `CONFIG_CAM_MODE` |  |
| `cam_pattern` | K | `hakios.camera.c` | `CONFIG_CAM_PATTERN` |  |
| `cam_sensor` | K | `hakios.camera.c` | `CONFIG_CAM_SENSOR` |  |
| `cam_settle` | K | `hakios.camera.c` | `CONFIG_CAM_SETTLE` |  |
| `cam_shutter` | K | `hakios.camera.c` | `CONFIG_CAM_SHUTTER` |  |
| `cam_vblank` | K | `hakios.camera.c` | `CONFIG_CAM_VBLANK` |  |

## Touch and buttons (10)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `buttons` | K | `hakios.buttons.c` | `CONFIG_BUTTONS` |  |
| `buttons_steps` | K | `hakios.buttons.c` | `CONFIG_BUTTONS_STEPS` |  |
| `press_power` | K | `hakios.buttons.c` | `CONFIG_PRESS_POWER` |  |
| `press_power_ms` | K | `hakios.buttons.c` | `CONFIG_PRESS_POWER_MS` |  |
| `touch_flip` | K | `hakios.focaltech.c`, `hakios.goodix.c` | `CONFIG_TOUCH_FLIP` |  |
| `touch_poll_us` | K | `hakios.focaltech.c`, `hakios.goodix.c` | `CONFIG_TOUCH_POLL_US` |  |
| `touch_rate` | K | `hakios.goodix.c` | `CONFIG_TOUCH_RATE` |  |
| `touch_spi_hz` | K | `hakios.focaltech.c`, `hakios.goodix.c` | `CONFIG_TOUCH_SPI_HZ` |  |
| `touchscreen` | K | `hakios.buttons.c`, `hakios.focaltech.c`, `hakios.goodix.c`, `hakios.wifi_pcie.c` | `CONFIG_TOUCHSCREEN` |  |
| `virtio_input` | K | `hakios.virtio_input.c` | `CONFIG_VIRTIO_INPUT` |  |

## Storage and APFS (43)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `apfs_cheap` | K | `apfs_vfsops.c` | `CONFIG_APFS_CHEAP` |  |
| `apfs_check` | K | `hakios.apfs_check.c` | `CONFIG_APFS_CHECK` |  |
| `apfs_chunk` | K | `hakios.apfs_check.c` | `CONFIG_APFS_CHUNK` |  |
| `apfs_contents` | K | `hakios.apfs_check.c` | `CONFIG_APFS_CONTENTS` |  |
| `apfs_depth` | K | `hakios.apfs_check.c` | `CONFIG_APFS_DEPTH` |  |
| `apfs_dev` | K | `hakios.apfs_check.c` | `CONFIG_APFS_DEV` |  |
| `apfs_hash` | K | `hakios.apfs_check.c` | `CONFIG_APFS_HASH` |  |
| `apfs_max` | K | `hakios.apfs_check.c` | `CONFIG_APFS_MAX` |  |
| `apfs_meta_cluster` | K | `apfs_vfsops.c` | `CONFIG_APFS_META_CLUSTER` |  |
| `apfs_mnt` | K | `hakios.apfs_check.c` | `CONFIG_APFS_MNT` |  |
| `apfs_par` | K | `apfs_vfsops.c` | `CONFIG_APFS_PAR` |  |
| `apfs_root_c` | K | `apfs_vfsops.c` | `CONFIG_APFS_ROOT_C` |  |
| `apfs_root_v` | K | `apfs_vfsops.c` | `CONFIG_APFS_ROOT_V` |  |
| `apfs_round` | K | `apfs_vfsops.c` | `CONFIG_APFS_ROUND` |  |
| `apfs_skip` | K | `hakios.apfs_check.c` | `CONFIG_APFS_SKIP` |  |
| `apfs_sparse` | K | `hakios.sparse.c` | `CONFIG_APFS_SPARSE` |  |
| `apfs_store_len` | K | `hakios.apfs_check.c` | `CONFIG_APFS_STORE_LEN` |  |
| `apfs_store_note` | K | `hakios.apfs_check.c` | `CONFIG_APFS_STORE_NOTE` |  |
| `apfs_store_seed` | K | `hakios.apfs_check.c` | `CONFIG_APFS_STORE_SEED` |  |
| `apfs_subtree` | K | `hakios.apfs_check.c` | `CONFIG_APFS_SUBTREE` |  |
| `apfs_threads` | K | `hakios.apfs_check.c` | `CONFIG_APFS_THREADS` |  |
| `apfs_ubc_read` | K | `apfs_vfsops.c` | `CONFIG_APFS_UBC_READ` |  |
| `apfs_volume` | K | `hakios.apfs_check.c` | `CONFIG_APFS_VOLUME` |  |
| `apfs_volume_at` | K | `hakios.apfs_check.c` | `CONFIG_APFS_VOLUME_AT` |  |
| `apfs_walkers` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WALKERS` |  |
| `apfs_write_at` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WRITE_AT` |  |
| `apfs_write_byte` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WRITE_BYTE` |  |
| `apfs_write_len` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WRITE_LEN` |  |
| `apfs_write_path` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WRITE_PATH` |  |
| `ufs_bench` | K | `hakios.ufs.c` | `CONFIG_UFS_BENCH` |  |
| `ufs_check` | K | `hakios.ufs.c` | `CONFIG_UFS_CHECK` |  |
| `ufs_native` | KL | `hakios.ufs.c`, `loader.c` | `CONFIG_UFS_NATIVE` |  |
| `ufs_native_bench` | K | `hakios.ufs.c` | `CONFIG_UFS_NATIVE_BENCH` |  |
| `ufs_native_buffer` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_BUFFER` |  |
| `ufs_native_check` | K | `hakios.ufs.c` | `CONFIG_UFS_NATIVE_CHECK` |  |
| `ufs_native_hang` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_HANG` |  |
| `ufs_native_leave` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_LEAVE` |  |
| `ufs_native_slots` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_SLOTS` |  |
| `ufs_native_spin` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_SPIN` |  |
| `ufs_shared_pa` | KU | `hakios.ufs.c`, `init.c` |  | the loader (the address of its block-service page) |
| `ufs_write` | KL | `hakios.ufs.c`, `loader.c` | `CONFIG_UFS_WRITE` |  |
| `var_save_ms` | K | `hakios.ufs.c` | `CONFIG_VAR_SAVE_MS` |  |
| `virtio_blk` | K | `hakios.virtio_blk.c` | `CONFIG_VIRTIO_BLK` |  |

## Network (3)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `net_names` | K | `hakios.net.c` | `CONFIG_NET_NAMES` |  |
| `net_trace` | K | `hakios.net.c` | `CONFIG_NET_TRACE` |  |
| `virtio_net` | K | `hakios.virtio_net.c` | `CONFIG_VIRTIO_NET` |  |

## Haptics and torch (5)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `haptic` | K | `hakios.haptic.c` | `CONFIG_HAPTIC` |  |
| `haptic_effect` | K | `hakios.haptic.c` | `CONFIG_HAPTIC_EFFECT` |  |
| `torch` | KL | `hakios.torch.c`, `loader.c` | `CONFIG_TORCH` |  |
| `torch_max_s` | K | `hakios.torch.c` | `CONFIG_TORCH_MAX_S` |  |
| `torch_secs` | K | `hakios.torch.c` | `CONFIG_TORCH_SECS` |  |

## Chip, thermal and PMIC (10)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `pmic` | K | `hakios.pmic.c` | `CONFIG_PMIC` |  |
| `pmic_list` | K | `hakios.pmic.c` | `CONFIG_PMIC_LIST` |  |
| `soc_smem_size` | K | `hakios.socinfo.c` | `CONFIG_SOC_SMEM_SIZE` |  |
| `socinfo` | K | `hakios.socinfo.c` | `CONFIG_SOCINFO` |  |
| `thermal` | K | `hakios.thermal.c` | `CONFIG_THERMAL` |  |
| `thermal_log` | K | `hakios.thermal.c` | `CONFIG_THERMAL_LOG` |  |
| `thermal_poll` | K | `hakios.thermal.c` | `CONFIG_THERMAL_POLL` |  |
| `thermal_stop` | K | `hakios.thermal.c` | `CONFIG_THERMAL_STOP` |  |
| `thermal_tm0` | K | `hakios.thermal.c` | `CONFIG_THERMAL_TM0` |  |
| `thermal_tm1` | K | `hakios.thermal.c` | `CONFIG_THERMAL_TM1` |  |

## Version (1)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `hakios_kver` | K | `hakios.version.c` |  | the loader (from the payload's kernel.ver) |

## CPU, memory and boot (23)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `applog` | K | `(patch)` | `CONFIG_APPLOG` |  |
| `applog_name` | K | `(patch)` | `CONFIG_APPLOG_NAME` |  |
| `bootcpu` | KL | `loader.c`, `loader_return.c` | `CONFIG_BOOTCPU` |  |
| `cpufreq` | K | `hakios.cpufreq.c`, `hakios.wifi_pcie.c` | `CONFIG_CPUFREQ` |  |
| `cpuload` | K | `hakios.cpufreq.c` | `CONFIG_CPULOAD` |  |
| `ddr` | K | `hakios.cpufreq.c` | `CONFIG_DDR` |  |
| `ddr_rest` | K | `hakios.cpufreq.c` | `CONFIG_DDR_REST` |  |
| `ddr_vote` | K | `hakios.cpufreq.c` | `CONFIG_DDR_VOTE` |  |
| `epoch` | K | `GenericARMPE.cpp` |  | xl (the host's clock) |
| `hv_wdt_pet` | K | `loader_return.c` |  | the loader, when it has armed the watchdog (the runner also passes it) |
| `loader_return_after` | KL | `loader.c`, `loader_return.c` |  | xl (XL_SECS) |
| `machine_name` | K | `GenericARMPE.cpp` | `CONFIG_MACHINE_NAME` |  |
| `membench` | K | `hakios.cpufreq.c` | `CONFIG_MEMBENCH` |  |
| `rd` | KL | `(patch)`, `loader.c` | `CONFIG_RD` |  |
| `regtrace` | K | `(patch)` | `CONFIG_REGTRACE` |  |
| `return_cpu` | K | `loader_return.c` | `CONFIG_RETURN_CPU` |  |
| `return_panic` | K | `loader_return.c` | `CONFIG_RETURN_PANIC` |  |
| `small_cores` | K | `(patch)` | `CONFIG_SMALL_CORES` |  |
| `small_cores_after` | K | `GenericARMPE.cpp` | `CONFIG_SMALL_CORES_AFTER` |  |
| `syssleep` | K | `(patch)` | `CONFIG_SYSSLEEP` |  |
| `systrace` | K | `(patch)`, `user_exception_trace.c` | `CONFIG_SYSTRACE` |  |
| `systrace_name` | K | `(patch)` | `CONFIG_SYSTRACE_NAME` |  |
| `xpcproxy_idversion` | K | `(patch)` | `CONFIG_XPCPROXY_IDVERSION` |  |

## Debugging (6)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `ustacks` | K | `user_exception_trace.c` | `CONFIG_USTACKS` |  |
| `ustacks_at` | K | `user_exception_trace.c` | `CONFIG_USTACKS_AT` |  |
| `ustacks_count` | K | `user_exception_trace.c` | `CONFIG_USTACKS_COUNT` |  |
| `ustacks_ms` | K | `user_exception_trace.c` | `CONFIG_USTACKS_MS` |  |
| `ustacks_threads` | K | `user_exception_trace.c` | `CONFIG_USTACKS_THREADS` |  |
| `ustacks_tname` | K | `user_exception_trace.c` | `CONFIG_USTACKS_TNAME` |  |

## Loader (8)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `cpumask` | L | `loader.c` | `CONFIG_CPUMASK` |  |
| `cpus` | L | `loader.c` | `CONFIG_CPUS` |  |
| `gamut` | L | `loader.c` | `CONFIG_GAMUT` |  |
| `loader_wait` | L | `loader.c` | `CONFIG_LOADER_WAIT` |  |
| `serial` | L | `loader.c` | `CONFIG_SERIAL` |  |
| `ufs` | L | `loader.c` | `CONFIG_UFS` |  |
| `ufs_probe` | L | `loader.c` | `CONFIG_UFS_PROBE` |  |
| `usb_after` | L | `loader.c` | `CONFIG_USB_AFTER` |  |

## User space (155)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `-disable_user_faults` | K | `kern_exit.c` | `CONFIG__DISABLE_USER_FAULTS` |  |
| `autounlock` | U | `inject_sb.c` | `CONFIG_AUTOUNLOCK` |  |
| `board_file_id_keep` | K | `hakios.wifi_pcie.c` | `CONFIG_BOARD_FILE_ID_KEEP` |  |
| `board_repeat_first` | K | `hakios.wifi_pcie.c` | `CONFIG_BOARD_REPEAT_FIRST` |  |
| `board_total_constant` | K | `hakios.wifi_pcie.c` | `CONFIG_BOARD_TOTAL_CONSTANT` |  |
| `bt` | K | `hakios.bt.c` | `CONFIG_BT` |  |
| `bt_again` | K | `hakios.bt.c` | `CONFIG_BT_AGAIN` |  |
| `bt_dry` | K | `hakios.bt.c` | `CONFIG_BT_DRY` |  |
| `bt_native` | K | `hakios.bt.c` | `CONFIG_BT_NATIVE` |  |
| `bt_src` | K | `hakios.bt.c` | `CONFIG_BT_SRC` |  |
| `ca_metallib` | U | `inject.c` | `CONFIG_CA_METALLIB` |  |
| `ca_prof` | U | `HakiosMetalCA.m` | `CONFIG_CA_PROF` |  |
| `ca_vbl` | U | `inject.c` | `CONFIG_CA_VBL` |  |
| `caenv` | U | `inject.c`, `inject_sb.c` | `CONFIG_CAENV` |  |
| `cc_fade` | U | `inject_sb.c` | `CONFIG_CC_FADE` |  |
| `cpu_busy` | K | `hakios.focaltech.c` | `CONFIG_CPU_BUSY` |  |
| `enable_proc_exit_lpexit_spin` | K | `kern_exit.c` | `CONFIG_ENABLE_PROC_EXIT_LPEXIT_SPIN` |  |
| `gl` | U | `inject.c`, `inject_sb.c` | `CONFIG_GL` |  |
| `glcompile` | U | `inject.c` | `CONFIG_GLCOMPILE` |  |
| `glno` | U | `inject.c` | `CONFIG_GLNO` |  |
| `glsb3` | U | `inject.c` | `CONFIG_GLSB3` |  |
| `glyes` | U | `inject.c` | `CONFIG_GLYES` |  |
| `hakiospcie_dma_verified` | K | `hakios.wifi_pcie.c` | `CONFIG_HAKIOSPCIE_DMA_VERIFIED` |  |
| `hakiospcie_runtime` | K | `hakios.wifi_pcie.c` | `CONFIG_HAKIOSPCIE_RUNTIME` |  |
| `hakiospcie_wifi` | K | `hakios.wifi_pcie.c` | `CONFIG_HAKIOSPCIE_WIFI` |  |
| `language` | U | `init.c` | `CONFIG_LANGUAGE` |  |
| `metal_all` | U | `HakiosMetalCA.m` | `CONFIG_METAL_ALL` |  |
| `metal_dump` | U | `HakiosMetalCA.m` | `CONFIG_METAL_DUMP` |  |
| `metal_fps` | U | `HakiosMetalCA.m` | `CONFIG_METAL_FPS` |  |
| `metal_gmem` | U | `HakiosMetalCA.m` | `CONFIG_METAL_GMEM` |  |
| `metal_gmem_draws` | U | `HakiosMetalCA.m` | `CONFIG_METAL_GMEM_DRAWS` |  |
| `metal_gmem_off` | U | `HakiosMetalCA.m` | `CONFIG_METAL_GMEM_OFF` |  |
| `metal_skip` | U | `HakiosMetalCA.m` | `CONFIG_METAL_SKIP` |  |
| `metal_trace` | U | `HakiosMetalCA.m` | `CONFIG_METAL_TRACE` |  |
| `metal_watch` | U | `inject.c` | `CONFIG_METAL_WATCH` |  |
| `panic_on_error_exit` | K | `kern_exit.c` | `CONFIG_PANIC_ON_ERROR_EXIT` |  |
| `proc_cpu` | K | `hakios.focaltech.c` | `CONFIG_PROC_CPU` |  |
| `procexit` | K | `kern_exit.c` | `CONFIG_PROCEXIT` |  |
| `root_apfs` | U | `init.c` | `CONFIG_ROOT_APFS` |  |
| `root_pause` | U | `init.c` | `CONFIG_ROOT_PAUSE` |  |
| `sb_delay` | U | `inject_sb.c` |  | xl (XL_SB_DELAY) |
| `switcher_wallpaper` | U | `inject_sb.c` | `CONFIG_SWITCHER_WALLPAPER` |  |
| `touch_bitbang` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_BITBANG` |  |
| `touch_diag` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_DIAG` |  |
| `touch_geniprobe` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_GENIPROBE` |  |
| `touch_panic_secs` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_PANIC_SECS` |  |
| `touch_reset_ms` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_RESET_MS` |  |
| `touch_selftest` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_SELFTEST` |  |
| `touch_trace` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_TRACE` |  |
| `touch_watch` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_WATCH` |  |
| `touch_wd_se` | K | `hakios.focaltech.c` | `CONFIG_TOUCH_WD_SE` |  |
| `var_hfs` | U | `init.c` | `CONFIG_VAR_HFS` |  |
| `var_store` | U | `init.c` | `CONFIG_VAR_STORE` |  |
| `wifi_a24` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_A24` |  |
| `wifi_bdf_elf` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BDF_ELF` |  |
| `wifi_bdf_fixed` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BDF_FIXED` |  |
| `wifi_bdf_support` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BDF_SUPPORT` |  |
| `wifi_board_cap` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOARD_CAP` |  |
| `wifi_board_chunk` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOARD_CHUNK` |  |
| `wifi_board_elf` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOARD_ELF` |  |
| `wifi_board_end` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOARD_END` |  |
| `wifi_board_pace` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOARD_PACE` |  |
| `wifi_board_strip` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOARD_STRIP` |  |
| `wifi_board_type` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOARD_TYPE` |  |
| `wifi_boot2_bare` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOOT2_BARE` |  |
| `wifi_boot2_cal` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOOT2_CAL` |  |
| `wifi_boot2_wait` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_BOOT2_WAIT` |  |
| `wifi_cal_delay` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CAL_DELAY` |  |
| `wifi_cal_done` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CAL_DONE` |  |
| `wifi_cal_download` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CAL_DOWNLOAD` |  |
| `wifi_cal_file` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CAL_FILE` |  |
| `wifi_cal_first` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CAL_FIRST` |  |
| `wifi_cal_report` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CAL_REPORT` |  |
| `wifi_cal_restore` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CAL_RESTORE` |  |
| `wifi_ceq40` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CEQ40` |  |
| `wifi_cfg_add13` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CFG_ADD13` |  |
| `wifi_cfg_dumprd` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CFG_DUMPRD` |  |
| `wifi_cfg_noshadow` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CFG_NOSHADOW` |  |
| `wifi_cfg_shadow` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CFG_SHADOW` |  |
| `wifi_cfg_topaz` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CFG_TOPAZ` |  |
| `wifi_cfg_vendor` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CFG_VENDOR` |  |
| `wifi_credit` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CREDIT` |  |
| `wifi_ctxdump` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_CTXDUMP` |  |
| `wifi_daemon_client` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_DAEMON_CLIENT` |  |
| `wifi_db127` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_DB127` |  |
| `wifi_dump_pool` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_DUMP_POOL` |  |
| `wifi_early` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_EARLY` |  |
| `wifi_feature_list` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_FEATURE_LIST` |  |
| `wifi_forced_relink` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_FORCED_RELINK` |  |
| `wifi_full_restart` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_FULL_RESTART` |  |
| `wifi_fw` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_FW` |  |
| `wifi_grant` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_GRANT` |  |
| `wifi_ind_extra` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_IND_EXTRA` |  |
| `wifi_init_cmdid` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_INIT_CMDID` |  |
| `wifi_keep_pool` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_KEEP_POOL` |  |
| `wifi_m3` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_M3` |  |
| `wifi_m3_at` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_M3_AT` |  |
| `wifi_m3_info` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_M3_INFO` |  |
| `wifi_m3dump` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_M3DUMP` |  |
| `wifi_mac_cal` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MAC_CAL` |  |
| `wifi_mem_align` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MEM_ALIGN` |  |
| `wifi_mem_build` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MEM_BUILD` |  |
| `wifi_mem_empty` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MEM_EMPTY` |  |
| `wifi_mem_real` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MEM_REAL` |  |
| `wifi_mem_shift` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MEM_SHIFT` |  |
| `wifi_mem_type` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MEM_TYPE` |  |
| `wifi_mem_wait` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MEM_WAIT` |  |
| `wifi_mission_reinit` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MISSION_REINIT` |  |
| `wifi_mission_retry` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MISSION_RETRY` |  |
| `wifi_mode_after` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MODE_AFTER` |  |
| `wifi_mode_nowait` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MODE_NOWAIT` |  |
| `wifi_mode_raw` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MODE_RAW` |  |
| `wifi_msa_first` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MSA_FIRST` |  |
| `wifi_msa_info` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MSA_INFO` |  |
| `wifi_msa_post` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MSA_POST` |  |
| `wifi_msa_ready` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MSA_READY` |  |
| `wifi_msa_try` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_MSA_TRY` |  |
| `wifi_no_return` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_NO_RETURN` |  |
| `wifi_noboard` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_NOBOARD` |  |
| `wifi_noregdb` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_NOREGDB` |  |
| `wifi_off_before` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_OFF_BEFORE` |  |
| `wifi_ping` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_PING` |  |
| `wifi_pings` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_PINGS` |  |
| `wifi_pool_zero` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_POOL_ZERO` |  |
| `wifi_qdss` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_QDSS` |  |
| `wifi_qdss_at` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_QDSS_AT` |  |
| `wifi_qdss_size` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_QDSS_SIZE` |  |
| `wifi_qrtr_resume` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_QRTR_RESUME` |  |
| `wifi_rail_cycle` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_RAIL_CYCLE` |  |
| `wifi_rddm` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_RDDM` |  |
| `wifi_rddm_etb` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_RDDM_ETB` |  |
| `wifi_rddm_vec` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_RDDM_VEC` |  |
| `wifi_reglog` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_REGLOG` |  |
| `wifi_relaunch` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_RELAUNCH` |  |
| `wifi_relink` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_RELINK` |  |
| `wifi_rereg_delay` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_REREG_DELAY` |  |
| `wifi_revive` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_REVIVE` |  |
| `wifi_rx_slots` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_RX_SLOTS` |  |
| `wifi_scan_kb` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_SCAN_KB` |  |
| `wifi_seg0` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_SEG0` |  |
| `wifi_seg1` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_SEG1` |  |
| `wifi_skip_bdf` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_SKIP_BDF` |  |
| `wifi_skip_cap` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_SKIP_CAP` |  |
| `wifi_skip_m3` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_SKIP_M3` |  |
| `wifi_skip_regdb` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_SKIP_REGDB` |  |
| `wifi_syserr` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_SYSERR` |  |
| `wifi_tail` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_TAIL` |  |
| `wifi_tlv_report` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_TLV_REPORT` |  |
| `wifi_txn_skip` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_TXN_SKIP` |  |
| `wifi_vayu_seq` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_VAYU_SEQ` |  |
| `wifi_vendor_init` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_VENDOR_INIT` |  |
| `wifi_vendor_seq` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_VENDOR_SEQ` |  |
| `wifi_vendor_windows` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_VENDOR_WINDOWS` |  |
| `wifi_wmi_init_first` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_WMI_INIT_FIRST` |  |
| `wifi_wmi_nowait` | K | `hakios.wifi_pcie.c` | `CONFIG_WIFI_WMI_NOWAIT` |  |
