#include "GpuSetting.h"

#include <QByteArray>
#include <QSettings>
#include <QString>

#include <cstring>

namespace gpusetting {

namespace {

QSettings settings()
{
    return QSettings(QStringLiteral("orbis-reframe"), QStringLiteral("orbis-reframe"));
}

const QString kUuid = QStringLiteral("gpu/uuid");
const QString kVendor = QStringLiteral("gpu/vendorId");
const QString kDevice = QStringLiteral("gpu/deviceId");
const QString kName = QStringLiteral("gpu/name");

} // namespace

std::optional<core::GpuPreference> saved()
{
    const QSettings s = settings();
    const QByteArray uuid = QByteArray::fromHex(s.value(kUuid).toByteArray());
    const QString name = s.value(kName).toString();
    // Something unreadable is Automatic, not a GPU that's missing.
    if (uuid.size() != static_cast<int>(core::GpuUuid{}.size()) || name.isEmpty())
        return std::nullopt;
    core::GpuPreference p;
    std::memcpy(p.uuid.data(), uuid.constData(), p.uuid.size());
    p.vendorId = s.value(kVendor).toUInt();
    p.deviceId = s.value(kDevice).toUInt();
    p.name = name.toStdString();
    return p;
}

void applyAtStartup()
{
    if (const auto p = saved())
        core::setPreferredGpu(*p);
}

void save(const core::GpuInfo *gpu)
{
    QSettings s = settings();
    if (!gpu) {
        s.remove(QStringLiteral("gpu"));
        return;
    }
    // Hex text, so the settings file reads plainly (a QByteArray would be
    // written as @ByteArray(…)).
    const QByteArray uuid(reinterpret_cast<const char *>(gpu->uuid.data()),
                          static_cast<int>(gpu->uuid.size()));
    s.setValue(kUuid, QString::fromLatin1(uuid.toHex()));
    s.setValue(kVendor, gpu->vendorId);
    s.setValue(kDevice, gpu->deviceId);
    s.setValue(kName, QString::fromStdString(gpu->name));
}

const core::GpuInfo *nextStartGpu(const core::GpuPreference *preference)
{
    const core::GpuChoice &now = core::gpuChoice();
    const core::GpuChoice next = core::chooseGpu(now.gpus, preference, core::gpuOverrideVariable());
    const int i = next.bestIndex();
    return i < 0 ? nullptr : &now.gpus[i];
}

} // namespace gpusetting
