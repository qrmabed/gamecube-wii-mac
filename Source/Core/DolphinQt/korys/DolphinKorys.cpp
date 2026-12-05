// korys kool konsoles: the GameCube and Wii apps' own pieces.
#include "DolphinKorys.h"

#include <QAction>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IniFile.h"
#include "Core/ActionReplay.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/KorysSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/ConfigManager.h"
#include "Core/GeckoCodeConfig.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/GCPadEmu.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "DiscIO/Enums.h"
#include "DolphinQt/Settings.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/InputConfig.h"
#include "UICommon/GameFile.h"
#include "VideoCommon/GraphicsModSystem/Config/GraphicsMod.h"
#include "VideoCommon/GraphicsModSystem/Config/GraphicsModGroup.h"
#include "VideoCommon/VideoConfig.h"

namespace Korys
{
const QString& Slug()
{
  static const QString slug = [] {
    const QString s = Konsole::SlugFromEnv(QStringLiteral("gamecube"));
    return s == QStringLiteral("wii") ? s : QStringLiteral("gamecube");
  }();
  return slug;
}

const QString& Name()
{
  static const QString name = Slug() == QStringLiteral("wii") ? QStringLiteral("Wii") : QStringLiteral("GameCube");
  return name;
}

Konsole::GameInfo ReadDisc(const QString& path)
{
  Konsole::GameInfo info;
  const QString file = QFileInfo(path).fileName();
  UICommon::GameFile game(path.toStdString());
  if (!game.IsValid())
  {
    info.error = QStringLiteral("“%1” isn't a %2 game, or it's damaged.").arg(file, Name());
    return info;
  }
  const DiscIO::Platform platform = game.GetPlatform();
  const bool wii = DiscIO::IsWii(platform);
  if (Slug() == QStringLiteral("gamecube") && wii)
  {
    info.error = QStringLiteral("“%1” is a Wii game. Open it with the Wii app.").arg(file);
    return info;
  }
  if (Slug() == QStringLiteral("wii") && (platform == DiscIO::Platform::GameCubeDisc ||
                                          platform == DiscIO::Platform::Triforce))
  {
    info.error = QStringLiteral("“%1” is a GameCube game. Open it with the GameCube app.").arg(file);
    return info;
  }
  info.ok = true;
  info.name = QString::fromStdString(game.GetName(UICommon::GameFile::Variant::LongAndNotCustom));
  info.id = QString::fromStdString(game.GetGameID());

  // the disc's own banner (GameCube discs: 96×32; Wii discs carry none, the console glyph stands in)
  const UICommon::GameBanner& b = game.GetBannerImage();
  if (!b.empty())
    info.art = QImage(reinterpret_cast<const uchar*>(b.buffer.data()), int(b.width), int(b.height),
                      QImage::Format_ARGB32)
                   .copy()
                   .scaled(int(b.width) * 4, int(b.height) * 4, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
  return info;
}

QString Summary()
{
  const char* shaders[] = {"sync", "ubershaders", "hybrid", "async-skip"};
  const int mode = int(Config::Get(Config::GFX_SHADER_COMPILATION_MODE));
  return QStringLiteral("scale=%1x backend=%2 shaders=%3 vsync=%4 dualcore=%5")
      .arg(Config::Get(Config::GFX_EFB_SCALE))
      .arg(QString::fromStdString(Config::Get(Config::MAIN_GFX_BACKEND)))
      .arg(QLatin1String(mode >= 0 && mode < 4 ? shaders[mode] : "?"))
      .arg(Config::Get(Config::GFX_VSYNC) ? 1 : 0)
      .arg(Config::Get(Config::MAIN_CPU_THREAD) ? 1 : 0);
}
// ---- controllers ----------------------------------------------------------------------------------------------------

namespace
{
constexpr int PLAYERS = 4;

bool IsWii()
{
  return Slug() == QStringLiteral("wii");
}

InputConfig* PlayerConfig()
{
  return IsWii() ? Wiimote::GetConfig() : Pad::GetConfig();
}

// Buttons by position (common/DESIGN.md): bottom face = GameCube A, left = B, right = X, top = Y; sticks to sticks,
// triggers to the analog triggers. SDL names a gamepad's buttons by position ("Button S" = the bottom one) on every
// make of controller. Vertical stick axes: "+" is up in Dolphin's SDL names.
const std::vector<std::pair<const char*, const char*>> GC_LAYOUT = {
    {"Buttons/A", "`Button S`"},        {"Buttons/B", "`Button W`"},
    {"Buttons/X", "`Button E`"},        {"Buttons/Y", "`Button N`"},
    {"Buttons/Z", "`Shoulder R`"},      {"Buttons/Start", "`Start`"},
    {"Main Stick/Up", "`Left Y+`"},     {"Main Stick/Down", "`Left Y-`"},
    {"Main Stick/Left", "`Left X-`"},   {"Main Stick/Right", "`Left X+`"},
    {"Main Stick/Calibration", "100.00"},
    {"C-Stick/Up", "`Right Y+`"},       {"C-Stick/Down", "`Right Y-`"},
    {"C-Stick/Left", "`Right X-`"},     {"C-Stick/Right", "`Right X+`"},
    {"C-Stick/Calibration", "100.00"},
    {"Triggers/L", "`Trigger L`"},      {"Triggers/R", "`Trigger R`"},
    {"Triggers/L-Analog", "`Trigger L`"}, {"Triggers/R-Analog", "`Trigger R`"},
    {"D-Pad/Up", "`Pad N`"},            {"D-Pad/Down", "`Pad S`"},
    {"D-Pad/Left", "`Pad W`"},          {"D-Pad/Right", "`Pad E`"},
    {"Rumble/Motor", "`Motor`"},
};

// Wii Remote + Nunchuk (what most Wii games want): left stick = Nunchuk stick, right stick = the pointer (relative,
// so it stays where it was left; clicking the stick recentres it), A bottom, B on the right trigger (where the
// Remote's B trigger sits), Z/C on the left trigger/shoulder, shake on the right face button (Nunchuk shake: right
// shoulder), 1/2 the other face buttons, - / + / HOME the middle buttons.
const std::vector<std::pair<const char*, const char*>> WII_LAYOUT = {
    {"Buttons/A", "`Button S`"},          {"Buttons/B", "`Trigger R`"},
    {"Buttons/1", "`Button W`"},          {"Buttons/2", "`Button N`"},
    {"Buttons/-", "`Back`"},              {"Buttons/+", "`Start`"},
    {"Buttons/Home", "`Guide`"},
    {"D-Pad/Up", "`Pad N`"},              {"D-Pad/Down", "`Pad S`"},
    {"D-Pad/Left", "`Pad W`"},            {"D-Pad/Right", "`Pad E`"},
    {"IR/Up", "`Right Y+`"},              {"IR/Down", "`Right Y-`"},
    {"IR/Left", "`Right X-`"},            {"IR/Right", "`Right X+`"},
    {"IR/Recenter", "`Thumb R`"},         {"IR/Relative Input", "True"},
    {"Shake/X", "`Button E`"},            {"Shake/Y", "`Button E`"},
    {"Shake/Z", "`Button E`"},
    {"Rumble/Motor", "`Motor`"},
    {"Extension", "Nunchuk"},
    {"Nunchuk/Buttons/C", "`Shoulder L`"}, {"Nunchuk/Buttons/Z", "`Trigger L`"},
    {"Nunchuk/Stick/Up", "`Left Y+`"},    {"Nunchuk/Stick/Down", "`Left Y-`"},
    {"Nunchuk/Stick/Left", "`Left X-`"},  {"Nunchuk/Stick/Right", "`Left X+`"},
    {"Nunchuk/Stick/Calibration", "100.00"},
    {"Nunchuk/Shake/X", "`Shoulder R`"},  {"Nunchuk/Shake/Y", "`Shoulder R`"},
    {"Nunchuk/Shake/Z", "`Shoulder R`"},
};

Common::IniFile::Section Layout(const std::string& device)
{
  Common::IniFile::Section sec;
  sec.Set("Device", device);
  for (const auto& [key, value] : IsWii() ? WII_LAYOUT : GC_LAYOUT)
    sec.Set(key, std::string(value));
  return sec;
}

// a controller SDL knows the layout of (so "Button S" is its bottom face button)
bool IsGamepad(const ciface::Core::Device& d)
{
  return d.GetSource() == "SDL" && d.FindInput("Button S") != nullptr;
}

// a device that is a controller (not the keyboard/mouse): what the Controls menu lists
bool IsController(const ciface::Core::Device& d)
{
  const std::string src = d.GetSource();
  return src != "Quartz" && src != "XInput2" && src != "DInput" && src != "Win32" && src != "Pipe";
}

using Values = std::map<std::string, std::string>;
Values Saved(ControllerEmu::EmulatedController& c)
{
  Common::IniFile::Section sec;
  c.SaveConfig(&sec);
  Values v(sec.GetValues().begin(), sec.GetValues().end());
  v.erase("Device");
  return v;
}

std::unique_ptr<ControllerEmu::EmulatedController> Fresh(int i)
{
  if (IsWii())
    return std::make_unique<WiimoteEmu::Wiimote>(unsigned(i));
  return std::make_unique<GCPad>(unsigned(i));
}

enum class Kind
{
  Free,    // Dolphin's default (keyboard) or empty mapping: ours to fill
  Ours,    // our gamepad layout: ours to move to another gamepad when its own is gone
  Custom,  // the player changed it, or picked another kind of device for the slot: never touched
};

Kind Classify(int i)
{
  if (IsWii())
  {
    const WiimoteSource src = Config::Get(Config::GetInfoForWiimoteSource(i));
    if (src == WiimoteSource::Real)
      return Kind::Custom;  // the player chose a real Wii Remote for this slot
  }
  else
  {
    const SerialInterface::SIDevices si = Config::Get(Config::GetInfoForSIDevice(i));
    if (si != SerialInterface::SIDEVICE_NONE && si != SerialInterface::SIDEVICE_GC_CONTROLLER)
      return Kind::Custom;  // a GBA, bongos, the real-controller adapter, …
  }
  ControllerEmu::EmulatedController* c = PlayerConfig()->GetController(i);
  const Values now = [c] {
    const auto lock = ControllerEmu::EmulatedController::GetStateLock();
    return Saved(*c);
  }();
  auto t = Fresh(i);
  t->LoadDefaults(g_controller_interface);
  if (Saved(*t) == now)
    return Kind::Free;
  t->ControllerEmu::EmulatedController::LoadDefaults(g_controller_interface);  // an empty mapping
  if (Saved(*t) == now)
    return Kind::Free;
  Common::IniFile::Section ours = Layout(c->GetDefaultDevice().ToString());
  t->LoadConfig(&ours);
  return Saved(*t) == now ? Kind::Ours : Kind::Custom;
}

void Apply(int i, Common::IniFile::Section* sec)
{
  ControllerEmu::EmulatedController* c = PlayerConfig()->GetController(i);
  const auto lock = ControllerEmu::EmulatedController::GetStateLock();
  if (sec)
    c->LoadConfig(sec);
  else
    c->LoadDefaults(g_controller_interface);
  c->UpdateReferences(g_controller_interface);
}

struct Pads
{
  QPointer<Konsole::Home> home;
  std::vector<std::string> connected;        // the gamepads connected last time, in connection order
  std::map<std::string, std::string> names;  // device -> its own name ("DualSense Wireless Controller")
  std::map<std::string, int> seat;           // device -> its player slot, so it comes back there
};
Pads& ThePads()
{
  static Pads p;
  return p;
}

void Say(const QString& text)
{
  Pads& p = ThePads();
  if (p.home && p.home->isVisible())
    p.home->ShowStatus(text);
}

void UpdatePads()
{
  if (!g_controller_interface.IsInit() || PlayerConfig()->GetControllerCount() < PLAYERS)
    return;
  Pads& p = ThePads();

  std::vector<std::string> now;
  for (const auto& d : g_controller_interface.GetAllDevices())
  {
    if (!IsGamepad(*d))
      continue;
    ciface::Core::DeviceQualifier q;
    q.FromDevice(d.get());
    now.push_back(q.ToString());
    p.names[now.back()] = d->GetName();
  }
  auto here = [&now](const std::string& dev) { return std::ranges::find(now, dev) != now.end(); };

  std::array<Kind, PLAYERS> kind;
  std::array<std::string, PLAYERS> dev;
  for (int i = 0; i < PLAYERS; ++i)
  {
    kind[i] = Classify(i);
    dev[i] = PlayerConfig()->GetController(i)->GetDefaultDevice().ToString();
  }
  auto name = [&p](const std::string& d) { return QString::fromStdString(p.names[d]); };
  auto logLine = [&](int player, const std::string& d, const char* event) {
    Konsole::Log(QStringLiteral("controller player=%1 name=%2 event=%3")
                     .arg(player)
                     .arg(Konsole::Quote(name(d)), QLatin1String(event)));
  };

  bool mappings = false, settings = false;

  // gone: Player 1 falls back to the keyboard; the others keep their slot for when it comes back
  for (const std::string& old : p.connected)
  {
    if (here(old))
      continue;
    int player = -1;
    for (int i = 0; i < PLAYERS; ++i)
      if (dev[i] == old)
        player = i;
    logLine(player + 1, old, "disconnected");
    Say(QStringLiteral("%1 disconnected").arg(name(old)));
    if (player < 0)
      continue;
    p.seat[old] = player;
  }
  // Player 1 without its controller (pulled out, or not there when the app opens) plays on the keyboard
  if (kind[0] == Kind::Ours && !here(dev[0]))
  {
    p.seat[dev[0]] = 0;
    Apply(0, nullptr);
    kind[0] = Kind::Free;
    dev[0] = PlayerConfig()->GetController(0)->GetDefaultDevice().ToString();
    mappings = true;
  }

  // new: the next free player (its old one if that's free), never a slot the player set up himself
  std::set<std::string> seated;
  for (int i = 0; i < PLAYERS; ++i)
    if (here(dev[i]))
      seated.insert(dev[i]);
  auto open = [&](int i) { return kind[i] == Kind::Free || (kind[i] == Kind::Ours && !here(dev[i])); };
  for (const std::string& pad : now)
  {
    if (seated.contains(pad))
      continue;
    int target = -1;
    if (const auto it = p.seat.find(pad); it != p.seat.end() && open(it->second))
      target = it->second;
    for (int i = 0; i < PLAYERS && target < 0; ++i)
      if (kind[i] == Kind::Free)
        target = i;
    for (int i = 0; i < PLAYERS && target < 0; ++i)
      if (open(i))
        target = i;
    if (target < 0)
      continue;  // four players already
    Common::IniFile::Section layout = Layout(pad);
    Apply(target, &layout);
    kind[target] = Kind::Ours;
    dev[target] = pad;
    seated.insert(pad);
    p.seat[pad] = target;
    mappings = true;
    // plug the player's controller into the console
    if (IsWii())
    {
      const auto& info = Config::GetInfoForWiimoteSource(target);
      if (Config::Get(info) != WiimoteSource::Emulated)
      {
        Config::SetBaseOrCurrent(info, WiimoteSource::Emulated);
        settings = true;
      }
    }
    else
    {
      const auto& info = Config::GetInfoForSIDevice(target);
      if (Config::Get(info) == SerialInterface::SIDEVICE_NONE)
      {
        Config::SetBaseOrCurrent(info, SerialInterface::SIDEVICE_GC_CONTROLLER);
        settings = true;
      }
    }
  }

  for (const std::string& pad : now)
  {
    if (std::ranges::find(p.connected, pad) != p.connected.end())
      continue;
    int player = -1;
    for (int i = 0; i < PLAYERS; ++i)
      if (dev[i] == pad)
        player = i;
    logLine(player + 1, pad, "connected");
    if (player >= 0)
      Say(QStringLiteral("Player %1: %2").arg(player + 1).arg(name(pad)));
  }

  if (mappings)
    PlayerConfig()->SaveConfig();
  if (settings)
    SConfig::GetInstance().SaveSettings();
  p.connected = std::move(now);
}
}  // namespace

void StartControllers(Konsole::Home* home)
{
  ThePads().home = home;
  QObject::connect(&Settings::Instance(), &Settings::DevicesChanged, home, [] { UpdatePads(); });
  UpdatePads();
}

QStringList Players()
{
  QStringList out;
  if (!g_controller_interface.IsInit() || PlayerConfig()->GetControllerCount() < PLAYERS)
    return out;
  for (int i = 0; i < PLAYERS; ++i)
  {
    if (IsWii() ? Config::Get(Config::GetInfoForWiimoteSource(i)) != WiimoteSource::Emulated :
                  Config::Get(Config::GetInfoForSIDevice(i)) == SerialInterface::SIDEVICE_NONE)
      continue;
    const auto d = g_controller_interface.FindDevice(PlayerConfig()->GetController(i)->GetDefaultDevice());
    if (d && IsController(*d))
      out << QStringLiteral("Player %1: %2").arg(i + 1).arg(QString::fromStdString(d->GetName()));
  }
  return out;
}

bool Rumble()
{
  return Config::Get(Config::MAIN_KORYS_RUMBLE);
}

void SetRumble(bool on)
{
  Config::SetBase(Config::MAIN_KORYS_RUMBLE, on);
  SConfig::GetInstance().SaveSettings();
  if (!on && !IsWii() && Pad::GetConfig()->GetControllerCount() >= PLAYERS)
    for (int i = 0; i < PLAYERS; ++i)
      Pad::ResetRumble(i);  // stop a motor that is running right now
  Konsole::Log(QStringLiteral("rumble %1").arg(on ? QStringLiteral("on") : QStringLiteral("off")));
}

// ---- mods -----------------------------------------------------------------------------------------------------------

namespace
{
const QString CODE_SUFFIX = QStringLiteral(" (code)");

QString UserPath(unsigned int idx)
{
  return QString::fromStdString(File::GetUserPath(idx));  // ends in '/'
}
QString TexturesOn(const QString& id)
{
  return UserPath(D_HIRESTEXTURES_IDX) + id;
}
QString TexturesOff(const QString& id)  // switched-off texture packs wait here (Dolphin only reads Load/Textures)
{
  return UserPath(D_LOAD_IDX) + QStringLiteral("Textures (off)/") + id;
}
QString GraphicsMods(const QString& id)
{
  return UserPath(D_GRAPHICSMOD_IDX) + id;
}
std::string CodesIni(const QString& id)
{
  return File::GetUserPath(D_GAMESETTINGS_IDX) + id.toStdString() + ".ini";
}

QStringList SubFolders(const QString& dir)
{
  QStringList l = QDir(dir).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
  l.removeAll(QStringLiteral("__MACOSX"));
  return l;
}

// every file and folder under dir, at most `depth` levels down (symlinks not followed)
template <typename Fn>
void Walk(const QString& dir, int depth, Fn fn)
{
  const int base = QDir::cleanPath(dir).count(QLatin1Char('/'));
  QDirIterator it(dir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::NoSymLinks,
                  QDirIterator::Subdirectories);
  int n = 0;
  while (it.hasNext() && n++ < 50000)
  {
    const QString path = it.next();
    if (QDir::cleanPath(path).count(QLatin1Char('/')) - base > depth)
      continue;
    if (!fn(it.fileInfo()))
      return;
  }
}

QString FindFolderNamed(const QString& dir, const QStringList& names, int depth)
{
  QString found;
  Walk(dir, depth, [&](const QFileInfo& fi) {
    if (fi.isDir() && names.contains(fi.fileName(), Qt::CaseInsensitive))
      found = fi.filePath();
    return found.isEmpty();
  });
  return found;
}

bool Has(const QString& dir, const QStringList& suffixes, const QString& exactName = {})
{
  bool yes = false;
  Walk(dir, 8, [&](const QFileInfo& fi) {
    yes = fi.isFile() && (suffixes.contains(fi.suffix().toLower()) ||
                          (!exactName.isEmpty() && fi.fileName().compare(exactName, Qt::CaseInsensitive) == 0));
    return !yes;
  });
  return yes;
}

bool CopyTree(const QString& from, const QString& to)
{
  if (!QDir().mkpath(to))
    return false;
  const QDir src(from);
  QDirIterator it(from, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::NoSymLinks,
                  QDirIterator::Subdirectories);
  while (it.hasNext())
  {
    const QString path = it.next();
    const QString rel = src.relativeFilePath(path);
    if (rel.startsWith(QStringLiteral("__MACOSX")) || it.fileName() == QStringLiteral(".DS_Store"))
      continue;
    const QString dst = to + QLatin1Char('/') + rel;
    if (it.fileInfo().isDir())
    {
      if (!QDir().mkpath(dst))
        return false;
    }
    else
    {
      QFile::remove(dst);
      if (!QFile::copy(path, dst))
        return false;
    }
  }
  return true;
}

// a game id in a name: "GALE01", "GALE01.txt", "GALE01.ini", "GALE01.zip"
QString IdIn(QString name)
{
  for (const char* ext : {".txt", ".ini", ".zip"})
    if (name.endsWith(QLatin1String(ext), Qt::CaseInsensitive))
      name.chop(4);
  return name.toUpper();
}
bool IsIdOf(const QString& name, const QString& id)
{
  const QString n = IdIn(name);
  return !id.isEmpty() && (n == id.toUpper() || (n.size() == 3 && n == id.left(3).toUpper()));
}

// The mod's name: its folder / file name; a folder named after the game takes the name of the folder (or zip) it
// came in ("HD Pack/GALE01" -> "HD Pack").
QString ModName(const QString& path, const QString& id)
{
  const QFileInfo fi(path);
  QString n = fi.isDir() ? fi.fileName() : fi.completeBaseName();
  if (IsIdOf(n, id))
  {
    const QString parent = fi.dir().dirName();
    n = (parent.isEmpty() || parent == QStringLiteral("unpack")) ? QStringLiteral("Mod") : parent;
  }
  n.replace(QLatin1Char('/'), QLatin1Char('-')).replace(QLatin1Char(':'), QLatin1Char('-'));
  n = n.trimmed();
  return n.isEmpty() || n.startsWith(QLatin1Char('.')) ? QStringLiteral("Mod") : n;
}

struct Codes
{
  std::string path;
  Common::IniFile local;
  std::vector<Gecko::GeckoCode> gecko;
  std::vector<ActionReplay::ARCode> ar;

  explicit Codes(const QString& id) : path(CodesIni(id))
  {
    // like Dolphin's own cheat lists: the user's codes live in GameSettings/<id>.ini, next to the shipped defaults
    local.Load(path);
    const Common::IniFile defaults = SConfig::LoadDefaultGameIni(id.toStdString(), std::nullopt);
    gecko = Gecko::LoadCodes(defaults, local);
    ar = ActionReplay::LoadCodes(defaults, local);
  }
  void Save()
  {
    Gecko::SaveCodes(local, gecko);
    ActionReplay::SaveCodes(&local, ar);
    File::CreateFullPath(path);
    local.Save(path);
  }
};

// Adds the codes of a dropped code file; returns how many. The file's own on/off list is kept; a file that switches
// none on gets all of its codes switched on (that's what dropping it means).
int AddCodes(Codes& codes, const QString& file)
{
  Common::IniFile drop;
  if (!drop.Load(file.toStdString()))
    return 0;
  const Common::IniFile none;
  std::vector<Gecko::GeckoCode> g = Gecko::LoadCodes(none, drop);
  std::vector<ActionReplay::ARCode> a = ActionReplay::LoadCodes(none, drop);
  std::vector<std::string> lines, more;
  drop.GetLines("Gecko_Enabled", &lines);
  drop.GetLines("ActionReplay_Enabled", &more);
  const bool saysWhich = !lines.empty() || !more.empty();
  for (auto& code : g)
  {
    code.user_defined = true;
    code.default_enabled = false;
    code.enabled = saysWhich ? code.enabled : true;
    std::erase_if(codes.gecko, [&](const auto& c) { return c.user_defined && c.name == code.name; });
    codes.gecko.push_back(code);
  }
  for (auto& code : a)
  {
    code.user_defined = true;
    code.default_enabled = false;
    code.enabled = saysWhich ? code.enabled : true;
    std::erase_if(codes.ar, [&](const auto& c) { return c.user_defined && c.name == code.name; });
    codes.ar.push_back(code);
  }
  return int(g.size() + a.size());
}

QString InstallCodes(const QStringList& files, const QString& label, const Konsole::Recent& game)
{
  Codes codes(game.id);
  int added = 0;
  for (const QString& f : files)
    added += AddCodes(codes, f);
  if (added == 0)
    return QStringLiteral("!“%1” has no Gecko or Action Replay codes in it.").arg(label);
  codes.Save();
  return added == 1 ? QStringLiteral("Added 1 code from “%1” to %2.").arg(label, game.name) :
                      QStringLiteral("Added %1 codes from “%2” to %3.").arg(added).arg(label, game.name);
}

// Switches on (or off) every graphics mod in a folder, in Dolphin's own per-game list. Returns how many it found.
int SetGraphicsMod(const QString& id, const QString& folder, bool on)
{
  GraphicsModGroupConfig config(id.toStdString());
  config.Load();
  const QString prefix = QDir::cleanPath(folder) + QLatin1Char('/');
  int n = 0;
  for (GraphicsModConfig& mod : config.GetMods())
  {
    if (QDir::cleanPath(QString::fromStdString(mod.GetAbsolutePath())).startsWith(prefix))
    {
      mod.m_enabled = on;
      ++n;
    }
  }
  File::CreateFullPath(File::GetUserPath(D_CONFIG_IDX) + GRAPHICSMOD_CONFIG_DIR + "/");
  config.Save();
  return n;
}

QString Install(const QString& path, const Konsole::Recent& game)
{
  const QFileInfo fi(path);
  const QString label = fi.isDir() ? ModName(path, game.id) : fi.fileName();
  const QString notMod = QStringLiteral("!“%1” isn't a mod the %2 app can use. Texture packs, graphics mods and "
                                        "code files (.ini) work.")
                             .arg(fi.fileName(), Name());
  if (!fi.isDir())
  {
    if (fi.suffix().compare(QStringLiteral("ini"), Qt::CaseInsensitive) == 0)
      return InstallCodes({path}, fi.fileName(), game);
    return notMod;
  }

  const QString name = ModName(path, game.id);
  // graphics mod: a folder with Dolphin's metadata.json
  if (Has(path, {}, QStringLiteral("metadata.json")))
  {
    const QString dest = GraphicsMods(game.id) + QLatin1Char('/') + name;
    const bool replaced = QFileInfo::exists(dest);
    QDir(dest).removeRecursively();
    if (!CopyTree(path, dest))
      return QStringLiteral("!Couldn't copy “%1”. Is the disk full?").arg(name);
    if (SetGraphicsMod(game.id, dest, true) == 0)
    {
      QDir(dest).removeRecursively();
      return QStringLiteral("!Dolphin can't read the graphics mod “%1”.").arg(name);
    }
    return QStringLiteral("%1 the graphics mod “%2” %3 %4.")
        .arg(replaced ? QStringLiteral("Replaced") : QStringLiteral("Added"), name,
             replaced ? QStringLiteral("in") : QStringLiteral("to"), game.name);
  }
  // texture pack: pictures (the folder named after the game inside it, if there is one)
  if (Has(path, {QStringLiteral("png"), QStringLiteral("dds")}))
  {
    QString root = FindFolderNamed(path, {game.id, game.id.left(3)}, 4);
    if (root.isEmpty() || !Has(root, {QStringLiteral("png"), QStringLiteral("dds")}))
      root = path;
    const QString dest = TexturesOn(game.id) + QLatin1Char('/') + name;
    const QString off = TexturesOff(game.id) + QLatin1Char('/') + name;
    const bool replaced = QFileInfo::exists(dest) || QFileInfo::exists(off);
    QDir(dest).removeRecursively();
    QDir(off).removeRecursively();
    if (!CopyTree(root, dest))
      return QStringLiteral("!Couldn't copy “%1”. Is the disk full?").arg(name);
    return QStringLiteral("%1 the texture pack “%2” %3 %4.")
        .arg(replaced ? QStringLiteral("Replaced") : QStringLiteral("Added"), name,
             replaced ? QStringLiteral("in") : QStringLiteral("to"), game.name);
  }
  // a folder of code files
  QStringList inis;
  Walk(path, 4, [&](const QFileInfo& f) {
    if (f.isFile() && f.suffix().compare(QStringLiteral("ini"), Qt::CaseInsensitive) == 0)
      inis << f.filePath();
    return true;
  });
  if (!inis.isEmpty())
    return InstallCodes(inis, name, game);
  return notMod;
}

std::vector<Konsole::ModInfo> List(const Konsole::Recent& game)
{
  std::vector<Konsole::ModInfo> out;
  if (game.id.isEmpty())
    return out;
  for (const QString& n : SubFolders(TexturesOn(game.id)))
    out.push_back({n, true});
  for (const QString& n : SubFolders(TexturesOff(game.id)))
    out.push_back({n, false});
  const QStringList graphics = SubFolders(GraphicsMods(game.id));
  if (!graphics.isEmpty())
  {
    GraphicsModGroupConfig config(game.id.toStdString());
    config.Load();
    for (const QString& n : graphics)
    {
      const QString prefix = QDir::cleanPath(GraphicsMods(game.id) + QLatin1Char('/') + n) + QLatin1Char('/');
      bool on = false;
      for (const GraphicsModConfig& mod : config.GetMods())
        on |= mod.m_enabled && QDir::cleanPath(QString::fromStdString(mod.GetAbsolutePath())).startsWith(prefix);
      out.push_back({n, on});
    }
  }
  if (File::Exists(CodesIni(game.id)))
  {
    Codes codes(game.id);
    for (const auto& c : codes.gecko)
      if (c.user_defined)
        out.push_back({QString::fromStdString(c.name) + CODE_SUFFIX, c.enabled});
    for (const auto& c : codes.ar)
      if (c.user_defined)
        out.push_back({QString::fromStdString(c.name) + CODE_SUFFIX, c.enabled});
  }
  return out;
}

void SetEnabled(const Konsole::Recent& game, const QString& mod, bool on)
{
  if (mod.endsWith(CODE_SUFFIX))
  {
    const std::string name = mod.chopped(CODE_SUFFIX.size()).toStdString();
    Codes codes(game.id);
    for (auto& c : codes.gecko)
      if (c.user_defined && c.name == name)
        c.enabled = on;
    for (auto& c : codes.ar)
      if (c.user_defined && c.name == name)
        c.enabled = on;
    codes.Save();
    return;
  }
  // a texture pack moves between Load/Textures (read by Dolphin) and "Textures (off)"
  const QString from = (on ? TexturesOff(game.id) : TexturesOn(game.id)) + QLatin1Char('/') + mod;
  const QString to = (on ? TexturesOn(game.id) : TexturesOff(game.id)) + QLatin1Char('/') + mod;
  if (QFileInfo(from).isDir())
  {
    QDir().mkpath(QFileInfo(to).path());
    QDir(to).removeRecursively();
    QDir().rename(from, to);
  }
  // a graphics mod is switched in Dolphin's own list
  const QString graphics = GraphicsMods(game.id) + QLatin1Char('/') + mod;
  if (QFileInfo(graphics).isDir())
    SetGraphicsMod(game.id, graphics, on);
}

// The game a dropped mod names by itself: a folder or file named after one of the games under Played Recently
// (full game id, or the 3-letter one texture packs use for every region).
QString GameIdOf(const QString& path)
{
  QStringList names;
  const QFileInfo fi(path);
  names << fi.fileName();
  if (fi.isDir())
  {
    Walk(path, 4, [&](const QFileInfo& f) {
      names << f.fileName();
      return true;
    });
  }
  else if (fi.suffix().compare(QStringLiteral("zip"), Qt::CaseInsensitive) == 0)
  {
    QProcess unzip;
    unzip.start(QStringLiteral("unzip"), {QStringLiteral("-Z1"), path});
    if (unzip.waitForFinished(5000))
      for (const QString& entry : QString::fromUtf8(unzip.readAllStandardOutput()).split(QLatin1Char('\n')))
        names << entry.split(QLatin1Char('/'), Qt::SkipEmptyParts);
  }
  QFile f(UserPath(D_USER_IDX) + QStringLiteral("home/recent.json"));
  if (!f.open(QIODevice::ReadOnly))
    return {};
  QStringList ids;
  for (const QJsonValue& v : QJsonDocument::fromJson(f.readAll()).array())
    ids << v.toObject().value(QStringLiteral("id")).toString();
  for (const QString& id : ids)  // the full id first, then the region-free one
    for (const QString& n : names)
      if (IdIn(n) == id.toUpper())
        return id;
  for (const QString& id : ids)
    for (const QString& n : names)
      if (IsIdOf(n, id))
        return id;
  return {};
}
}  // namespace

Konsole::Mods ModSupport()
{
  Konsole::Mods m;
  m.kinds = QStringLiteral("texture packs, graphics mods and codes");
  m.fileTypes = {QStringLiteral("ini")};
  m.gameIdOf = GameIdOf;
  m.install = Install;
  m.list = List;
  m.setEnabled = SetEnabled;
  m.folder = [](const Konsole::Recent& game) {
    for (const QString& dir : {TexturesOn(game.id), GraphicsMods(game.id)})
      if (QFileInfo(dir).isDir())
        return dir;
    if (File::Exists(CodesIni(game.id)))
      return UserPath(D_GAMESETTINGS_IDX);
    return TexturesOn(game.id);
  };
  return m;
}

// ---- test aids (sophia's hidden test screen; nothing happens unless these are set) ----------------------------------

void StartTestHooks(Konsole::Home* home, QMainWindow* window)
{
  // KONSOLE_TEST_ACTION=<s>:<menu item>[,<s>:<menu item>…]: picks those menu bar items at those times
  for (const QString& step : qEnvironmentVariable("KONSOLE_TEST_ACTION").split(QLatin1Char(','), Qt::SkipEmptyParts))
  {
    const int colon = step.indexOf(QLatin1Char(':'));
    const QString item = step.mid(colon + 1);
    QTimer::singleShot(step.left(colon).toInt() * 1000, window, [window, item] {
      for (QAction* top : window->menuBar()->actions())
      {
        if (!top->menu())
          continue;
        emit top->menu()->aboutToShow();
        for (QAction* a : top->menu()->actions())
          if (a->text() == item)
          {
            Konsole::Log(QStringLiteral("test action=%1 enabled=%2").arg(Konsole::Quote(item)).arg(a->isEnabled() ? 1 : 0));
            a->trigger();
            return;
          }
      }
    });
  }
  // KONSOLE_TEST_MENUBAR=<s>: log every menu bar item after that many seconds (5 if not a number), and show the bar
  // (on Linux it is hidden otherwise)
  if (!qEnvironmentVariableIsEmpty("KONSOLE_TEST_MENUBAR"))
  {
    const int at = std::max(qEnvironmentVariableIntValue("KONSOLE_TEST_MENUBAR"), 5);
    QTimer::singleShot(at * 1000, window, [window] {
      QMenuBar* bar = window->menuBar();
      for (QAction* top : bar->actions())
      {
        QMenu* menu = top->menu();
        if (!menu)
          continue;
        emit menu->aboutToShow();  // the Game and Controls menus fill themselves when opened
        for (QAction* a : menu->actions())
          Konsole::Log(QStringLiteral("test menu=%1 item=%2 keys=%3 enabled=%4 checked=%5")
                           .arg(Konsole::Quote(top->text()), Konsole::Quote(a->isSeparator() ? QStringLiteral("---") : a->text()),
                                a->shortcut().toString(QKeySequence::PortableText))
                           .arg(a->isEnabled() ? 1 : 0)
                           .arg(a->isChecked() ? 1 : 0));
      }
      bar->show();
    });
  }
  // KONSOLE_TEST_MOD=<file or folder>|<x>,<y>: drops it on Home at x,y (window pixels) after 8 s
  const QStringList mod = qEnvironmentVariable("KONSOLE_TEST_MOD").split(QLatin1Char('|'));
  if (mod.size() == 2)
  {
    QTimer::singleShot(8000, home, [home, mod] {
      const QStringList xy = mod[1].split(QLatin1Char(','));
      auto* data = new QMimeData;
      data->setUrls({QUrl::fromLocalFile(mod[0])});
      const QPointF at(xy.value(0).toDouble(), xy.value(1).toDouble());
      QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, data, Qt::LeftButton, Qt::NoModifier);
      QCoreApplication::sendEvent(home, &enter);
      QDragMoveEvent move(at.toPoint(), Qt::CopyAction, data, Qt::LeftButton, Qt::NoModifier);
      QCoreApplication::sendEvent(home, &move);
      QDropEvent drop(at, Qt::CopyAction, data, Qt::LeftButton, Qt::NoModifier);
      QCoreApplication::sendEvent(home, &drop);
      data->deleteLater();
    });
  }
  // KONSOLE_TEST_MODOFF=<tile index>|<mod name>: switches that mod off after 12 s, the way the tile menu does
  const QStringList off = qEnvironmentVariable("KONSOLE_TEST_MODOFF").split(QLatin1Char('|'));
  if (off.size() == 2)
  {
    QTimer::singleShot(12000, home, [off] {
      QFile f(UserPath(D_USER_IDX) + QStringLiteral("home/recent.json"));
      if (!f.open(QIODevice::ReadOnly))
        return;
      const QJsonObject o = QJsonDocument::fromJson(f.readAll()).array().at(off[0].toInt()).toObject();
      const Konsole::Recent game{o.value(QStringLiteral("path")).toString(), o.value(QStringLiteral("name")).toString(),
                                 o.value(QStringLiteral("id")).toString()};
      SetEnabled(game, off[1], false);
      for (const Konsole::ModInfo& m : List(game))
        Konsole::Log(QStringLiteral("test mod=%1 on=%2").arg(Konsole::Quote(m.name)).arg(m.enabled ? 1 : 0));
    });
  }
  // KONSOLE_TEST_MENU=<x>,<y>: right-clicks Home there after 16 s (the tile menu stays open for a screenshot)
  const QStringList menu = qEnvironmentVariable("KONSOLE_TEST_MENU").split(QLatin1Char(','));
  if (menu.size() == 2)
  {
    QTimer::singleShot(16000, home, [home, menu] {
      const QPoint at(menu[0].toInt(), menu[1].toInt());
      QCoreApplication::postEvent(home, new QContextMenuEvent(QContextMenuEvent::Mouse, at, home->mapToGlobal(at)));
    });
  }
}
}  // namespace Korys
