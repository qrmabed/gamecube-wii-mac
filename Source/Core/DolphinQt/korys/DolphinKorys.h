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

// Controllers (common/DESIGN.md, "Controllers"): every gamepad the Mac sees becomes the next free player (GameCube
// controller ports 1-4 / Wii Remotes 1-4) with a by-position layout, at start and whenever one is plugged in or out.
// Only a player slot on its default (keyboard / empty) mapping or on our own layout is filled; a mapping the player
// changed in Controller Settings is kept. Call once the controller interface is up.
void StartControllers(Konsole::Home* home);
QStringList Players();  // "Player 1: DualSense Wireless Controller", one per connected controller
bool Rumble();          // Controls > Rumble (on by default, remembered)
void SetRumble(bool on);

// Mods (common/DESIGN.md, "Mods"): texture packs -> Load/Textures/<game id>/<mod>, graphics mods ->
// Load/GraphicMods/<game id>/<mod> (switched on in Dolphin's own list), Gecko / Action Replay code files (.ini) ->
// that game's GameSettings/<game id>.ini (each code switched with Dolphin's own on/off list).
Konsole::Mods ModSupport();

// Test aids for the hidden test screen (KONSOLE_TEST_MENUBAR / _MOD / _MODOFF / _MENU; see DolphinKorys.cpp).
void StartTestHooks(Konsole::Home* home, QMainWindow* window);
}  // namespace Korys
