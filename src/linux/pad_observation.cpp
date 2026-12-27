#include "pad_capture_cli.h"

#include <QJsonArray>
#include <QList>

#include <algorithm>
#include <linux/input-event-codes.h>

namespace xkeys::pad
{
namespace
{
constexpr int batchLimit = 128;
constexpr int eventLimit = 8192;
constexpr int drainMs = 2000;

class Observation
{
  public:
    Observation(const TartarusDescriptor &device, const QString &label, int durationMs, Io &io)
        : m_device(device), m_label(label), m_durationMs(durationMs), m_io(io),
          m_sourceCount(static_cast<int>(device.interfaces.size())), m_open(m_sourceCount, false),
          m_grabbed(m_sourceCount, false)
    {
    }

    ~Observation() { closeAll(); }

    int run()
    {
        const auto checked = discoverTartarus(m_device.interfaces);
        if (!checked || checked.value().usbParent != m_device.usbParent ||
            checked.value().interfaces != m_device.interfaces || m_sourceCount <= 0 ||
            m_durationMs < 2000 || m_durationMs > 15000 || m_label.isEmpty() ||
            m_label.size() > 64) {
            return finish(QStringLiteral("error"), QStringLiteral("Invalid observation request."));
        }
        for (int source = 0; source < m_sourceCount; ++source) {
            if (m_io.cancelled()) {
                return finish(QStringLiteral("cancelled"), QStringLiteral("Capture cancelled."));
            }
            const auto opened = m_io.open(source, m_device.interfaces[source]);
            if (!opened) {
                return finish(QStringLiteral("error"), opened.error().message);
            }
            m_open[source] = true;
        }
        const auto verified = m_io.validate(m_device);
        if (!verified) {
            return finish(QStringLiteral("error"), verified.error().message);
        }
        if (const auto error = checkNeutral(); !error.isEmpty()) {
            return finish(QStringLiteral("error"), error);
        }
        for (int source = 0; source < m_sourceCount; ++source) {
            if (m_io.cancelled()) {
                return finish(QStringLiteral("cancelled"), QStringLiteral("Capture cancelled."));
            }
            const auto grabbed = m_io.grab(source);
            if (!grabbed) {
                return finish(QStringLiteral("error"), grabbed.error().message);
            }
            m_grabbed[source] = true;
        }
        const auto armed = m_io.validate(m_device);
        if (!armed) {
            return finish(QStringLiteral("error"), armed.error().message);
        }
        if (const auto error = checkNeutral(); !error.isEmpty()) {
            return finish(QStringLiteral("error"), error);
        }
        // Reject meaningful input queued while acquiring the group. Do not label
        // a pre-Ready press as evidence for the requested physical control.
        for (int source = 0; source < m_sourceCount; ++source) {
            bool empty = false;
            for (int count = 0; count < batchLimit; ++count) {
                const auto event = m_io.read(source);
                if (!event) {
                    return finish(QStringLiteral("error"), event.error().message);
                }
                if (!event.value()) {
                    empty = true;
                    break;
                }
                if (event.value()->type != EV_SYN && event.value()->type != EV_MSC) {
                    return finish(QStringLiteral("error"),
                                  QStringLiteral(
                                      "Input changed while preparing. Release the pad and retry."));
                }
            }
            if (!empty) {
                return finish(QStringLiteral("error"),
                              QStringLiteral("Input queue did not settle."));
            }
        }
        if (m_io.cancelled()) {
            return finish(QStringLiteral("cancelled"), QStringLiteral("Capture cancelled."));
        }
        const qint64 readyTime = m_io.eventTimeUs();
        if (readyTime < 0) {
            return finish(QStringLiteral("error"),
                          QStringLiteral("Cannot read the capture clock."));
        }
        QJsonArray sources;
        for (const auto &item : m_device.interfaces) {
            sources.append(QJsonObject{{QStringLiteral("interface"), item.interfaceNumber},
                                       {QStringLiteral("path"), item.path}});
        }
        if (!send({{QStringLiteral("type"), QStringLiteral("ready")},
                   {QStringLiteral("durationMs"), m_durationMs},
                   {QStringLiteral("sources"), sources}})) {
            return finish(QStringLiteral("error"), QStringLiteral("Capture output closed."));
        }
        const qint64 deadline = m_io.elapsedMs() + m_durationMs;
        qint64 nextValidation = m_io.elapsedMs() + 250;
        while (m_io.elapsedMs() < deadline) {
            if (m_io.cancelled()) {
                return finish(QStringLiteral("cancelled"), QStringLiteral("Capture cancelled."));
            }
            if (m_io.elapsedMs() >= nextValidation) {
                const auto current = m_io.validate(m_device);
                if (!current) {
                    return finish(QStringLiteral("error"), current.error().message);
                }
                nextValidation = m_io.elapsedMs() + 250;
            }
            for (int source = 0; source < m_sourceCount; ++source) {
                for (int count = 0; count < batchLimit; ++count) {
                    const auto event = m_io.read(source);
                    if (!event) {
                        return finish(QStringLiteral("error"), event.error().message);
                    }
                    if (!event.value()) {
                        break;
                    }
                    if (++m_events > eventLimit) {
                        return finish(QStringLiteral("error"),
                                      QStringLiteral("Capture event limit exceeded."));
                    }
                    const auto &value = *event.value();
                    if (value.timestampUs < readyTime && value.type != EV_SYN &&
                        value.type != EV_MSC) {
                        return finish(
                            QStringLiteral("error"),
                            QStringLiteral(
                                "Input arrived before Ready; release the pad and retry."));
                    }
                    m_activity = m_activity || value.type == EV_KEY || value.type == EV_REL ||
                                 value.type == EV_ABS;
                    if (!send({{QStringLiteral("type"), QStringLiteral("event")},
                               {QStringLiteral("interface"),
                                m_device.interfaces[source].interfaceNumber},
                               {QStringLiteral("eventType"), value.type},
                               {QStringLiteral("code"), value.code},
                               {QStringLiteral("value"), value.value},
                               {QStringLiteral("timestampUs"), value.timestampUs}})) {
                        return finish(QStringLiteral("error"),
                                      QStringLiteral("Capture output closed."));
                    }
                }
            }
            m_io.wait(10);
        }
        return finish(
            m_activity ? QStringLiteral("complete") : QStringLiteral("error"),
            m_activity
                ? QStringLiteral("Sample ended. Review raw events before assigning a mapping.")
                : QStringLiteral("No control activity observed; repeat this sample."));
    }

  private:
    bool send(QJsonObject frame)
    {
        frame.insert(QStringLiteral("label"), m_label);
        frame.insert(QStringLiteral("version"), 1);
        return m_io.publish(frame);
    }

    QString checkNeutral()
    {
        for (int source = 0; source < m_sourceCount; ++source) {
            const auto neutral = m_io.neutral(source);
            if (!neutral) {
                return neutral.error().message;
            }
            if (!neutral.value()) {
                return QStringLiteral("Release every pad control before starting capture.");
            }
        }
        return {};
    }

    void closeAll()
    {
        for (int source = 0; source < m_sourceCount; ++source) {
            if (m_open[source]) {
                m_io.close(source);
                m_open[source] = false;
                m_grabbed[source] = false;
            }
        }
    }

    int finish(QString type, QString reason)
    {
        const auto deadline = m_io.elapsedMs() + drainMs;
        bool neutral = false;
        bool drainNotified = false;
        do {
            neutral = true;
            for (int source = 0; source < m_sourceCount; ++source) {
                if (!m_grabbed[source]) {
                    continue;
                }
                // Keep a bounded drain even when a source has disappeared or lost sync.
                for (int count = 0; count < batchLimit; ++count) {
                    const auto event = m_io.read(source);
                    if (!event || !event.value()) {
                        break;
                    }
                    // A sample ending during input is incomplete, even if neutral now.
                    if (type == QStringLiteral("complete") && event.value()->type != EV_SYN &&
                        event.value()->type != EV_MSC) {
                        type = QStringLiteral("error");
                        reason = QStringLiteral(
                            "Input continued at the deadline; repeat and release earlier.");
                    }
                }
                const auto state = m_io.neutral(source);
                neutral = neutral && state && state.value();
            }
            if (neutral || m_io.elapsedMs() >= deadline) {
                break;
            }
            if (!drainNotified) {
                send({{QStringLiteral("type"), QStringLiteral("draining")},
                      {QStringLiteral("reason"), QStringLiteral("Release all pad controls now.")}});
                drainNotified = true;
                if (type == QStringLiteral("complete")) {
                    type = QStringLiteral("error");
                    reason =
                        QStringLiteral("Control held at the deadline; repeat and release earlier.");
                }
            }
            m_io.wait(10);
        } while (true);
        if (!neutral) {
            type = QStringLiteral("error");
            reason += QStringLiteral(" Safety deadline reached; release all held controls.");
        }
        closeAll();
        const bool sent = send({{QStringLiteral("type"), type},
                                {QStringLiteral("reason"), reason},
                                {QStringLiteral("captureReleased"), true},
                                {QStringLiteral("eventCount"), m_events}});
        return sent && type == QStringLiteral("complete") ? 0 : 1;
    }

    const TartarusDescriptor &m_device;
    QString m_label;
    int m_durationMs;
    Io &m_io;
    int m_sourceCount;
    QList<bool> m_open;
    QList<bool> m_grabbed;
    int m_events = 0;
    bool m_activity = false;
};
} // namespace

int observe(const TartarusDescriptor &device, const QString &label, int durationMs, Io &io)
{
    return Observation(device, label, durationMs, io).run();
}

} // namespace xkeys::pad
