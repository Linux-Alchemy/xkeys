#pragma once

#include "tartarus_device.h"

#include <QJsonObject>

#include <functional>
#include <optional>

namespace xkeys::pad
{

struct Event {
    int type = 0;
    int code = 0;
    int value = 0;
    qint64 timestampUs = 0;
};

// Hardware-independent observation contract. Tests supply fake descriptors and time.
class Io
{
  public:
    virtual ~Io() = default;
    virtual Result<void> open(int source, const InterfaceDescriptor &expected) = 0;
    virtual Result<void> grab(int source) = 0;
    virtual Result<void> validate(const TartarusDescriptor &expected) = 0;
    virtual Result<bool> neutral(int source) = 0;
    virtual Result<std::optional<Event>> read(int source) = 0;
    virtual void close(int source) = 0;
    virtual qint64 elapsedMs() const = 0;
    virtual qint64 eventTimeUs() const = 0;
    virtual bool cancelled() const = 0;
    virtual void wait(int milliseconds) = 0;
    virtual bool publish(const QJsonObject &frame) = 0;
};

// A diagnostic sample, not persistent Test mode. Returns nonzero for unusable samples.
int observe(const TartarusDescriptor &device, const QString &label, int durationMs, Io &io);
// Explicit hardware entry point; never called by demo mode or default tests.
int capture(const QString &label, int durationMs);
// Supervised worker entry point executed in a fresh child process.
int runWorker(const QString &label, int durationMs);
// The supervisor owns no devices; tests exercise this with synthetic workers.
int supervise(const std::function<int()> &operation, int timeoutMs);

} // namespace xkeys::pad
