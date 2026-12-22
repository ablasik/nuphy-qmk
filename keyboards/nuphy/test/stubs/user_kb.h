/* Shared stub user_kb.h for host executor tests: the board's real header pulls in
 * usb_main.h and the full QMK stack. Values mirror the real board header. */
#pragma once
#include "quantum.h"

#define LINK_RF_24 0
#define LINK_BT_1  1
#define LINK_BT_2  2
#define LINK_BT_3  3
#define LINK_USB   4

#define RF_CONNECT 3
#define CMD_SET_LINK 0XC0

typedef struct {
    uint8_t link_mode;
    uint8_t rf_state;
    uint8_t rf_channel;
    uint8_t ble_channel;
} DEV_INFO_STRUCT;

typedef struct {
    int LINK[4];
} led_index_t;

extern DEV_INFO_STRUCT dev_info;
extern uint8_t         rf_sw_temp;
extern led_index_t     led_idx;

void    set_link_mode(void);
void    break_all_key(void);
uint8_t uart_send_cmd(uint8_t cmd, uint8_t ack_cnt, uint8_t delayms);
