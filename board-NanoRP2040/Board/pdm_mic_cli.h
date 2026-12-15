// pdm_mic_cli.h — CLI word reporting the onboard PDM mic's capture window,
// for bench/in-shell testing the real bare-metal PIO/DMA capture path.

#ifndef PDM_MIC_CLI_H_
#define PDM_MIC_CLI_H_

void mic_level_cli(void);
void mic_dma_stats_cli(void);
void mic_scope_mirror_cli(void);
void mic_average_cli(void);
void mic_rawminmax_cli(void);
void mic_fft_start_cli(void);
void mic_fft_dump_cli(void);
void mic_fft_scan_cli(void);
void mic_fft_scan_dump_cli(void);
void dtmf_read_cli(void);
void dtmf_durations_cli(void);
void dtmf_calibrate_cli(void);
void dtmf_level_cli(void);

#endif
