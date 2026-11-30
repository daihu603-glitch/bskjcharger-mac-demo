#pragma once

#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

#include <functional>
#include <vector>

class UiText {
public:
    QString get(const char *key) const;
    void watch(std::function<void()> refresh);
    void setEnglish(bool value);
    bool english() const { return english_; }

    QLabel *label(const char *key, const QString &role = {});
    QPushButton *button(const char *key, bool primary = false);

private:
    bool english_ = false;
    std::vector<std::function<void()>> refresh_;
};

QLabel *textLabel(const QString &text = {}, const QString &role = {});
QFrame *panel(QVBoxLayout *&layout);
QScrollArea *scrollPage(QVBoxLayout *&layout);
QString sizeText(qint64 size);
QString saveStudioFile(const QString &path, const std::function<bool(QIODevice &)> &write);
