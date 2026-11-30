#pragma once

#include <QString>
#include <QStringList>

namespace studio {

QString logDirectory();
void logEvent(const QString &event, const QString &detail = {});
QStringList recentLog(int count);

}
