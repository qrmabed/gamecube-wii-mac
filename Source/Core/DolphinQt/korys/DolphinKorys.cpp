// korys kool konsoles: the GameCube and Wii apps' own pieces.
#include "DolphinKorys.h"

#include <QFileInfo>
#include <QImage>

#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "DiscIO/Enums.h"
#include "UICommon/GameFile.h"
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
}  // namespace Korys
