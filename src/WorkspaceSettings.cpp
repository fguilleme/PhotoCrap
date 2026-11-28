#include "WorkspaceSettings.h"
#include "RawImageReader.h"

#include <QDir>
#include <QMap>
#include <QSet>
#include <QSettings>

WorkspaceSettings::WorkspaceSettings(QObject *_parent, bool _persist)
    : QObject(_parent), m_persist(_persist)
{
    if (m_persist) {
        m_rawDenoise = RawImageReader::denoiseByDefault();
        m_useShiftToCycleTools = QSettings().value("tools/useShiftToCycle", true).toBool();
        m_autoCreatePaintLayer = QSettings().value("tools/autoCreatePaintLayer", true).toBool();
        m_springLoadedTools    = QSettings().value("tools/springLoaded", true).toBool();
        m_hiddenLayerAdjustments = QSettings().value(QStringLiteral("workspace/hiddenLayerAdjustments")).toStringList();
        m_layout               = QSettings().value(QStringLiteral("workspace/layout")).toMap();
        m_portraitLayout = QSettings().value(QStringLiteral("workspace/portraitLayout")).toMap();
        m_portraitWorkspace = QSettings().value(QStringLiteral("workspace/portrait"), false).toBool();
        m_toolLayout           = QSettings().value(QStringLiteral("workspace/toolLayout")).toList();
        m_planeRamMiB      = qBound(0, QSettings().value("cache/planeRamMiB", 256).toInt(), 4096);
        m_scratchDiskGiB   = qBound(0, QSettings().value("cache/diskGiB", 4).toInt(), 64);
        m_scratchDirectory = QSettings().value("cache/directory").toString();
        m_textureCacheMiB  = qBound(0, QSettings().value("cache/textureMiB", 64).toInt(), 1024);
        if (!m_scratchDirectory.isEmpty() && !QDir::isAbsolutePath(m_scratchDirectory))
            m_scratchDirectory.clear();
    }
    m_toolLayout = normalizedToolLayout(m_toolLayout);
}

QVariantList WorkspaceSettings::defaultToolLayout()
{
    const auto group = [](const char *_id, const char *_shortcut, const char *_key,
                          const char *_active, std::initializer_list<const char *> _tools) {
        QStringList tools;
        for (const char *tool : _tools)
            tools.append(QString::fromLatin1(tool));
        return QVariantMap{{QStringLiteral("id"), QString::fromLatin1(_id)},
                           {QStringLiteral("shortcut"), QString::fromLatin1(_shortcut)},
                           {QStringLiteral("key"), QString::fromLatin1(_key)},
                           {QStringLiteral("active"), QString::fromLatin1(_active)},
                           {QStringLiteral("tools"), tools},
                           {QStringLiteral("hidden"), QStringList{}}};
    };
    return {
        group("move", "toolMove", "V", "move", {"move", "artboard"}),
        group("selection", "toolSelect", "M", "select",
              {"select", "ellipticalSelect", "singleRowSelect", "singleColumnSelect"}),
        group("lasso", "toolLasso", "L", "lasso",
              {"selectionBrush", "lasso", "polygonalLasso", "magneticLasso"}),
        group("smartSelection", "toolSmartSelection", "W", "quickSelection",
              {"objectSelection", "quickSelection", "magicWand"}),
        group("crop", "toolCrop", "C", "crop", {"crop", "perspectiveCrop", "slice", "sliceSelect"}),
        group("frame", "", "K", "frame", {"frame"}),
        group("measure", "toolPicker", "I", "picker",
              {"picker", "colorSampler", "ruler", "note", "count"}),
        group("healing", "toolHealing", "J", "redEye",
              {"spotHealing", "remove", "healing", "patch", "contentAwareMove", "redEye"}),
        group("brush", "toolBrush", "B", "brush",
              {"brush", "pencil", "colorReplacement", "mixerBrush"}),
        group("stamp", "toolStamp", "S", "cloneStamp", {"cloneStamp", "patternStamp"}),
        group("historyBrush", "toolHistoryBrush", "Y", "historyBrush",
              {"historyBrush", "artHistoryBrush"}),
        group("eraser", "toolEraser", "E", "eraser", {"eraser", "backgroundEraser", "magicEraser"}),
        group("paint", "toolFill", "G", "gradient", {"gradient", "fill"}),
        group("blur", "", "", "blur", {"blur", "sharpen", "smudge"}),
        group("adjustmentBrush", "", "", "adjustmentBrush", {"adjustmentBrush"}),
        group("dodge", "toolDodge", "O", "dodge", {"dodge", "burn", "sponge"}),
        group("pen", "toolPen", "P", "pen", {"pen", "freeformPen", "curvaturePen", "convertPoint"}),
        group("type", "toolText", "T", "text",
              {"text", "verticalText", "verticalTypeMask", "horizontalTypeMask"}),
        group("pathSelection", "toolPathSelection", "A", "pathSelection",
              {"pathSelection", "directSelection"}),
        group("shape", "toolRectangle", "U", "rectangle",
              {"rectangle", "ellipse", "triangle", "polygon", "star", "line", "customShape"}),
        group("hand", "toolHand", "H", "hand", {"hand", "rotateView"}),
        group("zoom", "toolZoom", "Z", "zoomTool", {"zoomTool"})};
}

QVariantList WorkspaceSettings::normalizedToolLayout(const QVariantList &_layout)
{
    const QVariantList defaults = defaultToolLayout();
    if (_layout.isEmpty())
        return defaults;

    QMap<QString, QVariantMap> defaultsById;
    for (const QVariant &entry : defaults) {
        const QVariantMap group = entry.toMap();
        defaultsById.insert(group.value(QStringLiteral("id")).toString(), group);
    }

    QVariantList  result;
    QSet<QString> seen;
    for (const QVariant &entry : _layout) {
        const QVariantMap saved = entry.toMap();
        const QString     id    = saved.value(QStringLiteral("id")).toString();
        if (!defaultsById.contains(id) || seen.contains(id))
            continue;
        QVariantMap       group     = defaultsById.value(id);
        const QStringList available = group.value(QStringLiteral("tools")).toStringList();
        QStringList       ordered;
        for (const QString &tool : saved.value(QStringLiteral("tools")).toStringList())
            if (available.contains(tool) && !ordered.contains(tool))
                ordered.append(tool);
        for (const QString &tool : available)
            if (!ordered.contains(tool))
                ordered.append(tool);
        QStringList hidden;
        for (const QString &tool : saved.value(QStringLiteral("hidden")).toStringList())
            if (available.contains(tool))
                hidden.append(tool);
        const QString active = saved.value(QStringLiteral("active")).toString();
        group.insert(QStringLiteral("tools"), ordered);
        group.insert(QStringLiteral("hidden"), hidden);
        if (available.contains(active))
            group.insert(QStringLiteral("active"), active);
        result.append(group);
        seen.insert(id);
    }
    for (const QVariant &entry : defaults) {
        const QVariantMap group = entry.toMap();
        if (!seen.contains(group.value(QStringLiteral("id")).toString()))
            result.append(group);
    }
    return result;
}

void WorkspaceSettings::setHiddenLayerAdjustments(const QStringList &entries)
{
    if (entries == m_hiddenLayerAdjustments)
        return;
    m_hiddenLayerAdjustments = entries;
    if (m_persist)
        QSettings().setValue(QStringLiteral("workspace/hiddenLayerAdjustments"), entries);
    emit hiddenLayerAdjustmentsChanged();
}

void WorkspaceSettings::saveLayout(const QVariantMap &_layout)
{
    auto &current = m_portraitWorkspace ? m_portraitLayout : m_layout;
    if (current == _layout)
        return;
    current = _layout;
    if (m_persist)
        QSettings().setValue(m_portraitWorkspace ? QStringLiteral("workspace/portraitLayout")
                                               : QStringLiteral("workspace/layout"), current);
    emit layoutChanged();
}

void WorkspaceSettings::setPortraitWorkspace(bool active)
{
    if (m_portraitWorkspace == active)
        return;
    m_portraitWorkspace = active;
    if (m_persist)
        QSettings().setValue(QStringLiteral("workspace/portrait"), active);
    emit portraitWorkspaceChanged();
    emit layoutChanged();
}

void WorkspaceSettings::saveToolLayout(const QVariantList &_layout)
{
    const QVariantList normalized = normalizedToolLayout(_layout);
    if (m_toolLayout == normalized)
        return;
    m_toolLayout = normalized;
    if (m_persist)
        QSettings().setValue(QStringLiteral("workspace/toolLayout"), m_toolLayout);
    emit toolLayoutChanged();
}

void WorkspaceSettings::resetToolLayout()
{
    const QVariantList defaults = defaultToolLayout();
    if (m_toolLayout == defaults)
        return;
    m_toolLayout = defaults;
    if (m_persist)
        QSettings().remove(QStringLiteral("workspace/toolLayout"));
    emit toolLayoutChanged();
}

void WorkspaceSettings::setUseShiftToCycleTools(bool _value)
{
    if (m_useShiftToCycleTools == _value)
        return;
    m_useShiftToCycleTools = _value;
    if (m_persist)
        QSettings().setValue("tools/useShiftToCycle", _value);
    emit toolBehaviorChanged();
}
void WorkspaceSettings::setSpringLoadedTools(bool _value)
{
    if (m_springLoadedTools == _value)
        return;
    m_springLoadedTools = _value;
    if (m_persist)
        QSettings().setValue("tools/springLoaded", _value);
    emit toolBehaviorChanged();
}

void WorkspaceSettings::setScratchDiskGiB(int _value)
{
    _value = qBound(0, _value, 64);
    if (_value == m_scratchDiskGiB)
        return;
    m_scratchDiskGiB = _value;
    if (m_persist)
        QSettings().setValue("cache/diskGiB", _value);
    emit scratchCacheChanged();
}
void WorkspaceSettings::setTextureCacheMiB(int _value)
{
    _value = qBound(0, _value, 1024);
    if (_value == m_textureCacheMiB)
        return;
    m_textureCacheMiB = _value;
    if (m_persist)
        QSettings().setValue("cache/textureMiB", _value);
    emit textureCacheChanged();
}
void WorkspaceSettings::setScratchDirectory(const QString &_value)
{
    if (!_value.isEmpty() && !QDir::isAbsolutePath(_value))
        return;
    const QString directory = _value.isEmpty() ? QString{} : QDir::cleanPath(_value);
    if (directory == m_scratchDirectory)
        return;
    m_scratchDirectory = directory;
    if (m_persist)
        QSettings().setValue("cache/directory", directory);
    emit scratchCacheChanged();
}
void WorkspaceSettings::setScratchDirectoryUrl(const QUrl &_url)
{
    if (_url.isLocalFile())
        setScratchDirectory(_url.toLocalFile());
}

void WorkspaceSettings::setRawDenoise(bool value)
{
    if (m_rawDenoise == value)
        return;
    m_rawDenoise = value;
    if (m_persist)
        QSettings().setValue("raw/denoise", value);
    emit rawDenoiseChanged();
}

void WorkspaceSettings::setAutoCreatePaintLayer(bool _value)
{
    if (m_autoCreatePaintLayer == _value)
        return;
    m_autoCreatePaintLayer = _value;
    if (m_persist)
        QSettings().setValue("tools/autoCreatePaintLayer", _value);
    emit toolBehaviorChanged();
}

void WorkspaceSettings::setPlaneRamMiB(int value)
{
    value = qBound(0, value, 4096);
    if (value == m_planeRamMiB)
        return;
    m_planeRamMiB = value;
    if (m_persist)
        QSettings().setValue("cache/planeRamMiB", value);
    emit planeRamChanged();
}
