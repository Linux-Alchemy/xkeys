#include "linux/tartarus_device.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>

#include <algorithm>

namespace
{
QJsonArray codes(const QSet<int> &values)
{
    auto sorted = values.values();
    std::ranges::sort(sorted);
    QJsonArray result;
    for (int value : sorted) {
        result.append(value);
    }
    return result;
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().size() != 1) {
        QTextStream(stderr) << "Usage: xkeys-device-report (metadata only; no input capture)\n";
        return 2;
    }
    const auto inventory = xkeys::inventoryTartarus();
    if (!inventory) {
        QTextStream(stderr) << inventory.error().message << '\n';
        return 1;
    }
    QJsonArray interfaces;
    for (const auto &item : inventory.value()) {
        interfaces.append(QJsonObject{{QStringLiteral("usbParent"), item.usbParent},
                                      {QStringLiteral("path"), item.path},
                                      {QStringLiteral("interface"), item.interfaceNumber},
                                      {QStringLiteral("complete"), item.complete},
                                      {QStringLiteral("readable"), item.readable},
                                      {QStringLiteral("events"), codes(item.events)},
                                      {QStringLiteral("keys"), codes(item.keys)},
                                      {QStringLiteral("relativeAxes"), codes(item.relativeAxes)}});
    }
    const auto selected = xkeys::discoverTartarus(inventory.value());
    const QJsonObject report{
        {QStringLiteral("metadataOnly"), true},
        {QStringLiteral("identityVerified"), bool(selected)},
        {QStringLiteral("captureReady"), false},
        {QStringLiteral("reason"), selected ? QString{} : selected.error().message},
        {QStringLiteral("interfaces"), interfaces}};
    QTextStream(stdout) << QJsonDocument(report).toJson();
    return selected ? 0 : 1;
}
