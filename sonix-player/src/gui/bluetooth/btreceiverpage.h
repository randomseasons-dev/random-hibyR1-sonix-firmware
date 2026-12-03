#ifndef BTRECEIVERPAGE_H
#define BTRECEIVERPAGE_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

// Bluetooth receiver mode: a phone or a computer playing through this player.
//
// R1 fork 1.4.4: no longer a page of its own but the Receiver tab of the
// Bluetooth page (btsettings.c), which owns the leaving rules. While it is
// receiving, the music is not this player's: the transport keys are sent over
// AVRCP to the machine the music is on, and switching back to the Devices tab
// or leaving the page asks first -- walking out silences the room.

// Builds the receiver's labels and its codec button inside `parent`.
void btreceiverpanel_build(lv_obj_t *parent, gui_config_t *cfg);

// The tab became visible: the A2DP sink goes on and a connected phone is asked
// to stream. The panel polls only while it is shown.
void btreceiverpanel_enter(void);

// The tab was hidden or the page left: the stream stops and the sink goes off.
void btreceiverpanel_exit(void);

// True while the mode is running, which is when leaving has to ask.
bool btreceiverpanel_busy(void);

#endif /* BTRECEIVERPAGE_H */
