#include "wireless.h"

#include "lvgl/lvgl.h"

#include "src/gui/audio/dacpage.h"
#include "src/gui/wireless/airplay.h"
#include "src/gui/bluetooth/btsettings.h"
#include "src/gui/wireless/dlna.h"
#include "src/gui/shell/gridpage.h"
#include "src/gui/wireless/sonixlink.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/wireless/wifisettings.h"
#include "src/gui/wireless/wifitransfer.h"

lv_obj_t *wireless_screen;

void wireless_init(gui_config_t *cfg) {
	// R1 fork 1.5.3: in this order. Wi-Fi transfer is back here, the same page
	// the File Manager's transfer button opens; the File Manager itself is on
	// the More page again.
	const grid_entry_t entries[] = {
		{"wi_fi", &icon_menu_wifi_settings, &wifisettings_screen, NULL},
		{"bluetooth", &icon_menu_bluetooth, &btsettings_screen, NULL},
		{"wifitransfer_title", &icon_menu_wifi_transfer, &wifitransfer_screen, NULL},
		{"dac_wired", &icon_menu_dac, &dacpage_screen, NULL},
		{"airplay", &icon_menu_airplay, &airplay_screen, NULL},
		{"dlna", &icon_menu_dlna, &dlna_screen, NULL},
	};

	// Two columns and three rows' worth of tile, like the Music section, so a
	// tile here is exactly the size of a tile there.
	gridpage_build(wireless_screen, cfg, entries, (int)(sizeof(entries) / sizeof(entries[0])), 2, 3, true);

	settingsrow_title(wireless_screen, cfg, "wireless");
}
