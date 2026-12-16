// version.h - UnSpike's version and author, shared by unspike.exe (the screen
// window's title, --version), unspike-launcher.exe (window title, About),
// unspike-vpx.dll (PE VERSIONINFO) and register-vpx.exe.
#pragma once

#define UNSPIKE_VERSION_MAJOR 1
#define UNSPIKE_VERSION_MINOR 3
#define UNSPIKE_VERSION_PATCH 0

#define UNSPIKE_VERSION "1.3.0-beta.1"
#define UNSPIKE_AUTHOR "mGGk"
#define UNSPIKE_COPYRIGHT "Copyright (c) mGGk"

#define UNSPIKE_W_(s) L##s
#define UNSPIKE_W(s) UNSPIKE_W_(s)
// "UnSpike 1.3.0-beta.1 by mGGk", narrow and wide
#define UNSPIKE_NAME "UnSpike " UNSPIKE_VERSION " by " UNSPIKE_AUTHOR
#define UNSPIKE_WNAME UNSPIKE_W(UNSPIKE_NAME)
// The screen window's title. VPX 10.8's VideoCapUpdate copies it into a
// 32-byte buffer and looks that up with FindWindow, so the title has to be
// 31 characters or fewer, and the patcher writes this same string into the
// table script.
#define UNSPIKE_SCREEN_TITLE "UnSpike Screen"
#define UNSPIKE_SCREEN_WTITLE UNSPIKE_W(UNSPIKE_SCREEN_TITLE)
// The playfield panel (SPIKE display 2). Same 31-character limit as the main
// screen: the table copies this window onto the playfield LCD.
#define UNSPIKE_PLAYFIELD_TITLE "UnSpike Playfield"
#define UNSPIKE_PLAYFIELD_WTITLE UNSPIKE_W(UNSPIKE_PLAYFIELD_TITLE)
