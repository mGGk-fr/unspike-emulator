// version.h - UnSpike's version and author, shared by unspike.exe (the screen
// window's title, --version), unspike-launcher.exe (window title, About),
// unspike-vpx.dll (PE VERSIONINFO) and register-vpx.exe.
#pragma once

#define UNSPIKE_VERSION_MAJOR 0
#define UNSPIKE_VERSION_MINOR 1
#define UNSPIKE_VERSION_PATCH 0

#define UNSPIKE_VERSION "0.1.0"
#define UNSPIKE_AUTHOR "mGGk"
#define UNSPIKE_COPYRIGHT "Copyright (c) mGGk"

#define UNSPIKE_W_(s) L##s
#define UNSPIKE_W(s) UNSPIKE_W_(s)
// "UnSpike 0.1.0 by mGGk", narrow and wide
#define UNSPIKE_NAME "UnSpike " UNSPIKE_VERSION " by " UNSPIKE_AUTHOR
#define UNSPIKE_WNAME UNSPIKE_W(UNSPIKE_NAME)
