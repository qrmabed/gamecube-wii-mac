// korys kool konsoles: the GameCube and Wii apps' own settings (see common/DESIGN.md). Defined in MainSettings.cpp;
// kept out of MainSettings.h so changing them doesn't rebuild half of Dolphin.
#pragma once

#include "Common/Config/Config.h"

namespace Config
{
// Controls > Rumble: every controller's rumble, for the whole app (each controller's own Rumble mapping stays)
extern const Info<bool> MAIN_KORYS_RUMBLE;
}  // namespace Config
