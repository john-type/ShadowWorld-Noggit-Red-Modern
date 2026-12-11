// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QDir>
#include <QSaveFile>
#include <QTemporaryDir>

#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>

namespace Noggit::Formats::ADT::ForeverTerrainDiagnostic
{
  inline QString writeCapture(std::initializer_list<std::pair<QString, std::string>> files)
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
}
