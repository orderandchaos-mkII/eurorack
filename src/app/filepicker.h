#pragma once

#include <QObject>
#include <QUrl>

// Abstract file picker interface following Omacut (MIT, David Heinemeier Hansson),
// allowing tests to inject a fake picker without touching D-Bus portals.
class FilePicker : public QObject {
    Q_OBJECT

public:
    explicit FilePicker(QObject *parent = nullptr) : QObject(parent) {}
    ~FilePicker() override = default;

    virtual void openPatch() = 0;
    virtual void savePatch(const QUrl &suggestedUrl) = 0;
    virtual void openFolder() {}

signals:
    void openSelected(const QUrl &url);
    void saveSelected(const QUrl &url);
    void folderSelected(const QUrl &url);
    void failed(const QString &message);
};
