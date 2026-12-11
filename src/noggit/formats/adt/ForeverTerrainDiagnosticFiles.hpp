// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QDir>
#include <QSaveFile>
#include <QTemporaryDir>

#include <initializer_list>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace Noggit::Formats::ADT::ForeverTerrainDiagnostic
{
  using CaptureFile = std::pair<QString, std::string>;

  inline QString writeCapture(std::span<CaptureFile const> files)
  {
    QTemporaryDir directory(QDir::current().absoluteFilePath(QStringLiteral("noggit-forever-terrain-XXXXXX")));
    if (!directory.isValid()) throw std::runtime_error(directory.errorString().toStdString());
    for (auto const& [filename, content] : files)
    {
      QSaveFile file(directory.filePath(filename));
      file.setDirectWriteFallback(false);
      if (!file.open(QIODevice::WriteOnly)
          || file.write(content.data(), static_cast<qint64>(content.size())) != static_cast<qint64>(content.size())
          || !file.commit())
        throw std::runtime_error(file.fileName().toStdString() + ": " + file.errorString().toStdString());
    }
    directory.setAutoRemove(false);
    return directory.path();
  }

  inline QString writeCapture(std::initializer_list<CaptureFile> files)
  {
    return writeCapture(std::span(files.begin(), files.size()));
  }
}
