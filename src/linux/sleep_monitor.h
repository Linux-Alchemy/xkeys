#pragma once

#include <QObject>

#include <memory>

namespace xkeys::pad
{

// Injectable system suspend/resume seam backed by systemd-logind PrepareForSleep(bool).
// Screen lock/unlock signals are deliberately not subscribed so Active mappings survive lock.
class SleepMonitor : public QObject
{
    Q_OBJECT

  public:
    explicit SleepMonitor(QObject *parent = nullptr) : QObject(parent) {}
    ~SleepMonitor() override = default;

    virtual bool isActive() const { return false; }

  signals:
    void prepareForSleep(bool sleeping);
};

std::unique_ptr<SleepMonitor> createLogindSleepMonitor(QObject *parent = nullptr);

} // namespace xkeys::pad
