// korys kool konsoles: the GameCube and Wii apps' own pieces (one Dolphin, two apps; see common/DESIGN.md).
#pragma once
#include "KonsoleHome.h"

namespace Korys
{
// "gamecube" or "wii": which app this copy is (the launcher says so; a plain run is the GameCube app).
const QString& Slug();
// "GameCube" or "Wii".
const QString& Name();

// Reads a disc image / WAD: its name, game ID and the disc's own banner (no internet). A Wii game in the GameCube app (or the other way round) is turned away with a plain message.
Konsole::GameInfo ReadDisc(const QString& path);

// "scale=2x backend=Metal shaders=hybrid ...": the settings that matter for speed, for the play log.
QString Summary();
}  // namespace Korys
