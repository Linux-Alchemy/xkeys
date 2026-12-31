#pragma once

#include "evdev_group.h"
#include "tartarus_device.h"

#include <QObject>

#include <memory>
#include <optional>
#include <vector>

namespace xkeys::pad
{

inline constexpr int maxSyncSteps = 128;

// Shared evdev handle-group logic used by both TartarusDevicePort and --capture-pad.
class TartarusHandleGroup
{
  public:
    void resize(qsizetype count);
    qsizetype size() const { return static_cast<qsizetype>(m_handles.size()); }

    Result<int> open(int source, const InterfaceDescriptor &expected, int labelIndex);
    Result<void> grab(int source, int labelIndex);
    Result<void> validate(const TartarusDescriptor &expected) const;
    Result<bool> neutral(int source, const QString &disconnectedError = {}) const;
    Result<linux_input::ReadStatus> nextEvent(int source, input_event &event,
                                              const QString &ioError);
    void close(int source);
    void closeAll();

    const std::vector<linux_input::EvdevHandle> &handles() const { return m_handles; }

  private:
    std::vector<linux_input::EvdevHandle> m_handles;
};

// Device-agnostic physical-pad acquisition seam (ADR 0007).
// Implementations own device discovery, grouped grabs, and raw-to-ControlEvent decoding.
class DevicePort : public QObject
{
    Q_OBJECT

  public:
    explicit DevicePort(QObject *parent = nullptr) : QObject(parent) {}
    ~DevicePort() override = default;

    // Discover, grab, drain, and verify neutrality; rolls back grabs on failure.
    virtual Result<void> acquire() = 0;
    virtual Result<bool> verifyAndCheckNeutral() = 0;
    virtual Result<void> drainPending() = 0;
    virtual void release() = 0;
    virtual bool isAcquired() const = 0;

  signals:
    void controlEvent(const ControlEvent &event);
    void decodeError(const QString &reason);
    void syncDropped(const QString &reason);
    void deviceLost(const QString &reason);
};

// Injectable descriptor seam for TartarusDevicePort rollback & QSocketNotifier tests.
class TartarusBackend
{
  public:
    virtual ~TartarusBackend() = default;
    virtual Result<TartarusDescriptor> discover() = 0;
    virtual Result<int> open(int source, const InterfaceDescriptor &expected) = 0;
    virtual Result<void> grab(int source, int interfaceNumber) = 0;
    virtual Result<void> validate(const TartarusDescriptor &expected) = 0;
    virtual Result<bool> neutral(int source) = 0;
    virtual Result<std::optional<InputEvent>> read(int source) = 0;
    virtual void close(int source) = 0;
    // Optional event-driven topology change descriptor (e.g., udev_monitor netlink fd).
    virtual int topologyFd() const { return -1; }
    virtual void drainTopologyEvents() {}
    virtual void closeTopology() {}
    virtual bool needsPollingFallback() const { return false; }
};

std::unique_ptr<DevicePort> createLinuxDevicePort(QObject *parent = nullptr);
std::unique_ptr<DevicePort> createTartarusDevicePort(std::unique_ptr<TartarusBackend> backend,
                                                     QObject *parent = nullptr);

} // namespace xkeys::pad
