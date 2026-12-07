// korys kool konsoles: the shared home screen. See KonsoleHome.h and common/DESIGN.md.
#include "KonsoleHome.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QFutureWatcher>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QProcess>
#include <QTemporaryDir>
#include <QUrl>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <memory>
#include <cmath>
#include <cstdio>

#ifdef __APPLE__
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace Konsole
{
namespace
{
QString s_tag = QStringLiteral("konsole");
constexpr int kMaxRecent = 12;

QColor Hex(const char* s) { return QColor(QString::fromLatin1(s)); }

QFont Font(qreal px, int weight = QFont::Normal)
{
  QFont f;  // the system font (SF Pro on a Mac)
  f.setPixelSize(int(std::lround(px)));
  f.setWeight(QFont::Weight(weight));
  return f;
}

// A rounded rectangle of `size` grown by `spread`, blurred by `blur` (three box passes ≈ a gaussian), in `color` at
// `alpha`. The image is `size` + 2 × (spread + blur) big; draw it at -(spread + blur).
// Game art in a rounded box: near-square art fills it; banners and box covers are shown whole (centred).
void DrawArt(QPainter& p, const QRectF& r, qreal radius, const QImage& art, const QColor& panel, qreal dpr)
{
  QPainterPath clip;
  clip.addRoundedRect(r, radius, radius);
  p.save();
  p.setPen(Qt::NoPen);
  p.setBrush(panel);
  p.drawPath(clip);
  p.setClipPath(clip);
  const qreal ar = art.width() / qreal(std::max(1, art.height()));
  if (ar > 0.85 && ar < 1.18)
  {
    const QImage scaled = art.scaled((r.size() * dpr).toSize(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    QRectF src(0, 0, scaled.width(), scaled.height());
    const qreal want = r.width() / r.height();
    if (src.width() / src.height() > want)
      src = QRectF((src.width() - src.height() * want) / 2, 0, src.height() * want, src.height());
    else
      src = QRectF(0, (src.height() - src.width() / want) / 2, src.width(), src.width() / want);
    p.drawImage(r, scaled, src);
  }
  else
  {
    const QSizeF fit = QSizeF(art.size()).scaled(r.size(), Qt::KeepAspectRatio);
    const QRectF dst(r.center().x() - fit.width() / 2, r.center().y() - fit.height() / 2, fit.width(), fit.height());
    p.drawImage(dst, art.scaled((fit * dpr).toSize(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
  }
  p.restore();
}

QImage SoftGlow(QSize size, qreal radius, int spread, int blur, QColor color, qreal alpha)
{
  const int pad = spread + blur;
  const int W = size.width() + 2 * pad, H = size.height() + 2 * pad;
  std::vector<float> a(size_t(W) * size_t(H), 0.f), tmp(a.size());
  {
    QImage mask(W, H, QImage::Format_Alpha8);
    mask.fill(0);
    QPainter mp(&mask);
    mp.setRenderHint(QPainter::Antialiasing);
    mp.setPen(Qt::NoPen);
    mp.setBrush(Qt::black);
    mp.drawRoundedRect(QRectF(blur, blur, size.width() + 2 * spread, size.height() + 2 * spread), radius + spread,
                       radius + spread);
    mp.end();
    for (int y = 0; y < H; y++)
      for (int x = 0; x < W; x++)
        a[size_t(y) * W + x] = mask.constScanLine(y)[x] / 255.f;
  }
  const int r = std::max(1, blur / 3);
  for (int pass = 0; pass < 3; pass++)
  {
    for (int y = 0; y < H; y++)  // horizontal
    {
      float acc = 0;
      const float* row = &a[size_t(y) * W];
      float* out = &tmp[size_t(y) * W];
      for (int x = -r; x <= r; x++)
        acc += row[std::clamp(x, 0, W - 1)];
      for (int x = 0; x < W; x++)
      {
        out[x] = acc / float(2 * r + 1);
        acc += row[std::min(x + r + 1, W - 1)] - row[std::max(x - r, 0)];
      }
    }
    for (int x = 0; x < W; x++)  // vertical
    {
      float acc = 0;
      for (int y = -r; y <= r; y++)
        acc += tmp[size_t(std::clamp(y, 0, H - 1)) * W + x];
      for (int y = 0; y < H; y++)
      {
        a[size_t(y) * W + x] = acc / float(2 * r + 1);
        acc += tmp[size_t(std::min(y + r + 1, H - 1)) * W + x] - tmp[size_t(std::max(y - r, 0)) * W + x];
      }
    }
  }
  QImage img(W, H, QImage::Format_ARGB32_Premultiplied);
  for (int y = 0; y < H; y++)
  {
    QRgb* line = reinterpret_cast<QRgb*>(img.scanLine(y));
    for (int x = 0; x < W; x++)
    {
      const float v = std::clamp(a[size_t(y) * W + x] * float(alpha), 0.f, 1.f);
      line[x] = qPremultiply(qRgba(color.red(), color.green(), color.blue(), int(v * 255)));
    }
  }
  return img;
}
}  // namespace

const QColor& Text() { static QColor c = Hex("#F2F4F7"); return c; }
const QColor& Dim() { static QColor c = Hex("#8A8F9C"); return c; }
const QColor& Alert() { static QColor c = Hex("#FF5A5F"); return c; }

QString SlugFromEnv(const QString& fallback)
{
  const QString s = qEnvironmentVariable("KONSOLE_SLUG");
  return s.isEmpty() ? fallback : s;
}

Theme ThemeFor(const QString& slug)
{
  Theme t;
  t.slug = slug;
  auto set = [&](const char* app, const char* ink, const char* panel, const char* a, const char* a2, Glyph g,
                 const char* hint, std::initializer_list<const char*> exts) {
    QStringList ext;
    for (const char* e : exts)
      ext << QLatin1String(e);
    t.app = QString::fromUtf8(app);
    t.ink = Hex(ink); t.panel = Hex(panel); t.accent = Hex(a); t.accent2 = Hex(a2);
    t.glyph = g; t.hint = QString::fromUtf8(hint); t.extensions = ext;
    t.ok = t.accent;
  };
  if (slug == QLatin1String("gamecube"))
    set("GameCube", "#0D0B16", "#17142A", "#8C7BFF", "#5A47D6", Glyph::Cube, ".iso / .rvz / .gcm / .ciso",
        {"iso", "rvz", "gcm", "ciso", "gcz", "dol", "elf"});
  else if (slug == QLatin1String("wii"))
    set("Wii", "#0C1016", "#151B24", "#34BEED", "#E8EEF3", Glyph::Ring, ".iso / .rvz / .wbfs / .wad",
        {"iso", "rvz", "wbfs", "wad", "gcz", "wia", "dol", "elf"});
  else if (slug == QLatin1String("ps2"))
    set("PS2", "#07080F", "#12142A", "#3B66FF", "#9AA8FF", Glyph::Tower, ".iso / .chd / .cso / .bin",
        {"iso", "chd", "cso", "zso", "bin", "img", "gz", "elf"});
  else if (slug == QLatin1String("ds"))
    set("DS", "#0F1013", "#1A1C21", "#DDE3EA", "#4FA3FF", Glyph::Screens, ".nds", {"nds", "srl", "dsi", "ids"});
  else if (slug == QLatin1String("3ds"))
    set("3DS", "#120C0D", "#221617", "#FF3B4A", "#FF9AA1", Glyph::Screens3D, ".3ds / .cci / .cia / .3dsx",
        {"3ds", "cci", "cia", "3dsx", "cxi", "app", "elf", "axf"});
  else if (slug == QLatin1String("psp"))
    set("PSP", "#07080A", "#14161B", "#4C8DFF", "#BFD4FF", Glyph::Wide, ".iso / .cso / .chd / .pbp",
        {"iso", "cso", "chd", "pbp", "elf", "prx"});
  else if (slug == QLatin1String("switch"))
    set("Switch", "#0E0F13", "#171920", "#FF4655", "#19C3E6", Glyph::Plus, ".nsp / .xci", {"nsp", "xci", "nca", "nro"});
  else
  {
    set("Xbox", "#090E0A", "#121A13", "#96EB32", "#4FA82A", Glyph::Disc, ".iso", {"iso", "xiso"});
    t.article = QStringLiteral("an");
  }
  // red themes: "all good" must not look like an error
  if (slug == QLatin1String("switch"))
    t.ok = t.accent2;
  else if (slug == QLatin1String("3ds"))
    t.ok = Hex("#FFD3D6");
  else if (slug == QLatin1String("ps2") || slug == QLatin1String("ds"))
    t.ok = t.accent2;
  return t;
}

void DrawGlyph(QPainter& p, const QRectF& r, const Theme& th, const QColor& backdrop)
{
  p.save();
  p.setRenderHint(QPainter::Antialiasing);
  const qreal s = std::min(r.width(), r.height());
  const QPointF c = r.center();
  const qreal w = s * 0.12;  // stroke
  auto pen = [&](const QColor& col, qreal width) {
    QPen pe(col, width);
    pe.setCapStyle(Qt::RoundCap);
    pe.setJoinStyle(Qt::RoundJoin);
    return pe;
  };
  switch (th.glyph)
  {
  case Glyph::Plus:
  {
    p.setPen(Qt::NoPen);
    p.setBrush(th.accent);
    p.drawRoundedRect(QRectF(c.x() - s / 2, c.y() - w * 0.8, s, w * 1.6), w * 0.8, w * 0.8);
    p.setBrush(th.accent2);
    p.drawRoundedRect(QRectF(c.x() - w * 0.8, c.y() - s / 2, w * 1.6, s), w * 0.8, w * 0.8);
    break;
  }
  case Glyph::Disc:
  {
    p.setBrush(Qt::NoBrush);
    p.setPen(pen(th.accent, w));
    p.drawEllipse(c, s / 2 - w / 2, s / 2 - w / 2);
    p.setPen(pen(th.accent2, w * 0.7));
    p.drawEllipse(c, s * 0.18, s * 0.18);
    p.setPen(Qt::NoPen);
    p.setBrush(th.accent);
    p.drawEllipse(c, s * 0.07, s * 0.07);
    break;
  }
  case Glyph::Cube:
  {
    // isometric cube: outer hexagon + the three inner edges
    const qreal R = s / 2 - w / 2;
    QPointF v[6];
    for (int i = 0; i < 6; i++)
    {
      const qreal a = (M_PI / 3) * i - M_PI / 2;
      v[i] = c + QPointF(R * std::cos(a), R * std::sin(a));
    }
    QPainterPath hex;
    hex.moveTo(v[0]);
    for (int i = 1; i < 6; i++)
      hex.lineTo(v[i]);
    hex.closeSubpath();
    p.setBrush(Qt::NoBrush);
    p.setPen(pen(th.accent, w));
    p.drawPath(hex);
    p.setPen(pen(th.accent2, w * 0.8));
    p.drawLine(c, v[1]);
    p.drawLine(c, v[3]);
    p.drawLine(c, v[5]);
    break;
  }
  case Glyph::Ring:
  {
    p.setBrush(Qt::NoBrush);
    p.setPen(pen(th.accent, w));
    p.drawEllipse(c, s / 2 - w / 2, s / 2 - w / 2);
    p.setPen(Qt::NoPen);
    p.setBrush(th.accent2);
    p.drawEllipse(c, s * 0.13, s * 0.13);
    break;
  }
  case Glyph::Tower:
  {
    p.setPen(Qt::NoPen);
    const qreal h = s * 0.2, gap = s * 0.1;
    for (int i = 0; i < 3; i++)
    {
      const qreal y = r.top() + (r.height() - (3 * h + 2 * gap)) / 2 + i * (h + gap);
      const qreal inset = i * s * 0.06;
      p.setBrush(i == 1 ? th.accent2 : th.accent);
      p.drawRoundedRect(QRectF(c.x() - s / 2 + inset, y, s - 2 * inset, h), h * 0.3, h * 0.3);
    }
    break;
  }
  case Glyph::Screens:
  case Glyph::Screens3D:
  {
    const bool three = th.glyph == Glyph::Screens3D;
    const qreal gap = s * 0.1;
    const qreal topW = s * (three ? 1.0 : 0.82), botW = s * 0.82, h = (s - gap) / 2;
    QRectF top(c.x() - topW / 2, c.y() - gap / 2 - h, topW, h);
    QRectF bot(c.x() - botW / 2, c.y() + gap / 2, botW, h);
    p.setBrush(Qt::NoBrush);
    if (three)
    {  // a depth shadow: the "3D"
      p.setPen(pen(th.accent2, w * 0.7));
      p.drawRoundedRect(top.translated(s * 0.07, -s * 0.07).adjusted(w / 2, w / 2, -w / 2, -w / 2), h * 0.18, h * 0.18);
    }
    p.setPen(pen(th.accent, w));
    p.setBrush(three ? (backdrop.isValid() ? backdrop : th.panel) : QBrush(Qt::NoBrush));
    p.drawRoundedRect(top.adjusted(w / 2, w / 2, -w / 2, -w / 2), h * 0.18, h * 0.18);
    p.setBrush(Qt::NoBrush);
    p.setPen(pen(three ? th.accent : th.accent2, w));
    p.drawRoundedRect(bot.adjusted(w / 2, w / 2, -w / 2, -w / 2), h * 0.18, h * 0.18);
    break;
  }
  case Glyph::Wide:
  {
    const qreal h = s * 0.56;
    QRectF body(c.x() - s / 2 + w / 2, c.y() - h / 2, s - w, h);
    p.setBrush(Qt::NoBrush);
    p.setPen(pen(th.accent, w));
    p.drawRoundedRect(body, h / 2, h / 2);
    QPainterPath wave;
    const qreal x0 = body.left() + h * 0.42, x1 = body.right() - h * 0.42;
    wave.moveTo(x0, c.y() + h * 0.06);
    wave.cubicTo(x0 + (x1 - x0) * 0.35, c.y() - h * 0.28, x0 + (x1 - x0) * 0.65, c.y() + h * 0.30, x1, c.y() - h * 0.06);
    p.setPen(pen(th.accent2, w * 0.7));
    p.drawPath(wave);
    break;
  }
  }
  p.restore();
}

// ---- play log ------------------------------------------------------------------------------------------------------

void SetLogTag(const QString& slug) { s_tag = slug; }

void Log(const QString& line)
{
  const QByteArray b = QStringLiteral("[%1] %2\n").arg(s_tag, line).toUtf8();
  std::fwrite(b.constData(), 1, size_t(b.size()), stdout);
  std::fflush(stdout);
}

QString Quote(QString s)
{
  s.replace(QLatin1Char('"'), QLatin1Char('\''));
  s.replace(QLatin1Char('\n'), QLatin1Char(' '));
  return QStringLiteral("\"%1\"").arg(s);
}

int Heat()
{
#ifdef __APPLE__
  using Msg = long (*)(id, SEL);
  using Get = id (*)(id, SEL);
  id info = reinterpret_cast<Get>(objc_msgSend)(reinterpret_cast<id>(objc_getClass("NSProcessInfo")),
                                                 sel_registerName("processInfo"));
  return info ? int(reinterpret_cast<Msg>(objc_msgSend)(info, sel_registerName("thermalState"))) : -1;
#else
  return -1;
#endif
}

Perf& ThePerf()
{
  static Perf perf;
  return perf;
}

void Perf::Start(const QString& title, Sample sample, Summary summary)
{
  Stop();
  m_title = title;
  m_sample = std::move(sample);
  m_summary = std::move(summary);
  m_window.clear();
  m_clock.start();
  m_timer.setInterval(1000);
  QObject::disconnect(&m_timer, nullptr, nullptr, nullptr);
  QObject::connect(&m_timer, &QTimer::timeout, [this] {
    if (m_sample)
      m_window.push_back(m_sample());
    if (m_window.size() < 10)
      return;
    double sum = 0, mn = 1e9, mx = 0;
    for (double f : m_window)
    {
      sum += f;
      mn = std::min(mn, f);
      mx = std::max(mx, f);
    }
    Log(QStringLiteral("perf t=%1 fps=%2 min=%3 max=%4 heat=%5 %6")
            .arg(m_clock.elapsed() / 1000)
            .arg(sum / double(m_window.size()), 0, 'f', 1)
            .arg(mn, 0, 'f', 1)
            .arg(mx, 0, 'f', 1)
            .arg(Heat())
            .arg(m_summary ? m_summary() : QString()));
    m_window.clear();
  });
  m_timer.start();
}

// True when jungleLauncher opened the app with a game (KONSOLE_PLAY): the app then closes when the game is put away.
static bool s_fromLauncher = false;
// True while the home screen stays plain dark for the launcher: the launcher's customer sees the
// game on a black screen, never this app's own home. A message about a game that will not open brings the home back.
static bool s_bare = false;

// Gives the screen back to the launcher: closes the app the way the red button does, unless a game is running.
static void BackToLauncher()
{
  if (ThePerf().Running())
    return;
  Log(QStringLiteral("back to launcher"));
  for (QWidget* w : QApplication::topLevelWidgets())
    if (w->inherits("QMainWindow"))
      w->close();
}

void Perf::Stop()
{
  if (!m_timer.isActive())
    return;
  m_timer.stop();
  Log(QStringLiteral("stop title=%1 played_s=%2").arg(Quote(m_title)).arg(m_clock.elapsed() / 1000));
  if (!s_fromLauncher || !qApp)
    return;
  // The launcher gets the screen back: close the app the way the red button does. A short wait first, so a game
  // that is only being restarted (stop, then start again) keeps the app open.
  QTimer::singleShot(400, qApp, BackToLauncher);
}

// ---- one screen with the launcher ------------------------------------------------------------------------------------
// Opened by jungleLauncher (KONSOLE_PLAY), the app has to look like a part of it: no desktop, no title bar, no window
// seen opening. Its window has no frame and covers the whole screen (below a MacBook's camera notch) from before it is
// first shown, on the same desktop as the launcher's own black window. It never uses the Mac's "full screen", which slides over to another desktop. The
// Dock and the menu bar stay away until the mouse goes to the edge of the screen, so Pause and Save State are still
// there. Until the game draws, the window is as black as the launcher left the screen.
bool FromLauncher()
{
  static const bool yes = !qEnvironmentVariable("KONSOLE_PLAY").isEmpty();
  return yes;
}

namespace
{
void HideBars()
{
#ifdef __APPLE__
  using Get = id (*)(id, SEL);
  using Set = void (*)(id, SEL, unsigned long);
  id app = reinterpret_cast<Get>(objc_msgSend)(reinterpret_cast<id>(objc_getClass("NSApplication")),
                                                sel_registerName("sharedApplication"));
  if (app)  // NSApplicationPresentationAutoHideDock | NSApplicationPresentationAutoHideMenuBar
    reinterpret_cast<Set>(objc_msgSend)(app, sel_registerName("setPresentationOptions:"), (1UL << 0) | (1UL << 2));
#endif
}

// The strip at the top of a MacBook's screen that the camera notch cuts into, in points (0 on a screen without one).
// A game's picture must not go under the notch, so the window starts below the strip; the launcher's own black window
// shows there. KONSOLE_TEST_STRIP=<n> stands in for it in tests.
int TopStrip()
{
  static int strip = -1;
  if (strip >= 0)
    return strip;
  strip = 0;
  bool ok = false;
  const int test = qEnvironmentVariableIntValue("KONSOLE_TEST_STRIP", &ok);
  if (ok && test > 0 && test < 200)
    return strip = test;
#ifdef __APPLE__
  struct Insets  // NSEdgeInsets
  {
    double top, left, bottom, right;
  };
  using Get = id (*)(id, SEL);
  using Has = BOOL (*)(id, SEL, SEL);
  using GetInsets = Insets (*)(id, SEL);
  id screens = reinterpret_cast<Get>(objc_msgSend)(reinterpret_cast<id>(objc_getClass("NSScreen")),
                                                    sel_registerName("screens"));
  id screen = screens ? reinterpret_cast<Get>(objc_msgSend)(screens, sel_registerName("firstObject")) : nullptr;
  const SEL insets = sel_registerName("safeAreaInsets");
  if (screen && reinterpret_cast<Has>(objc_msgSend)(screen, sel_registerName("respondsToSelector:"), insets))
  {
    const Insets in = reinterpret_cast<GetInsets>(objc_msgSend)(screen, insets);
    if (in.top > 0.5 && in.top < 100.0)
      strip = static_cast<int>(in.top + 0.5);
  }
#endif
  return strip;
}

// ---- leaving a game with the controller
// The two small middle buttons held together (View + Menu on an Xbox pad, Create + Options on a PlayStation one,
// - and + on a Switch one) for a second put the game away, like "Back to Home" in the Game menu. Read straight from
// the Mac's own controller list, so the emulator's own controller code is left alone.
// KONSOLE_TEST_COMBO=<from>:<for> (seconds) holds them in tests.
static bool ComboHeld()
{
  static const QStringList test = qEnvironmentVariable("KONSOLE_TEST_COMBO").split(QLatin1Char(':'));
  if (test.size() == 2)
  {
    static QElapsedTimer clock;
    if (!clock.isValid())
      clock.start();
    const double t = clock.elapsed() / 1000.0;
    return t >= test[0].toDouble() && t < test[0].toDouble() + test[1].toDouble();
  }
#ifdef __APPLE__
  static bool loaded = false;
  if (!loaded)
  {
    loaded = true;
    dlopen("/System/Library/Frameworks/GameController.framework/GameController", RTLD_LAZY);
  }
  id cls = reinterpret_cast<id>(objc_getClass("GCController"));
  if (!cls)
    return false;
  using Get = id (*)(id, SEL);
  using GetAt = id (*)(id, SEL, unsigned long);
  using Count = unsigned long (*)(id, SEL);
  using Flag = BOOL (*)(id, SEL);
  using Has = BOOL (*)(id, SEL, SEL);
  static const SEL controllers = sel_registerName("controllers"), count = sel_registerName("count"),
                   at = sel_registerName("objectAtIndex:"), extended = sel_registerName("extendedGamepad"),
                   menu = sel_registerName("buttonMenu"), options = sel_registerName("buttonOptions"),
                   pressed = sel_registerName("isPressed"), responds = sel_registerName("respondsToSelector:");
  id list = reinterpret_cast<Get>(objc_msgSend)(cls, controllers);
  const unsigned long n = list ? reinterpret_cast<Count>(objc_msgSend)(list, count) : 0;
  for (unsigned long i = 0; i < n; ++i)
  {
    id pad = reinterpret_cast<GetAt>(objc_msgSend)(list, at, i);
    id ext = pad ? reinterpret_cast<Get>(objc_msgSend)(pad, extended) : nullptr;
    if (!ext || !reinterpret_cast<Has>(objc_msgSend)(ext, responds, menu) ||
        !reinterpret_cast<Has>(objc_msgSend)(ext, responds, options))
      continue;
    id m = reinterpret_cast<Get>(objc_msgSend)(ext, menu);
    id o = reinterpret_cast<Get>(objc_msgSend)(ext, options);
    if (m && o && reinterpret_cast<Flag>(objc_msgSend)(m, pressed) && reinterpret_cast<Flag>(objc_msgSend)(o, pressed))
      return true;
  }
#endif
  return false;
}

// The Mac shows a window's own background for a moment before the app has drawn in it: make that black too.
void BlackBehind(QWidget* window)
{
#ifdef __APPLE__
  using Get = id (*)(id, SEL);
  using SetObj = void (*)(id, SEL, id);
  id view = reinterpret_cast<id>(window->winId());
  id win = view ? reinterpret_cast<Get>(objc_msgSend)(view, sel_registerName("window")) : nullptr;
  id black = reinterpret_cast<Get>(objc_msgSend)(reinterpret_cast<id>(objc_getClass("NSColor")),
                                                  sel_registerName("blackColor"));
  if (win && black)
    reinterpret_cast<SetObj>(objc_msgSend)(win, sel_registerName("setBackgroundColor:"), black);
#else
  (void)window;
#endif
}

class Cover : public QObject
{
public:
  explicit Cover(QWidget* window) : QObject(window), m_window(window)
  {
    setObjectName(QStringLiteral("korysCover"));
    const bool shown = window->isVisible();
    window->setWindowFlag(Qt::FramelessWindowHint, true);  // best before the first show: changing it later hides the
    if (shown)                                             // window, so then it is shown again
      window->show();
    window->setMinimumSize(0, 0);
    window->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    window->installEventFilter(this);
    HideBars();
    Fit();
  }

protected:
  bool eventFilter(QObject*, QEvent* e) override
  {
    if (e->type() == QEvent::Show)
    {  // the window exists now and is about to be seen
      HideBars();
      BlackBehind(m_window);
    }
    switch (e->type())
    {
    case QEvent::Show:
    case QEvent::Resize:
    case QEvent::Move:
    case QEvent::WindowStateChange:
      if (!m_pending)
      {  // after the app's own code has had its say (restored sizes, "fit the window to the game")
        m_pending = true;
        QTimer::singleShot(0, this, [this] {
          m_pending = false;
          Fit();
        });
      }
      break;
    default:
      break;
    }
    return false;
  }

public:
  void Fit()
  {
    if (m_window->windowState() & Qt::WindowMinimized)
      return;
    QScreen* screen = m_window->windowHandle() ? m_window->windowHandle()->screen() : nullptr;
    if (!screen)
      screen = QGuiApplication::primaryScreen();
    if (!screen)
      return;
    QRect all = screen->geometry();
    if (screen == QGuiApplication::primaryScreen())
      all.setTop(all.top() + TopStrip());  // below the camera notch, if the screen has one
    const QRect now = m_window->geometry();
    if (now == all)
    {
      if (!m_said && m_window->isVisible())
      {
        m_said = true;
        HideBars();
        Log(QStringLiteral("cover screen=%1x%2 scale=%3 strip=%4")
                .arg(all.width()).arg(all.height()).arg(screen->devicePixelRatio()).arg(TopStrip()));
      }
      return;
    }
    if (now == m_refused || m_tries > 40)  // the system will not give it: leave it be, never fight in a loop
      return;
    ++m_tries;
    if (m_window->windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen))
      m_window->setWindowState(m_window->windowState() & ~(Qt::WindowMaximized | Qt::WindowFullScreen));
    m_window->setMinimumSize(0, 0);
    m_window->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    m_window->setGeometry(all);
    if (m_window->isVisible() && m_window->geometry() != all)
    {
      m_refused = m_window->geometry();
      Log(QStringLiteral("cover refused got=%1x%2+%3+%4 want=%5x%6")
              .arg(m_refused.width()).arg(m_refused.height()).arg(m_refused.x()).arg(m_refused.y())
              .arg(all.width()).arg(all.height()));
    }
  }

private:
  QWidget* m_window;
  QRect m_refused;
  int m_tries = 0;
  bool m_pending = false;
  bool m_said = false;
};
}  // namespace

void CoverWindow(QWidget* window)
{
  if (!FromLauncher() || !window)
    return;
  if (QObject* have = window->findChild<QObject*>(QStringLiteral("korysCover"), Qt::FindDirectChildrenOnly))
    static_cast<Cover*>(have)->Fit();  // again, right before the first show: the app may have restored a saved size
  else
    new Cover(window);
}

// ---- the home screen -----------------------------------------------------------------------------------------------

Home::Home(Theme theme, QString settingsDir, Reader reader, Extra extra, QWidget* parent)
    : QWidget(parent), m_theme(std::move(theme)), m_dir(QDir(settingsDir).filePath(QStringLiteral("home"))),
      m_reader(std::move(reader)), m_extra(std::move(extra))
{
  SetLogTag(m_theme.slug);
  setAcceptDrops(true);
  setMouseTracking(true);
  setAutoFillBackground(false);
  setAttribute(Qt::WA_OpaquePaintEvent);
  QDir().mkpath(m_dir + QStringLiteral("/art"));

  auto repaint = [this](const QVariant&) { update(); };
  m_statusFade.setDuration(250);
  connect(&m_statusFade, &QVariantAnimation::valueChanged, this, repaint);
  m_panelGrow.setDuration(160);
  m_panelGrow.setStartValue(1.0);
  m_panelGrow.setEndValue(1.0);
  connect(&m_panelGrow, &QVariantAnimation::valueChanged, this, repaint);
  m_launchFade.setDuration(300);
  connect(&m_launchFade, &QVariantAnimation::valueChanged, this, repaint);
  m_launchPop.setDuration(450);
  m_launchPop.setEasingCurve(QEasingCurve::OutBack);
  connect(&m_launchPop, &QVariantAnimation::valueChanged, this, repaint);
  m_statusTimer.setSingleShot(true);
  connect(&m_statusTimer, &QTimer::timeout, this, [this] {
    m_statusFade.stop();
    m_statusFade.setStartValue(m_statusFade.currentValue().isValid() ? m_statusFade.currentValue() : 1.0);
    m_statusFade.setEndValue(0.0);
    m_statusFade.start();
  });
  Refresh();

  // The launcher's entrance: KONSOLE_PLAY=<file> (set by jungleLauncher) opens that game at once, and the app
  // closes when the game is put away (see Perf::Stop).
  // Test aid: KONSOLE_TEST_PLAY=<file> acts as a drop 6 seconds after the app opens.
  const QString now = qEnvironmentVariable("KONSOLE_PLAY");
  const QString test = qEnvironmentVariable("KONSOLE_TEST_PLAY");
  if (!now.isEmpty())
  {
    s_fromLauncher = true;
    s_bare = true;
    Log(QStringLiteral("from launcher"));
    QTimer::singleShot(300, this, [this, now] { Play(now); });
  }
  else if (!test.isEmpty())
    QTimer::singleShot(6000, this, [this, test] { Play(test); });
}

QString Home::ArtPath(const QString& id) const
{
  QString safe = id;
  safe.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")), QStringLiteral("_"));
  return m_dir + QStringLiteral("/art/") + safe + QStringLiteral(".png");
}

std::vector<Recent> Home::LoadRecent() const
{
  std::vector<Recent> out;
  QFile f(m_dir + QStringLiteral("/recent.json"));
  if (!f.open(QIODevice::ReadOnly))
    return out;
  for (const QJsonValue& v : QJsonDocument::fromJson(f.readAll()).array())
  {
    const QJsonObject o = v.toObject();
    out.push_back({o.value(QLatin1String("path")).toString(), o.value(QLatin1String("name")).toString(),
                   o.value(QLatin1String("id")).toString(), qint64(o.value(QLatin1String("played")).toDouble())});
  }
  return out;
}

void Home::SaveRecent(const std::vector<Recent>& list)
{
  QJsonArray arr;
  for (const Recent& r : list)
    arr.append(QJsonObject{{QLatin1String("path"), r.path},
                           {QLatin1String("name"), r.name},
                           {QLatin1String("id"), r.id},
                           {QLatin1String("played"), double(r.played)}});
  QSaveFile f(m_dir + QStringLiteral("/recent.json"));
  if (f.open(QIODevice::WriteOnly))
  {
    f.write(QJsonDocument(arr).toJson());
    f.commit();
  }
}

void Home::Remember(const QString& path, const GameInfo& info)
{
  std::vector<Recent> list = LoadRecent();
  const QString key = QFileInfo(path).absoluteFilePath();
  list.erase(std::remove_if(list.begin(), list.end(), [&](const Recent& r) { return r.path == key; }), list.end());
  const QString id = info.id.isEmpty()
                         ? QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex().left(16))
                         : info.id;
  list.insert(list.begin(), Recent{key, info.name.isEmpty() ? QFileInfo(path).completeBaseName() : info.name, id,
                                   QDateTime::currentSecsSinceEpoch()});
  if (int(list.size()) > kMaxRecent)
    list.resize(kMaxRecent);
  SaveRecent(list);
  if (!info.art.isNull())
    info.art.save(ArtPath(id), "PNG");
}

void Home::Refresh()
{
  m_tiles.clear();
  for (const Recent& r : LoadRecent())
  {
    Tile t;
    t.game = r;
    t.art.load(ArtPath(r.id));
    t.exists = QFileInfo::exists(r.path);
    m_tiles.push_back(std::move(t));
  }
  m_hoverTile = -1;
  Layout();
  update();
}

QRectF Home::PanelRect() const
{
  const qreal w = std::min<qreal>(760, width() - 96), h = 300;
  // the column: panel, status (16 + 32), recent label + tiles; centred vertically as a block
  const int perRow = std::max(1, int((std::min<qreal>(1100, width() - 48) + 24) / (132 + 24)));
  const int rows = m_tiles.empty() ? 0 : int((m_tiles.size() + perRow - 1) / perRow);
  const qreal recentH = rows ? 36 + 18 + 14 + rows * (132 + 8 + 18 + 24) : 0;
  const qreal total = h + 48 + recentH;
  const qreal top = std::max<qreal>(32, (height() - total) / 2);
  return QRectF((width() - w) / 2, top, w, h);
}

void Home::Layout()
{
  const QRectF panel = PanelRect();
  const qreal rowW = std::min<qreal>(1100, width() - 48);
  const int perRow = std::max(1, int((rowW + 24) / (132 + 24)));
  qreal y = panel.bottom() + 48 + 36 + 18 + 14;
  for (size_t i = 0; i < m_tiles.size(); i += size_t(perRow))
  {
    const size_t n = std::min(m_tiles.size() - i, size_t(perRow));
    const qreal lineW = n * 132 + (n - 1) * 24;
    qreal x = (width() - lineW) / 2;
    for (size_t k = 0; k < n; k++, x += 132 + 24)
      m_tiles[i + k].rect = QRectF(x, y, 132, 132);
    y += 132 + 8 + 18 + 24;
  }
}

void Home::showEvent(QShowEvent*) { Refresh(); }

void Home::paintEvent(QPaintEvent*)
{
  Layout();
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  p.setRenderHint(QPainter::TextAntialiasing);
  p.setRenderHint(QPainter::SmoothPixmapTransform);
  p.fillRect(rect(), s_bare ? QColor(3, 4, 4) : m_theme.ink);  // from the launcher: the black it left on the screen
  if (!s_bare)
    PaintHome(p);
  if (!s_bare)
    PaintLaunch(p);  // the launcher has shown the game being served: no second picture of it
}

void Home::PaintHome(QPainter& p)
{
  // the drop panel
  const qreal grow = m_panelGrow.currentValue().isValid() ? m_panelGrow.currentValue().toReal() : 1.0;
  QRectF panel = PanelRect();
  const QPointF pc = panel.center();
  panel = QRectF(pc.x() - panel.width() * grow / 2, pc.y() - panel.height() * grow / 2, panel.width() * grow,
                 panel.height() * grow);
  p.setPen(Qt::NoPen);
  p.setBrush(m_theme.panel);
  p.drawRoundedRect(panel, 28, 28);
  QPen dash(m_dragging || m_hoverPanel ? m_theme.accent : Dim(), 2);
  dash.setDashPattern({5, 4});  // 10 / 8 at a 2 px pen
  p.setPen(dash);
  p.setBrush(Qt::NoBrush);
  p.drawRoundedRect(panel.adjusted(6, 6, -6, -6), 22, 22);

  const QString title = m_busy        ? QStringLiteral("One moment…")
                        : m_dragging  ? QStringLiteral("Let go to play")
                                      : QStringLiteral("Drop %1 %2 game here").arg(m_theme.article, m_theme.app);
  const QString hint = QStringLiteral("%1  ·  or click to pick one").arg(m_theme.hint);
  const QFont tf = Font(34, QFont::Bold), hf = Font(16);
  const qreal block = 64 + 18 + QFontMetricsF(tf).height() + 8 + QFontMetricsF(hf).height();
  qreal y = panel.center().y() - block / 2;
  DrawGlyph(p, QRectF(panel.center().x() - 32, y, 64, 64), m_theme);
  y += 64 + 18;
  p.setFont(tf);
  p.setPen(Text());
  p.drawText(QRectF(panel.left() + 24, y, panel.width() - 48, QFontMetricsF(tf).height()), Qt::AlignCenter, title);
  y += QFontMetricsF(tf).height() + 8;
  p.setFont(hf);
  p.setPen(Dim());
  p.drawText(QRectF(panel.left() + 24, y, panel.width() - 48, QFontMetricsF(hf).height()), Qt::AlignCenter, hint);

  // the status line
  const qreal sa = m_statusFade.currentValue().isValid() ? m_statusFade.currentValue().toReal() : 0.0;
  if (sa > 0.001 && !m_status.isEmpty())
  {
    QColor c = m_statusError ? Alert() : m_theme.ok;
    c.setAlphaF(float(sa));
    p.setPen(c);
    p.setFont(Font(16));
    const qreal w = std::min<qreal>(700, width() - 48);
    p.drawText(QRectF((width() - w) / 2, PanelRect().bottom() + 16, w, 44), Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
               m_status);
  }

  // played recently
  if (!m_tiles.empty())
  {
    QFont lf = Font(13, QFont::DemiBold);
    lf.setLetterSpacing(QFont::AbsoluteSpacing, 1.6);
    p.setFont(lf);
    p.setPen(Dim());
    p.drawText(QRectF(0, PanelRect().bottom() + 48 + 36, width(), 18), Qt::AlignCenter, QStringLiteral("PLAYED RECENTLY"));
    const QFont nf = Font(13);
    for (size_t i = 0; i < m_tiles.size(); i++)
    {
      const Tile& t = m_tiles[i];
      const qreal sc = int(i) == m_hoverTile && t.exists ? 1.05 : 1.0;
      const QRectF r(t.rect.center().x() - 66 * sc, t.rect.center().y() - 66 * sc, 132 * sc, 132 * sc);
      p.setOpacity(t.exists ? 1.0 : 0.35);
      if (!t.art.isNull())
      {
        DrawArt(p, r, 16, t.art, m_theme.panel, devicePixelRatioF());
      }
      else
      {
        QPainterPath clip;
        clip.addRoundedRect(r, 16, 16);
        p.setPen(Qt::NoPen);
        p.setBrush(m_theme.panel);
        p.drawPath(clip);
        DrawGlyph(p, QRectF(r.center().x() - 28, r.center().y() - 28, 56, 56), m_theme);
      }
      if (int(i) == m_dropTile)
      {  // a mod is being dragged over this game: accent outline
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(m_theme.accent, 3));
        p.drawRoundedRect(r.adjusted(-4, -4, 4, 4), 19, 19);
      }
      p.setFont(nf);
      p.setPen(Text());
      const QString name = QFontMetricsF(nf).elidedText(t.game.name, Qt::ElideRight, 132);
      p.drawText(QRectF(t.rect.left(), t.rect.bottom() + 8, 132, 18), Qt::AlignHCenter | Qt::AlignTop, name);
      p.setOpacity(1.0);
    }
  }

}

void Home::PaintLaunch(QPainter& p)
{
  // the launch layer
  const qreal la = m_launchFade.currentValue().isValid() ? m_launchFade.currentValue().toReal() : 0.0;
  if (la > 0.001)
  {
    p.setOpacity(la);
    p.setPen(Qt::NoPen);
    p.fillRect(rect(), m_theme.ink);
    const qreal pop = m_launchPop.currentValue().isValid() ? m_launchPop.currentValue().toReal() : 0.6;
    const qreal side = 300 * pop;
    const QFont nf = Font(30, QFont::Bold);
    const qreal blockH = 300 + 26 + QFontMetricsF(nf).height();
    const QPointF cc(width() / 2.0, (height() - blockH) / 2 + 150);
    const QRectF art(cc.x() - side / 2, cc.y() - side / 2, side, side);
    // glow: 0 0 60 6, accent at 50 %
    if (m_glowFor != QSize(300, 300) || m_glow.isNull())
    {  // made once at full size; scaled with the pop
      m_glowFor = QSize(300, 300);
      m_glow = SoftGlow(m_glowFor, 26, 6, 60, m_theme.accent, 0.5);
    }
    const qreal gw = m_glow.width() * pop, gh = m_glow.height() * pop;
    p.drawImage(QRectF(cc.x() - gw / 2, cc.y() - gh / 2, gw, gh), m_glow);
    if (!m_launchArt.isNull())
    {
      DrawArt(p, art, 26, m_launchArt, m_theme.panel, devicePixelRatioF());
    }
    else
    {
      QPainterPath clip;
      clip.addRoundedRect(art, 26, 26);
      p.setBrush(m_theme.panel);
      p.drawPath(clip);
      DrawGlyph(p, QRectF(cc.x() - side * 0.3, cc.y() - side * 0.3, side * 0.6, side * 0.6), m_theme);
    }
    p.setFont(nf);
    p.setPen(Text());
    const qreal w = std::min<qreal>(700, width() - 48);
    p.drawText(QRectF((width() - w) / 2, (height() - blockH) / 2 + 300 + 26, w, QFontMetricsF(nf).height() * 2),
               Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, m_launchName);
    p.setOpacity(1.0);
  }
}

void Home::ShowStatus(const QString& text, bool error, bool fade)
{
  m_status = text;
  m_statusError = error;
  if (error && !text.isEmpty())
  {
    s_bare = false;  // the game will not open: show the home, so the message has its place and a way on
    if (s_fromLauncher && qApp)  // from the launcher there is nothing to do here but read it: then the store is back
      QTimer::singleShot(6000, qApp, BackToLauncher);
  }
  m_statusFade.stop();
  m_statusFade.setStartValue(m_statusFade.currentValue().isValid() ? m_statusFade.currentValue() : 0.0);
  m_statusFade.setEndValue(text.isEmpty() ? 0.0 : 1.0);
  m_statusFade.start();
  m_statusTimer.stop();
  if (fade && !text.isEmpty())
    m_statusTimer.start(6000);
}

void Home::SetHover(bool on)
{
  if (m_dragging == on)
    return;
  m_dragging = on;
  m_panelGrow.stop();
  m_panelGrow.setStartValue(m_panelGrow.currentValue().isValid() ? m_panelGrow.currentValue() : 1.0);
  m_panelGrow.setEndValue(on ? 1.03 : 1.0);
  m_panelGrow.start();
  update();
}

static QString FirstLocalFile(const QMimeData* m)
{
  if (!m || !m->hasUrls())
    return {};
  for (const QUrl& u : m->urls())
    if (u.isLocalFile())
      return u.toLocalFile();
  return {};
}

void Home::dragEnterEvent(QDragEnterEvent* e)
{
  if (m_launching || FirstLocalFile(e->mimeData()).isEmpty())
    return;
  e->acceptProposedAction();
  SetHover(true);
}

void Home::dragMoveEvent(QDragMoveEvent* e)
{
  if (m_launching)
    return;
  e->acceptProposedAction();
  const int tile = m_mods.install ? TileAt(e->position()) : -1;
  if (tile != m_dropTile)
  {
    m_dropTile = tile;
    update();
  }
}

void Home::dragLeaveEvent(QDragLeaveEvent*)
{
  m_dropTile = -1;
  SetHover(false);
}

int Home::TileAt(const QPointF& pos) const
{
  for (size_t i = 0; i < m_tiles.size(); i++)
    if (m_tiles[i].rect.contains(pos))
      return int(i);
  return -1;
}

bool Home::IsGameFile(const QString& path) const
{
  return m_theme.extensions.contains(QFileInfo(path).suffix().toLower());
}

QString Home::SettingsDir() const
{
  QDir d(m_dir);
  d.cdUp();
  return d.path();
}

void Home::dropEvent(QDropEvent* e)
{
  const int tile = TileAt(e->position());
  m_dropTile = -1;
  SetHover(false);
  const QString path = FirstLocalFile(e->mimeData());
  if (path.isEmpty() || m_launching || m_busy)
    return;
  e->acceptProposedAction();
  // a game (also when dropped on a tile) plays; anything else may be a mod
  if (!m_mods.install && !IsGameFile(path) &&
      QFileInfo(path).suffix().compare(QLatin1String("zip"), Qt::CaseInsensitive) == 0)
  {
    ShowStatus(QStringLiteral("%1 games don't take mods.").arg(m_theme.app), true);
    return;
  }
  if (IsGameFile(path) || !m_mods.install)
  {
    Play(path);
    return;
  }
  if (tile >= 0 && m_tiles[size_t(tile)].exists)
  {
    InstallMod(path, m_tiles[size_t(tile)].game);
    return;
  }
  const QString id = m_mods.gameIdOf ? m_mods.gameIdOf(path) : QString();
  if (!id.isEmpty())
  {
    for (const Tile& t : m_tiles)
      if (t.game.id.compare(id, Qt::CaseInsensitive) == 0)
      {
        InstallMod(path, t.game);
        return;
      }
  }
  const QFileInfo fi(path);
  if (fi.isDir() || fi.suffix().compare(QLatin1String("zip"), Qt::CaseInsensitive) == 0 ||
      m_mods.fileTypes.contains(fi.suffix().toLower()))
  {
    ShowStatus(m_tiles.empty()
                   ? QStringLiteral("To add a mod, play its game once, then drop the mod on the game's tile.")
                   : QStringLiteral("Drop the mod on its game's tile under Played Recently."),
               true);
    return;
  }
  Play(path);  // not a game and not a mod: Play says what's wrong (or the host's Extra takes it)
}

// Unpacks a .zip into a fresh folder (the Mac's own ditto, else unzip). Empty on failure.
static QString Unpack(const QString& zip, const QString& into)
{
  QDir().mkpath(into);
#ifdef __APPLE__
  const int r = QProcess::execute(QStringLiteral("/usr/bin/ditto"), {QStringLiteral("-x"), QStringLiteral("-k"), zip, into});
#else
  const int r = QProcess::execute(QStringLiteral("unzip"), {QStringLiteral("-q"), QStringLiteral("-o"), zip, QStringLiteral("-d"), into});
#endif
  if (r != 0)
    return {};
  // a zip holding one folder: that folder is the mod
  const QStringList entries = QDir(into).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
  QStringList real;
  for (const QString& e : entries)
    if (e != QLatin1String("__MACOSX") && e != QLatin1String(".DS_Store"))
      real << e;
  if (real.size() == 1 && QFileInfo(QDir(into).filePath(real[0])).isDir())
    return QDir(into).filePath(real[0]);
  return into;
}

void Home::InstallMod(const QString& path, const Recent& game)
{
  const QFileInfo fi(path);
  const QString ext = fi.suffix().toLower();
  if (ext == QLatin1String("7z") || ext == QLatin1String("rar"))
  {
    ShowStatus(QStringLiteral("Double-click “%1” to unpack it first, then drop the folder here.").arg(fi.fileName()), true);
    return;
  }
  SetBusy(true);
  Log(QStringLiteral("mod file=%1 game=%2").arg(Quote(fi.fileName()), Quote(game.name)));
  auto* watcher = new QFutureWatcher<QString>(this);
  connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher] {
    const QString msg = watcher->result();
    watcher->deleteLater();
    SetBusy(false);
    const bool error = msg.startsWith(QLatin1Char('!'));
    Log(QStringLiteral("mod result=%1").arg(Quote(error ? msg.mid(1) : msg)));
    ShowStatus(error ? msg.mid(1) : msg, error);
  });
  const auto install = m_mods.install;
  const QString tmp = m_dir + QStringLiteral("/unpack");
  watcher->setFuture(QtConcurrent::run([install, path, game, ext, tmp]() -> QString {
    QString src = path;
    if (ext == QLatin1String("zip"))
    {
      QDir(tmp).removeRecursively();
      src = Unpack(path, tmp + QLatin1Char('/') + QFileInfo(path).completeBaseName());
      if (src.isEmpty())
        return QStringLiteral("!Couldn't unpack “%1”. It may be damaged.").arg(QFileInfo(path).fileName());
    }
    QString msg = install(src, game);
    QDir(tmp).removeRecursively();
    return msg;
  }));
}

void Home::Forget(const QString& path)
{
  std::vector<Recent> list = LoadRecent();
  list.erase(std::remove_if(list.begin(), list.end(), [&](const Recent& r) { return r.path == path; }), list.end());
  SaveRecent(list);
  Refresh();
}

// Right-click a tile: its mods (switch each off/on), Show Mods in Finder, Remove from Played Recently.
void Home::contextMenuEvent(QContextMenuEvent* e)
{
  if (m_launching || m_busy)
    return;
  const int i = TileAt(e->pos());
  if (i < 0)
    return;
  const Recent game = m_tiles[size_t(i)].game;
  QMenu menu(this);
  if (m_mods.install)
  {
    const std::vector<ModInfo> mods = m_mods.list ? m_mods.list(game) : std::vector<ModInfo>{};
    if (mods.empty())
    {
      menu.addAction(QStringLiteral("No mods yet: drop one on this tile"))->setEnabled(false);
    }
    else
    {
      menu.addSection(QStringLiteral("Mods"));
      for (const ModInfo& m : mods)
      {
        QAction* a = menu.addAction(m.name);
        a->setCheckable(true);
        a->setChecked(m.enabled);
        a->setEnabled(bool(m_mods.setEnabled));
        connect(a, &QAction::toggled, this, [this, game, name = m.name](bool on) {
          m_mods.setEnabled(game, name, on);
          Log(QStringLiteral("mod %1 name=%2 game=%3").arg(on ? QStringLiteral("on") : QStringLiteral("off"),
                                                             Quote(name), Quote(game.name)));
          ShowStatus(QStringLiteral("%1 is %2 for %3.").arg(name, on ? QStringLiteral("on") : QStringLiteral("off"),
                                                             game.name));
        });
      }
    }
    if (m_mods.folder)
    {
      const QString folder = m_mods.folder(game);
      QAction* show = menu.addAction(QStringLiteral("Show Mods in Finder"));
      show->setEnabled(QFileInfo(folder).isDir());
      connect(show, &QAction::triggered, this,
              [folder] { QDesktopServices::openUrl(QUrl::fromLocalFile(folder)); });
    }
    menu.addSeparator();
  }
  QAction* forget = menu.addAction(QStringLiteral("Remove from Played Recently"));
  connect(forget, &QAction::triggered, this, [this, path = game.path] { Forget(path); });
  menu.exec(e->globalPos());
}

void Home::mouseMoveEvent(QMouseEvent* e)
{
  int hover = -1;
  for (size_t i = 0; i < m_tiles.size(); i++)
    if (m_tiles[i].rect.contains(e->position()))
      hover = int(i);
  const bool panel = PanelRect().contains(e->position());
  if (hover != m_hoverTile || panel != m_hoverPanel)
  {
    m_hoverTile = hover;
    m_hoverPanel = panel;
    setCursor(hover >= 0 || panel ? Qt::PointingHandCursor : Qt::ArrowCursor);
    update();
  }
}

void Home::leaveEvent(QEvent*)
{
  m_hoverTile = -1;
  m_hoverPanel = false;
  update();
}

void Home::mousePressEvent(QMouseEvent* e)
{
  if (m_launching || m_busy || e->button() != Qt::LeftButton)
    return;
  for (const Tile& t : m_tiles)
    if (t.rect.contains(e->position()))
    {
      if (!t.exists)
        ShowStatus(QStringLiteral("%1 isn't where it was (%2). Is the drive plugged in?")
                       .arg(t.game.name, QDir::toNativeSeparators(t.game.path)),
                   true);
      else
        Play(t.game.path);
      return;
    }
  if (PanelRect().contains(e->position()))
    PickFile();
}

void Home::PickFile()
{
  QStringList pats;
  for (const QString& x : m_theme.extensions)
    pats << QStringLiteral("*.") + x;
  const QString path = QFileDialog::getOpenFileName(
      this, QStringLiteral("Pick a %1 game").arg(m_theme.app), QString(),
      QStringLiteral("%1 games (%2)").arg(m_theme.app, pats.join(QLatin1Char(' '))));
  if (!path.isEmpty())
    Play(path);
}

void Home::Play(const QString& path)
{
  const QFileInfo fi(path);
  const QString ext = fi.suffix().toLower();
  if (!m_theme.extensions.contains(ext) && !fi.isDir())
  {
    Log(QStringLiteral("rejected file=%1 why=type").arg(Quote(fi.fileName())));
    ShowStatus(QStringLiteral("“%1” isn't a %2 game. %2 games end in %3.").arg(fi.fileName(), m_theme.app, m_theme.hint),
               true);
    return;
  }
  SetBusy(true);
  auto* watcher = new QFutureWatcher<GameInfo>(this);
  connect(watcher, &QFutureWatcher<GameInfo>::finished, this, [this, watcher, path, fi] {
    GameInfo info = watcher->result();
    watcher->deleteLater();
    SetBusy(false);
    if (!info.ok && m_extra)
    {
      const QString msg = m_extra(path);
      if (!msg.isEmpty())
      {
        ShowStatus(msg);
        return;
      }
    }
    if (!info.ok)
    {
      Log(QStringLiteral("rejected file=%1 why=%2").arg(Quote(fi.fileName()), Quote(info.error)));
      ShowStatus(info.error.isEmpty() ? QStringLiteral("Couldn't read “%1” as a %2 game. It may be damaged.")
                                             .arg(fi.fileName(), m_theme.app)
                                       : info.error,
                 true);
      return;
    }
    Remember(path, info);
    StartLaunch(path, info);
  });
  Reader reader = m_reader;
  watcher->setFuture(QtConcurrent::run([reader, path] { return reader(path); }));
}

void Home::StartLaunch(const QString& path, const GameInfo& info)
{
  m_launching = true;
  m_launchArt = info.art;
  m_launchName = info.name.isEmpty() ? QFileInfo(path).completeBaseName() : info.name;
  ShowStatus(QString(), false, false);
  m_launchFade.stop();
  m_launchFade.setStartValue(0.0);
  m_launchFade.setEndValue(1.0);
  m_launchFade.start();
  m_launchPop.stop();
  m_launchPop.setStartValue(0.6);
  m_launchPop.setEndValue(1.0);
  m_launchPop.start();
  const QString name = m_launchName, id = info.id;
  QTimer::singleShot(1400, this, [this, path, name, id] {
    m_launching = false;
    emit LaunchRequested(path, name, id);
    // the host hides us while the game runs; when we come back, start clean
    QTimer::singleShot(500, this, [this] {
      m_launchFade.stop();
      m_launchFade.setStartValue(0.0);
      m_launchFade.setEndValue(0.0);
      update();
    });
  });
}

// ---- the Mac menu bar -----------------------------------------------------------------------------------------------

QMenuBar* InstallMenuBar(QMainWindow* window, Home* home, const MenuActions& a)
{
  const QString app = home->theme().app;
  CoverWindow(window);  // from the launcher (and if the app has not done it yet, before its first show)
  auto* bar = new QMenuBar(nullptr);  // parentless: on the Mac one menu bar serves every window of the app
  bar->setNativeMenuBar(true);
  auto add = [](QMenu* menu, const QString& text, const QKeySequence& keys, const std::function<void()>& fn,
                QAction::MenuRole role = QAction::NoRole) -> QAction* {
    if (!fn)
      return nullptr;
    QAction* act = menu->addAction(text);
    act->setShortcut(keys);
    act->setMenuRole(role);
    QObject::connect(act, &QAction::triggered, act, [fn] { fn(); });
    return act;
  };

  // <App>: About, Settings… (the Mac moves these two into the app's own menu), Quit
  QMenu* file = bar->addMenu(QStringLiteral("File"));
  add(file, QStringLiteral("About %1").arg(app), {}, a.about, QAction::AboutRole);
  add(file, QStringLiteral("Settings…"), QKeySequence(QStringLiteral("Ctrl+,")), a.settings, QAction::PreferencesRole);
  add(file, QStringLiteral("Open Game…"), QKeySequence::Open, [home] { home->PickFile(); });
  add(file, QStringLiteral("Show Saves in Finder"), {}, [home] {
    QDesktopServices::openUrl(QUrl::fromLocalFile(home->SettingsDir()));
  });
  add(file, QStringLiteral("Quit %1").arg(app), QKeySequence::Quit, [] { QApplication::quit(); }, QAction::QuitRole);

  QMenu* game = bar->addMenu(QStringLiteral("Game"));
  QAction* pause = add(game, QStringLiteral("Pause"), QKeySequence(QStringLiteral("Ctrl+P")), a.pause);
  add(game, QStringLiteral("Restart"), QKeySequence(QStringLiteral("Ctrl+R")), a.restart);
  if (a.saveState || a.loadState)
    game->addSeparator();
  add(game, QStringLiteral("Save State"), QKeySequence(QStringLiteral("Ctrl+S")), a.saveState);
  add(game, QStringLiteral("Load State"), QKeySequence(QStringLiteral("Ctrl+L")), a.loadState);
  game->addSeparator();
  add(game, QStringLiteral("Back to Home"), QKeySequence(QStringLiteral("Ctrl+.")), a.stop);
  if (a.stop && a.playing)
  {  // the same from the controller: the two middle buttons held for a second (ComboHeld)
    auto* watch = new QTimer(window);
    watch->setInterval(100);
    auto held = std::make_shared<int>(0);  // how long they have been down, in ms; -1 = done, waiting for let-go
    QObject::connect(watch, &QTimer::timeout, window, [a, held] {
      if (!a.playing() || !ComboHeld())
      {
        *held = 0;
        return;
      }
      if (*held < 0)
        return;
      *held += 100;
      if (*held >= 1000)
      {
        *held = -1;
        Log(QStringLiteral("leave by=controller"));
        a.stop();
      }
    });
    watch->start();
  }
  // kept up to date all the time (not only when the menu opens), so the keys work as soon as a game runs
  auto refresh = [game, pause, a] {
    const bool on = a.playing && a.playing();
    for (QAction* act : game->actions())
      act->setEnabled(on);
    if (pause)
      pause->setText(a.paused && a.paused() ? QStringLiteral("Resume") : QStringLiteral("Pause"));
  };
  QObject::connect(game, &QMenu::aboutToShow, game, refresh);
  auto* poll = new QTimer(bar);
  QObject::connect(poll, &QTimer::timeout, bar, refresh);
  poll->start(400);
  refresh();

  QMenu* controls = bar->addMenu(QStringLiteral("Controls"));
  QObject::connect(controls, &QMenu::aboutToShow, controls, [controls, a] {
    controls->clear();
    const QStringList players = a.players ? a.players() : QStringList();
    if (players.isEmpty())
      controls->addAction(QStringLiteral("No controller: plug one in to play"))->setEnabled(false);
    for (const QString& p : players)
      controls->addAction(p)->setEnabled(false);
    if (a.rumble && a.setRumble)
    {
      controls->addSeparator();
      QAction* r = controls->addAction(QStringLiteral("Rumble"));
      r->setCheckable(true);
      r->setChecked(a.rumble());
      auto set = a.setRumble;
      QObject::connect(r, &QAction::toggled, r, [set](bool on) { set(on); });
    }
    if (a.controllers)
    {
      controls->addSeparator();
      auto fn = a.controllers;
      QObject::connect(controls->addAction(QStringLiteral("Controller Settings…")), &QAction::triggered, controls,
                       [fn] { fn(); });
    }
  });
  controls->addAction(QStringLiteral("…"));  // filled when opened (an empty menu would not open on the Mac)

  QMenu* win = bar->addMenu(QStringLiteral("Window"));
  add(win, QStringLiteral("Minimize"), QKeySequence(QStringLiteral("Ctrl+M")), [window] { window->showMinimized(); });
  if (!FromLauncher())  // from the launcher the window covers the screen already
    add(win, QStringLiteral("Enter Full Screen"), QKeySequence(QStringLiteral("Meta+Ctrl+F")),
        a.fullScreen ? a.fullScreen : std::function<void()>([window] {
          window->setWindowState(window->windowState() ^ Qt::WindowFullScreen);
        }));

  window->setMenuBar(bar);
#ifndef __APPLE__
  bar->hide();  // test runs on Linux: no menu inside the window, like the Mac
#endif
  return bar;
}
}  // namespace Konsole
