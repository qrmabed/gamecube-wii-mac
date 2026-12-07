// korys kool konsoles: the shared home screen for the Qt-based apps (GameCube, Wii, PS2, DS, 3DS).
// Look and behaviour follow common/DESIGN.md; only the Theme differs between apps.
// Everything is drawn by hand (no style sheets), so the host emulator's own styling can't change it.
#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantAnimation>
#include <QWidget>

class QMainWindow;
class QMenuBar;

#include <functional>
#include <vector>

namespace Konsole
{
enum class Glyph
{
  Disc,     // Xbox
  Plus,     // Switch
  Cube,     // GameCube
  Ring,     // Wii
  Tower,    // PS2
  Screens,  // DS
  Screens3D,// 3DS
  Wide      // PSP
};

struct Theme
{
  QString app;               // "GameCube": shown everywhere
  QString slug;              // "gamecube": log tag, release prefix, log folder
  QColor ink, panel, accent, accent2;
  QColor ok;                 // the status line when all went well (errors are Alert())
  QString article = QStringLiteral("a");     // "a GameCube", "an Xbox"
  Glyph glyph = Glyph::Disc;
  QString hint;              // ".iso / .rvz / .gcm / .ciso"
  QStringList extensions;    // lower case, no dot
};

// The theme for an app, by slug (gamecube, wii, ps2, ds, 3ds, psp, xbox, switch).
Theme ThemeFor(const QString& slug);
// Which app this is: the launcher sets KONSOLE_SLUG (one emulator can serve two apps: GameCube and Wii).
QString SlugFromEnv(const QString& fallback);
const QColor& Text();
const QColor& Dim();
const QColor& Alert();

// Draw the console's glyph into rect (also used for the app icon at build time).
// `backdrop` = the colour behind it (the 3DS glyph fills its top screen with it to sit in front of its "depth" line).
void DrawGlyph(class QPainter& p, const QRectF& rect, const Theme& theme, const QColor& backdrop = QColor());

// What the host emulator reports about a file. Runs on a worker thread.
struct GameInfo
{
  bool ok = false;
  QString name;   // as the game calls itself
  QString id;     // the console's own title id / game code
  QImage art;     // the game's own icon/banner; may be null
  QString error;  // why not, in plain words, when !ok
};

// The play log: "[slug] text" on stdout (the launcher keeps and uploads it).
void SetLogTag(const QString& slug);
void Log(const QString& line);
QString Quote(QString s);

// -1 when unknown (not a Mac), else macOS thermal state 0 nominal .. 3 critical.
int Heat();

// Samples the host's frame rate once a second and logs a perf line every 10 s while a game runs.
class Perf : public QObject
{
public:
  using Sample = std::function<double()>;          // game frames per second right now
  using Summary = std::function<QString()>;        // "scale=2x backend=Metal ..."
  void Start(const QString& title, Sample sample, Summary summary);
  void Stop();
  bool Running() const { return m_timer.isActive(); }

private:
  QTimer m_timer;
  QElapsedTimer m_clock;
  QString m_title;
  Sample m_sample;
  Summary m_summary;
  std::vector<double> m_window;
};
Perf& ThePerf();

struct Recent
{
  QString path, name, id;
  qint64 played = 0;
};

// Mods (common/DESIGN.md, "Mods"): what this console's mods are and where they go. Leave install empty when the
// console takes none. Every callback runs on the UI thread except install (a worker thread: it may copy a lot).
struct ModInfo
{
  QString name;
  bool enabled = true;
};
struct Mods
{
  QString kinds;  // in messages: "texture packs and graphics mods"
  QStringList fileTypes;  // single-file mods this console takes, lower case, no dot ("pnach", "ips", "ini")
  // the game a dropped mod names by itself (a title id / game id among its folders), or empty if it doesn't
  std::function<QString(const QString& path)> gameIdOf;
  // install for this game (path = the dropped folder or file; zips are already unpacked by Home); returns the status
  // line ("Added the texture pack “HD Pack” to Zelda."), or an error starting with '!'
  std::function<QString(const QString& path, const Recent& game)> install;
  std::function<std::vector<ModInfo>(const Recent& game)> list;
  std::function<void(const Recent& game, const QString& mod, bool on)> setEnabled;
  std::function<QString(const Recent& game)> folder;  // "Show Mods in Finder"
};

// The family's Mac menu bar (common/DESIGN.md, "Menus"): the same menus, names and keys in every app. Leave a
// callback empty when the emulator can't do it: its item is left out (never shown greyed out for good).
struct MenuActions
{
  std::function<void()> about, settings, controllers;
  std::function<bool()> playing;            // the Game menu works only while a game runs
  std::function<bool()> paused;             // "Pause" / "Resume"
  std::function<void()> pause, restart, saveState, loadState, stop, fullScreen;
  std::function<QStringList()> players;     // "Player 1: DualSense Wireless Controller"
  std::function<bool()> rumble;             // empty = the console has no rumble
  std::function<void(bool)> setRumble;
};
// True when jungleLauncher opened the app with a game (KONSOLE_PLAY). The window then covers the whole screen with no
// frame (set up by InstallMenuBar, before the window is first shown) and the Mac's own full screen is never used.
bool FromLauncher();
// Makes `window` that covering window when the launcher opened the app; otherwise does nothing. Call it before the
// window is first shown; call it again right before that show if the app sets a size of its own in between.
void CoverWindow(class QWidget* window);

// Builds the menu bar into the window (on the Mac it becomes the top-of-screen menu bar, never inside the window).
QMenuBar* InstallMenuBar(QMainWindow* window, class Home* home, const MenuActions& actions);

class Home : public QWidget
{
  Q_OBJECT
public:
  using Reader = std::function<GameInfo(const QString& path)>;
  // An update / DLC / install handler: returns a status message when it took the file, else empty.
  using Extra = std::function<QString(const QString& path)>;

  Home(Theme theme, QString settingsDir, Reader reader, Extra extra = {}, QWidget* parent = nullptr);

  const Theme& theme() const { return m_theme; }
  void Refresh();                                   // re-read the recent list (call when a game ends)
  void ShowStatus(const QString& text, bool error = false, bool fade = true);
  void Play(const QString& path);                   // the same as a drop
  void SetBusy(bool busy) { m_busy = busy; update(); }
  void SetMods(Mods mods) { m_mods = std::move(mods); }
  void PickFile();                                  // File > Open Game…
  QString SettingsDir() const;                      // ~/Library/Application Support/<App>

signals:
  // After the launch animation: the host starts the game. `id`/`name` as read by the Reader.
  void LaunchRequested(const QString& path, const QString& name, const QString& id);

protected:
  void paintEvent(class QPaintEvent*) override;
  void dragEnterEvent(class QDragEnterEvent*) override;
  void dragMoveEvent(class QDragMoveEvent*) override;
  void dragLeaveEvent(class QDragLeaveEvent*) override;
  void dropEvent(class QDropEvent*) override;
  void mouseMoveEvent(class QMouseEvent*) override;
  void mousePressEvent(class QMouseEvent*) override;
  void contextMenuEvent(class QContextMenuEvent*) override;
  void leaveEvent(class QEvent*) override;
  void showEvent(class QShowEvent*) override;

private:
  struct Tile
  {
    Recent game;
    QImage art;
    bool exists = true;
    QRectF rect;
  };

  void Layout();
  void PaintHome(class QPainter& p);    // the drop panel, the message, the games played recently
  void PaintLaunch(class QPainter& p);  // the launch picture, over everything
  QRectF PanelRect() const;
  void SetHover(bool on);
  void Remember(const QString& path, const GameInfo& info);
  void SaveRecent(const std::vector<Recent>& list);
  std::vector<Recent> LoadRecent() const;
  QString ArtPath(const QString& id) const;
  void StartLaunch(const QString& path, const GameInfo& info);
  int TileAt(const QPointF& pos) const;
  bool IsGameFile(const QString& path) const;
  void InstallMod(const QString& path, const Recent& game);
  void Forget(const QString& path);

  Theme m_theme;
  QString m_dir;  // <settings>/home
  Reader m_reader;
  Extra m_extra;
  std::vector<Tile> m_tiles;
  int m_hoverTile = -1;
  int m_dropTile = -1;    // the tile a file is being dragged over (mods go to that game)
  Mods m_mods;
  bool m_hoverPanel = false;
  bool m_dragging = false;
  bool m_busy = false;

  QString m_status;
  bool m_statusError = false;
  QTimer m_statusTimer;
  QVariantAnimation m_statusFade;   // 0..1
  QVariantAnimation m_panelGrow;    // 1.0..1.03
  QVariantAnimation m_launchFade;   // 0..1
  QVariantAnimation m_launchPop;    // 0.6..1
  QImage m_launchArt;
  QImage m_glow;             // the soft glow behind the launch art, made once per size
  QSize m_glowFor;
  QString m_launchName;
  bool m_launching = false;
};
}  // namespace Konsole
