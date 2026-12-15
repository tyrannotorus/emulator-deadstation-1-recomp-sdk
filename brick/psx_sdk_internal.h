// Between the SDK's library files (psx_sdk.cpp, psx_disc.cpp): not for modules
#pragma once
#include "psx_sdk.h"

namespace deadstation::libs
{
void installDisc(const char *pluginId, const PsxSdkAddresses& addresses);
void discBlank();
// DEADSTATION_RAM_DUMP=FILE (a dev's tool): the PlayStation's RAM, as a movie starts (its player's code, for capture)
void ramDump();
}
