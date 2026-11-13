#ifndef BOARD_CLI_H_
#define BOARD_CLI_H_

void show_sys(void);
void do_reboot(void);
void uf2_cli(void);   // bound to the common `update` CLI word — see board_cli.c

#endif
