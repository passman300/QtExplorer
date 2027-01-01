#pragma once

#include <QByteArray>
#include <QString>

#include <optional>

// Decodes the beginning of a file as text: by byte order mark, then UTF-8, then UTF-16
// without a mark, then Windows-1252. Nothing if the bytes look like binary data.
// `truncated` says that the file goes on, so a cut-off last character is not held against it.
std::optional<QString> decodeText(const QByteArray &bytes, bool truncated);

// Makes text cheap to lay out: lines beyond `limit` characters are broken, because one line
// of 256 KB takes a text widget far longer than thousands of normal ones.
QString breakLongLines(const QString &text, int limit = 2000);
