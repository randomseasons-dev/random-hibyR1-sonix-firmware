#ifndef BTRECEIVERPAGE_H
#define BTRECEIVERPAGE_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// Bluetooth receiver mode: a phone or a computer playing through this player.
//
// R1 fork 1.4.4: the Receiver tab of the Bluetooth page (btsettings.c). While
// it is receiving, the music is not this player's: the transport keys are sent
// over AVRCP to the machine the music is on.
//
// R1 fork 1.4.5: the receiver has its own On/Off switch at the top of the tab
// and keeps running in the background until that switch, the Bluetooth switch,
// or local playback turns it off; leaving asks nothing. The status bar's
// arrow-in icon shows it is on. Disconnect drops the phone and leaves the
// receiver on.

// Builds the switch, the receiver's labels, the codec button and Disconnect
// inside `parent`.
void btreceiverpanel_build(lv_obj_t *parent, gui_config_t *cfg);

// The tab became visible: the panel redraws and polls.
void btreceiverpanel_enter(void);

// The tab was hidden or the page left. Stops nothing: while the receiver is
// on the panel keeps polling, so a phone connecting later still streams.
void btreceiverpanel_exit(void);

// True while the receiver's switch is on.
bool btreceiverpanel_on(void);

// R1 fork 1.4.12: turns Bluetooth DAC off the way its switch does, before
// headphones are connected (the two cannot run together, and with DAC on the
// player also announces itself as a speaker, which headphones refuse). True
// when it was on.
bool btreceiverpanel_turn_off(void);

#endif /* BTRECEIVERPAGE_H */
