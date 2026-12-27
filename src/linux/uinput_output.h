#pragma once

#include "core/types.h"

#include <QList>
#include <QString>

#include <memory>

namespace xkeys::pad
{

// Device-agnostic virtual keyboard output seam (Phase 4).
// Test mode never opens or writes to OutputDevice.
inline constexpr const char *virtualKeyboardName = "xkeys virtual keyboard";

class OutputDevice
{
  public:
    virtual ~OutputDevice() = default;
    virtual Result<void> open() = 0;
    virtual Result<void> write(const OutputBatch &batch) = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
};

// Injectable low-level seam for UinputOutputDevice unit tests.
class UinputBackend
{
  public:
    virtual ~UinputBackend() = default;
    virtual Result<void> create(const QString &name, const QList<int> &keyCodes) = 0;
    virtual Result<void> writeEvent(int type, int code, int value) = 0;
    virtual void destroy() = 0;
    virtual bool isOpen() const = 0;
};

std::unique_ptr<OutputDevice> createLinuxOutputDevice();
std::unique_ptr<OutputDevice> createUinputOutputDevice(std::unique_ptr<UinputBackend> backend);

} // namespace xkeys::pad
