#include "linux/evdev_group.h"
#include "linux/event_io.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QList>
#include <QTextStream>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <libevdev/libevdev.h>
#include <libudev.h>
#include <linux/input.h>
#include <memory>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace
{

volatile std::sig_atomic_t stopRequested = 0;
void handleSignal(int) { stopRequested = 1; }

bool installSignals()
{
    stopRequested = 0;
    struct sigaction action{};
    action.sa_handler = handleSignal;
    return sigemptyset(&action.sa_mask) == 0 && sigaction(SIGINT, &action, nullptr) == 0 &&
           sigaction(SIGTERM, &action, nullptr) == 0;
}

class FdGuard
{
  public:
    explicit FdGuard(int fd) : m_fd(fd) {}
    FdGuard(const FdGuard &) = delete;
    FdGuard &operator=(const FdGuard &) = delete;
    ~FdGuard()
    {
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }

    int get() const { return m_fd; }
    bool valid() const { return m_fd >= 0; }

  private:
    int m_fd = -1;
};

struct UdevDeleter {
    void operator()(udev *ctx) const
    {
        if (ctx) {
            udev_unref(ctx);
        }
    }
};

struct EnumDeleter {
    void operator()(udev_enumerate *enumerator) const
    {
        if (enumerator) {
            udev_enumerate_unref(enumerator);
        }
    }
};

struct DeviceDeleter {
    void operator()(udev_device *device) const
    {
        if (device) {
            udev_device_unref(device);
        }
    }
};

struct EvdevDeleter {
    void operator()(libevdev *device) const
    {
        if (device) {
            libevdev_free(device);
        }
    }
};

struct VirtualKeyboardNode {
    QString path;
    dev_t deviceNumber = 0;
};

xkeys::Result<VirtualKeyboardNode> findVirtualKeyboardNode()
{
    using Found = xkeys::Result<VirtualKeyboardNode>;
    std::unique_ptr<udev, UdevDeleter> ctx(udev_new());
    if (!ctx) {
        return Found::failure(xkeys::ErrorCode::Io, QStringLiteral("Cannot initialize libudev."));
    }
    std::unique_ptr<udev_enumerate, EnumDeleter> enumerator(udev_enumerate_new(ctx.get()));
    if (!enumerator || udev_enumerate_add_match_subsystem(enumerator.get(), "input") < 0 ||
        udev_enumerate_scan_devices(enumerator.get()) < 0) {
        return Found::failure(xkeys::ErrorCode::Io, QStringLiteral("Cannot scan input devices."));
    }

    QList<VirtualKeyboardNode> matches;
    const QString targetName = QString::fromLatin1(xkeys::pad::virtualKeyboardName);
    qsizetype scanned = 0;
    for (auto *entry = udev_enumerate_get_list_entry(enumerator.get()); entry != nullptr;
         entry = udev_list_entry_get_next(entry)) {
        if (++scanned > xkeys::linux_input::maxInputNodes * 4) {
            return Found::failure(xkeys::ErrorCode::Invalid,
                                  QStringLiteral("Input inventory exceeded safe scan limit."));
        }
        const char *syspath = udev_list_entry_get_name(entry);
        if (!syspath) {
            continue;
        }
        std::unique_ptr<udev_device, DeviceDeleter> node(
            udev_device_new_from_syspath(ctx.get(), syspath));
        if (!node) {
            continue;
        }
        const QString nodePath = xkeys::linux_input::utf8Text(udev_device_get_devnode(node.get()));
        const QString nodeSyspath =
            xkeys::linux_input::utf8Text(udev_device_get_syspath(node.get()));
        if (!xkeys::linux_input::isEventPath(nodePath) ||
            !nodeSyspath.startsWith(QStringLiteral("/sys/devices/virtual/input/"))) {
            continue;
        }
        auto *parent = udev_device_get_parent_with_subsystem_devtype(node.get(), "input", nullptr);
        if (!parent) {
            continue;
        }
        const QString name =
            xkeys::linux_input::utf8Text(udev_device_get_sysattr_value(parent, "name"));
        if (name == targetName) {
            matches.append({nodePath, udev_device_get_devnum(node.get())});
        }
    }

    if (matches.isEmpty()) {
        return Found::failure(
            xkeys::ErrorCode::NotFound,
            QStringLiteral("No active '%1' found. Activate a profile in xkeys first.")
                .arg(targetName));
    }
    if (matches.size() > 1) {
        return Found::failure(
            xkeys::ErrorCode::Conflict,
            QStringLiteral("Multiple '%1' devices found; refusing ambiguous observation.")
                .arg(targetName));
    }
    return Found::success(matches.constFirst());
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("xkeys-output-observer"));
    QTextStream out(stdout);
    QTextStream err(stderr);

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Read-only observer for events emitted by the xkeys virtual keyboard "
                       "(never grabs devices or opens physical keyboards)."));
    parser.addHelpOption();
    const QCommandLineOption seconds(
        QStringLiteral("seconds"),
        QStringLiteral("Stop automatically after N seconds (1-300). Omit to run until Ctrl+C."),
        QStringLiteral("seconds"));
    parser.addOption(seconds);
    parser.process(app);

    if (!parser.positionalArguments().isEmpty()) {
        err << "Unexpected arguments. Use --help for usage." << Qt::endl;
        return 2;
    }

    int maxSeconds = 0;
    if (parser.isSet(seconds)) {
        bool ok = false;
        maxSeconds = parser.value(seconds).toInt(&ok);
        if (!ok || maxSeconds < 1 || maxSeconds > 300) {
            err << "--seconds must be an integer between 1 and 300." << Qt::endl;
            return 2;
        }
    }

    if (!installSignals()) {
        err << "Cannot install signal handlers." << Qt::endl;
        return 1;
    }

    const auto node = findVirtualKeyboardNode();
    if (!node) {
        err << node.error().message << Qt::endl;
        return 1;
    }

    const QByteArray encoded = QFile::encodeName(node.value().path);
    // Declare FdGuard before libevdev so libevdev_free() always runs before ::close().
    const FdGuard fd(::open(encoded.constData(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    if (!fd.valid()) {
        const int openErr = errno;
        err << "Cannot open " << node.value().path << " for reading: " << std::strerror(openErr)
            << Qt::endl;
        if (openErr == EACCES && xkeys::linux_input::isRegularUser()) {
            err << "Virtual uinput event nodes are root:input without uaccess; run with sudo or "
                   "verify delivery in a Wayland viewer."
                << Qt::endl;
        }
        return 1;
    }
    struct stat metadata{};
    if (::fstat(fd.get(), &metadata) != 0 || !S_ISCHR(metadata.st_mode) ||
        metadata.st_rdev != node.value().deviceNumber) {
        err << "Refusing mismatched or non-character device: " << node.value().path << Qt::endl;
        return 1;
    }

    libevdev *raw = nullptr;
    if (libevdev_new_from_fd(fd.get(), &raw) != 0 || !raw) {
        err << "Cannot inspect virtual keyboard descriptor." << Qt::endl;
        return 1;
    }
    std::unique_ptr<libevdev, EvdevDeleter> dev(raw);

    const char *actualName = libevdev_get_name(dev.get());
    if (!actualName || std::strcmp(actualName, xkeys::pad::virtualKeyboardName) != 0 ||
        libevdev_get_id_bustype(dev.get()) != BUS_VIRTUAL) {
        err << "Device identity changed before observation started." << Qt::endl;
        return 1;
    }

    out << "Observing " << actualName << " (" << node.value().path
        << ") read-only. Press Ctrl+C to stop." << Qt::endl;

    QElapsedTimer clock;
    clock.start();
    while (!stopRequested && (maxSeconds == 0 || clock.elapsed() < maxSeconds * 1000)) {
        pollfd pfd{fd.get(), POLLIN, 0};
        const int ready = ::poll(&pfd, 1, 100);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            err << "Poll error while observing virtual keyboard." << Qt::endl;
            return 1;
        }
        if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            out << "Virtual keyboard closed." << Qt::endl;
            break;
        }
        if (ready == 0) {
            continue;
        }

        while (!stopRequested) {
            input_event ev{};
            const int rc = libevdev_next_event(dev.get(), LIBEVDEV_READ_FLAG_NORMAL, &ev);
            if (rc == -EAGAIN) {
                break;
            }
            if (rc == -EINTR) {
                continue;
            }
            if (rc == LIBEVDEV_READ_STATUS_SYNC) {
                out << "SYN_DROPPED" << Qt::endl;
                while (libevdev_next_event(dev.get(), LIBEVDEV_READ_FLAG_SYNC, &ev) ==
                       LIBEVDEV_READ_STATUS_SYNC) {
                }
                continue;
            }
            if (rc != LIBEVDEV_READ_STATUS_SUCCESS) {
                out << "Virtual keyboard closed." << Qt::endl;
                return 0;
            }
            if (ev.type == EV_KEY) {
                const char *codeName = libevdev_event_code_get_name(EV_KEY, ev.code);
                const char *state = ev.value == 1 ? "Down" : (ev.value == 0 ? "Up" : "Repeat");
                out << state << ' ' << (codeName ? codeName : "KEY") << " (" << ev.code << ')'
                    << Qt::endl;
            } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                out << "SYN_REPORT" << Qt::endl;
            }
        }
    }

    return 0;
}
