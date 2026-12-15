import QtQuick
import "Studio.js" as Studio
import "MenuVisibility.js" as MenuVisibility
import QtQuick.Controls
// Bundle the desktop skins used by Qt Quick fallback dialogs.
import QtQuick.Controls.Fusion as DialogFusion
import QtQuick.Layouts
import QtQuick.Dialogs
import QtQml.Models
import PhotoCrap.Native 1.0

ApplicationWindow {
    id: window
    readonly property ImageDocument editor: documents.activeDocument
    readonly property bool hasDocument: editor.width > 0 && editor.height > 0
    readonly property var aiImages: documents.activeAi
    readonly property var meshy: documents.activeMeshy
    readonly property bool activeAiWork: aiImages.busy || aiImages.pendingResult || meshy.busy
    property var quitApprovedIds: []
    property bool quittingDocuments: false
    property var pendingNativeFiles: []
    Binding { target: documents; property: "activationBlocked"; value: window.blockingModalOpen || window.saveInFlight || window.quittingDocuments }
    Binding { target: mcpHost; property: "interactionBlocked"; value: window.modalOpen || layerPropertiesDialog.visible || drawingArea.pressed }
    width: 1480
    height: 940
    minimumWidth: 1000
    minimumHeight: 680
    visible: true
    title: hasDocument ? (editor.modified ? "● " : "") + editor.name + " — PhotoCrap" : "PhotoCrap"
    color: Studio.rail
    font.pixelSize: 12
    palette.window: Studio.panel
    palette.windowText: Studio.ink
    palette.base: Studio.field
    palette.alternateBase: Studio.raised
    palette.text: Studio.ink
    palette.button: Studio.raised
    palette.buttonText: Studio.ink
    palette.highlight: Studio.selected
    palette.highlightedText: Studio.ink
    palette.mid: Studio.line
    palette.dark: Studio.muted
    palette.light: Studio.raised
    palette.midlight: Studio.line
    palette.shadow: Studio.field
    palette.toolTipBase: Studio.raised
    palette.toolTipText: Studio.ink
    palette.placeholderText: Studio.muted
    property real zoom: 0.6
    property string peerId: ""
    property bool editorOnRight: false
    property var peerView: null
    property bool viewsLinked: false
    readonly property bool sideBySide: peerId !== ""
    readonly property ImageDocument peerDocument: sideBySide
        ? (documents.documents.find(d => d.id === peerId)?.document ?? null) : null
    function toggleSideBySide() {
        if (sideBySide) {
            peerId = ""
            peerView = null
        } else if (documents.count >= 2) {
            const tabs = documents.documents
            const index = tabs.findIndex(d => d.id === documents.activeId)
            editorOnRight = false
            peerView = null
            peerId = tabs[index > 0 ? index - 1 : 1].id
            Qt.callLater(window.fitCanvas)
        }
    }
    function toggleViewLink() {
        if (!sideBySide) return
        if (viewsLinked) peerView = peerImage.view
        viewsLinked = !viewsLinked
    }
    // Scroll coordinates are the point at the viewport centre, measured on
    // the zoomed artboard. Map that point through each image's own rotation.
    function correspondingView(view, target, angle) {
        if (!view.width || !view.height || !target.width || !target.height) return null
        const scale = view.zoom
        const dx = view.x / scale - view.width / 2
        const dy = view.y / scale - view.height / 2
        const a = view.rotation * Math.PI / 180, b = angle * Math.PI / 180
        const x = (dx * Math.cos(a) + dy * Math.sin(a)) * target.width / view.width
        const y = (dy * Math.cos(a) - dx * Math.sin(a)) * target.height / view.height
        return {zoom: scale, rotation: angle, width: target.width, height: target.height,
                x: clampScroll(scale * (target.width / 2 + x * Math.cos(b) - y * Math.sin(b)), scale * target.width),
                y: clampScroll(scale * (target.height / 2 + x * Math.sin(b) + y * Math.cos(b)), scale * target.height)}
    }
    function navigateFromPeer(scale, x, y) {
        if (!viewsLinked || !peerDocument) return
        const view = correspondingView({zoom: scale, x: x, y: y, rotation: peerImage.rotation,
                                        width: peerDocument.width, height: peerDocument.height},
                                       editor, canvasRotation)
        if (!view) return
        setZoom(view.zoom)
        viewport.contentX = view.x
        viewport.contentY = view.y
    }
    property real canvasRotation: 0
    property string status: qsTr("Prêt à créer")
    property string pendingAction: ""
    property url pendingRecentFile: ""
    property bool allowClose: false
    property bool resumeAfterSave: false
    property bool saveInFlight: false
    property bool importing: false
    property bool nativeDocumentOpening: false
    property bool changingSecondary: false
    property int gradientStopToEdit: -1
    property bool changingShapeFill: false
    property bool changingShapeStroke: false
    property bool changingSolidColor: false
    property bool changingBlackWhiteTint: false
    property bool changingPhotoFilterColor: false
    property bool fillingMaskColor: false
    property bool fillingPixelsColor: false
    property bool spacePressed: false
    readonly property bool keyboardCommandFocused: activeFocusItem !== null &&
        (activeFocusItem.visualFocus === true || activeFocusItem.keyboardCommand === true)
    onSpacePressedChanged: editor.setToolModifiers(window.shiftPressed, window.stampSourcePicking, spacePressed)
    // Hover events can carry an older modifier snapshot than the latest key
    // event. Keep the held-key state authoritative until its actual release.
    readonly property bool stampSourcePicking: Boolean(toolInput.modifiers & Qt.AltModifier)
    readonly property bool shiftPressed: Boolean(toolInput.modifiers & Qt.ShiftModifier)
    property string springPreviousTool: ""
    property string springSelectedTool: ""
    property string gesturePreviousTool: ""
    property string numericToolValue: ""
    property string numericToolTarget: ""
    property double numericToolTime: 0
    // Qt maps ControlModifier to Command on macOS, MetaModifier to physical Control.
    readonly property bool primaryPressed: Boolean(toolInput.modifiers & Qt.ControlModifier)
    readonly property bool temporaryPickerActive: stampSourcePicking && !primaryPressed
        && ["brush", "pencil", "eraser", "magicEraser", "historyBrush", "artHistoryBrush", "fill", "gradient"].indexOf(editor.tool) >= 0
    readonly property bool temporaryMoveActive: primaryPressed && !stampSourcePicking
        && !window.cropToolActive && !window.sliceToolActive && !window.shapeToolActive && !window.penToolActive
        && editor.tool !== "move" && editor.tool !== "hand" && editor.tool !== "rotateView" && editor.tool !== "zoomTool"
    readonly property bool repositioningGesture: drawingArea.pressed
        && (window.cropToolActive || window.sliceToolActive || window.closedShapeToolActive
            || editor.tool === "line" || editor.tool === "gradient" || window.selectionToolActive || window.penToolActive)
    function aiLayerDescription(ai) {
        if (!ai || !ai.provider) return ""
        const lines = [qsTr("Fournisseur : %1").arg(ai.provider)]
        if (ai.model) lines.push(qsTr("Modèle : %1").arg(ai.model))
        if (ai.seed !== undefined) lines.push(qsTr("Graine : %1").arg(ai.seed))
        if (ai.qwenParameters) lines.push(qsTr("LoRA : %1 · %2 étapes · guidance %3").arg(ai.qwenParameters.lora_adapter || "None").arg(ai.qwenParameters.steps).arg(ai.qwenParameters.guidance_scale))
        if (ai.upscaleFactor) lines.push(qsTr("Upscale : ×%1 · %2").arg(ai.upscaleFactor).arg(ai.upscaleModel || ""))
        if (ai.inputSize && ai.inputSize.length === 2) lines.push(qsTr("Image envoyée : %1 × %2 px").arg(ai.inputSize[0]).arg(ai.inputSize[1]))
        if (ai.originalSource) lines.push(qsTr("Source : image IA d’origine du calque"))
        lines.push(qsTr("Variante %1/%2").arg(ai.variant || 1).arg(ai.variantCount || 1))
        if (ai.date) {
            const date = new Date(ai.date)
            lines.push(qsTr("Créé le : %1").arg(isNaN(date.getTime()) ? ai.date : date.toLocaleString(Qt.locale(), Locale.ShortFormat)))
        }
        if (ai.prompt) lines.push(qsTr("Prompt : %1").arg(ai.prompt))
        return lines.join("\n")
    }
    function toolBindings() {
        const result = []
        for (let i = 0; i < toolLayout.length; ++i) {
            const group = toolLayout[i]
            const sequence = group.shortcut.length ? shortcuts.sequence(group.shortcut) : ""
            if (sequence.length && groupTools(group, false, false).length)
                result.push({group:group.id, tool:"", sequence:sequence})
        }
        result.push({group:"hand", tool:"rotateView", sequence:shortcuts.sequence("toolRotate")})
        return result
    }
    function cycleGroupTool(groupId) {
        const group = groupById(groupId)
        const tools = groupTools(group, false, false)
        if (!tools.length) return
        const active = activeToolForGroup(group)
        let index = tools.findIndex(function(t){return active && t.name === active.name})
        activateGroupTool(groupId, tools[(index+1)%tools.length].name)
    }
    function stepBrushSize(direction) {
        const sizes=[1,2,3,4,5,6,7,8,9,10,15,20,25,30,35,40,45,50,60,70,80,90,100,125,150,175,200,250,300,400,500]
        if(direction>0) {
            for(let i=0;i<sizes.length;++i) if(sizes[i]>editor.brushSize) { editor.brushSize=sizes[i];return }
        } else {
            for(let i=sizes.length-1;i>=0;--i) if(sizes[i]<editor.brushSize) { editor.brushSize=sizes[i];return }
        }
    }
    function setNumericToolValue(key, shift) {
        const target = editor.tool === "mixerBrush" ? (stampSourcePicking && shift ? "mix" : shift ? "mixerFlow" : "wet")
                     : editor.tool === "move" ? "layerOpacity"
                     : shift && window.paintToolActive ? "flow" : window.retouchToolActive ? "strength" : "opacity"
        const now = Date.now()
        numericToolValue = target === numericToolTarget && now-numericToolTime < 750 && numericToolValue.length < 2
                         ? numericToolValue + String(key-Qt.Key_0) : String(key-Qt.Key_0)
        numericToolTarget = target; numericToolTime = now
        if (editor.tool === "mixerBrush" && numericToolValue === "00") { editor.mixerWet = 0; editor.mixerMix = 0; return }
        const value = numericToolValue === "0" ? 1 : Number(numericToolValue)/100 * (numericToolValue.length === 1 ? 10 : 1)
        if (target === "wet") editor.mixerWet=value
        else if (target === "mix") editor.mixerMix=value
        else if (target === "mixerFlow") editor.mixerFlow=value
        else if (target === "layerOpacity") editor.setLayerOpacity(editor.activeLayer,value)
        else if (target === "flow") editor.brushFlow=value
        else if (target === "strength") editor.toolStrength=value
        else editor.brushOpacity=value
    }
    ToolInput {
        id: toolInput
        objectName: "toolInput"
        targetWindow: window
        panWithSpace: !window.keyboardCommandFocused
        enabled: window.active && !window.editingText && (!window.modalOpen || editor.transformActive)
        bindings: (shortcuts.revision, window.toolbarRevision, editor.transformActive ? [] : window.toolBindings())
        onEnabledChanged: if (!enabled) window.spacePressed=false
        onSpaceChanged: function(pressed) { window.spacePressed = pressed }
        onModifiersChanged: {
            editor.setToolModifiers(Boolean(modifiers & Qt.ShiftModifier), Boolean(modifiers & Qt.AltModifier), window.spacePressed)
            if (drawingArea.pressed) editor.continueStroke(drawingArea.pointerX/window.zoom,drawingArea.pointerY/window.zoom)
        }
        onShortcutPressed: function(group, tool, cycle) {
            if (drawingArea.pressed) return
            window.springPreviousTool = editor.tool
            if (tool.length) window.activateGroupTool(group,tool)
            else if (cycle || !workspaceSettings.useShiftToCycleTools) window.cycleGroupTool(group)
            else window.selectActiveGroupTool(group)
            window.springSelectedTool = !cycle ? editor.tool : ""
        }
        onShortcutReleased: function(springLoaded) {
            if (springLoaded && workspaceSettings.springLoadedTools
                    && window.springSelectedTool.length && editor.tool === window.springSelectedTool) {
                editor.endStroke()
                editor.tool = window.springPreviousTool
            }
            window.springPreviousTool = ""; window.springSelectedTool = ""
        }
    }
    Binding {
        target: editor
        property: "autoCreatePaintLayer"
        value: workspaceSettings.autoCreatePaintLayer
    }
    Connections {
        target: editor
        function onToolLayerCreated() {
            window.cancelLayerPreviewQueue()
            if (layerPropertiesDialog.opened) {
                layerPropertiesDialog.keepChanges = true
                layerPropertiesDialog.accept()
            }
        }
    }
    readonly property bool stampToolActive: editor.tool === "cloneStamp" || editor.tool === "patternStamp"
    readonly property bool selectionToolActive: editor.tool === "select"
                                                 || editor.tool === "ellipticalSelect"
                                                 || editor.tool === "singleRowSelect"
                                                 || editor.tool === "singleColumnSelect"
                                                 || editor.tool === "lasso"
                                                 || editor.tool === "polygonalLasso"
                                                 || editor.tool === "quickSelection"
                                                 || editor.tool === "magicWand"
    readonly property bool sliceToolActive: editor.tool === "slice" || editor.tool === "sliceSelect"
    readonly property bool cropToolActive: editor.tool === "crop" || editor.tool === "perspectiveCrop"
    readonly property bool penToolActive: ["pen","convertPoint","pathSelection","directSelection"].indexOf(editor.tool)>=0
    readonly property bool geometricSelectionToolActive: ["select","ellipticalSelect","singleRowSelect","singleColumnSelect","lasso","polygonalLasso"].indexOf(editor.tool)>=0
    readonly property bool smartSelectionToolActive: editor.tool === "quickSelection"
                                                     || editor.tool === "magicWand"
    readonly property int canvasCursorShape: window.stampSourcePicking && (editor.tool === "healing" || editor.tool === "cloneStamp" || editor.tool === "colorReplacement" || editor.tool === "mixerBrush")
                                             ? Qt.CrossCursor
                                             : window.temporaryPickerActive ? Qt.CrossCursor
                                             : window.temporaryMoveActive ? Qt.SizeAllCursor
                                             : (window.spacePressed && !window.repositioningGesture) || editor.tool === "hand"
                                             ? Qt.OpenHandCursor
                                             : gradientGuideControl.pointerActive ? gradientGuideControl.pointerCursor
                                             : (editor.tool === "patch" || editor.tool === "contentAwareMove") && (editor.patchDragging || drawingArea.patchInsideSelection)
                                               ? Qt.SizeAllCursor
                                             : window.sliceToolActive
                                               ? (editor.slices, sliceOverlay.cursorAt(drawingArea.pointerX, drawingArea.pointerY))
                                             : window.cropToolActive
                                               ? cropOverlay.cursorAt(drawingArea.pointerX, drawingArea.pointerY)
                                             : editor.tool === "text" ? (canvasTextEditor.moveCursor ? Qt.SizeAllCursor : Qt.IBeamCursor)
                                             : editor.tool === "move"
                                               ? Qt.SizeAllCursor
                                             : window.paintToolActive
                                                   || window.smartSelectionToolActive
                                                 ? (toolInput.precise ? Qt.CrossCursor : Qt.BlankCursor) : Qt.CrossCursor
    readonly property bool closedShapeToolActive: editor.tool === "rectangle" || editor.tool === "ellipse"
                                                  || editor.tool === "triangle" || editor.tool === "polygon"
                                                  || editor.tool === "star"
    readonly property bool shapeToolActive: closedShapeToolActive || editor.tool === "line"
    readonly property bool retouchToolActive: editor.tool === "blur" || editor.tool === "sharpen"
                                              || editor.tool === "dodge" || editor.tool === "burn"
                                              || editor.tool === "sponge" || editor.tool === "smudge"
    readonly property bool paintToolActive: editor.tool === "brush" || editor.tool === "pencil"
                                            || editor.tool === "eraser" || editor.tool === "remove" || (editor.tool === "historyBrush" || editor.tool === "artHistoryBrush") || editor.tool === "spotHealing" || editor.tool === "healing" || editor.tool === "colorReplacement" || editor.tool === "mixerBrush" || retouchToolActive || stampToolActive
    readonly property bool opacityToolActive: editor.tool === "brush" || editor.tool === "pencil" || editor.tool === "fill"
                                              || editor.tool === "eraser" || editor.tool === "magicEraser"
                                              || editor.tool === "text" || (editor.tool === "historyBrush" || editor.tool === "artHistoryBrush") || editor.tool === "spotHealing" || stampToolActive
    property bool layerContextMenuVisible: layerContextMenu.visible
    property bool maskContextMenuVisible: maskContextMenu.visible
    property real parameterSliderWidth: 0
    property int preferencesPage: 0
    property string interfaceLanguage: languages.language
    property string newActionText: newAction.text
    property int recentFileCount: recentFiles.entries.length
    property bool layerPreviewPending: false
    property string curvePickerMode: ""
    property string colorPickerMode: ""
    property int inspectorTab: 0
    property bool inspectorCollapsed: false
    property real dockWidth: 312
    readonly property var dockPanelIds: ["histogram", "navigator", "color", "layers", "channels", "paths", "history", "information"]
    property var dockPanelOrder: ["histogram", "navigator", "layers", "channels", "paths", "color", "history", "information"]
    property var dockPanelColumns: ({histogram: 0, navigator: 0, color: 0, layers: 0, channels: 0, paths: 0, history: 0, information: 0})
    property var dockPanelGroups: ({histogram: "histogram", navigator: "histogram", color: "color", layers: "layers", channels: "layers", paths: "layers", history: "history", information: "information"})
    property var dockGroupActive: ({histogram: "histogram", navigator: "navigator", color: "color", layers: "layers", channels: "layers", paths: "layers", history: "history", information: "information"})
    property var dockPanelVisibility: ({histogram: true, navigator: true, color: true, layers: true, channels: true, paths: true, history: true, information: false})
    property var defaultWorkspaceLayout
    property bool workspaceRestored: false
    property string informationTool: editor.tool
    property bool informationFloating: true
    property point informationPosition: Qt.point(0, 0)
    property color informationColor: "transparent"
    property bool informationPointerValid: false
    property var colorSamples: []
    property var sampleDocumentSession: -1
    property bool pickerDragging: false
    property color pickerPreviousColor: "#000000"
    property color pickerSampleColor: "#000000"
    property point pickerPosition: Qt.point(0,0)
    readonly property bool eyedropperToolActive: editor.tool === "picker" || editor.tool === "colorSampler"
    property point rulerStart: Qt.point(0,0)
    property point rulerEnd: Qt.point(0,0)
    property bool rulerVisible: false
    property string dockDropPanelId: ""
    property string dockDropZone: ""
    property string pendingLayerPreviewKey: ""
    property var pendingLayerPreviewValue
    property bool editingText: editor.textEditing || activeFocusItem !== null && typeof activeFocusItem.cursorPosition === "number"
    property bool aiReturnToGeneration: false
    property bool pathDialogOpen: false
    property bool model3dPropertiesShown: false
    property bool blockingModalOpen: rawImportDialog.visible || xmpDialog.visible || referenceDialog.visible || psdReport.opened || xmpReport.opened || model3dPanel.colorPickerOpen || importModel3DDialog.visible || aiDialog.opened || meshyDialog.opened || flattenDialog.opened || pathDialogOpen || editor.operationBusy || (editor.selectionBusy && !editor.colorSelectionActive) || colorSelectionDialog.visible || selectionModifyDialog.opened || penOptionsControl.modalOpen || frequencyRadiusDialog.opened || editor.frequencyRetouchBusy || brushSettingsDialog.opened || editor.rawLoading || editor.sliceBusy || sliceFolderDialog.visible || editor.cropBusy || newDialog.opened || resizeDialog.opened || adjustmentDialog.opened || renameDialog.opened || preferencesDialog.opened || unsavedDialog.opened || errorDialog.opened || aboutDialog.opened || updateDialog.opened || colorDialog.visible || importLayerDialog.visible || openDialog.visible || saveDialog.visible || exportDialog.visible
    property bool modalOpen: welcomeDialog.opened || blockingModalOpen || editor.transformActive || (layerPropertiesDialog.opened && activeInfo.direct === true && !window.curvePickerMode.length && !window.colorPickerMode.length)
    property string adjustment: "brightness"
    property string adjustmentTitle: qsTr("Luminosité")
    property var blendModeNames: [qsTr("Normal"),qsTr("Fondu"),qsTr("Obscurcir"),qsTr("Produit"),qsTr("Densité couleur +"),qsTr("Densité linéaire +"),qsTr("Couleur plus foncée"),qsTr("Éclaircir"),qsTr("Écran"),qsTr("Densité couleur −"),qsTr("Densité linéaire − (Ajout)"),qsTr("Couleur plus claire"),qsTr("Incrustation"),qsTr("Lumière tamisée"),qsTr("Lumière crue"),qsTr("Lumière vive"),qsTr("Lumière linéaire"),qsTr("Lumière ponctuelle"),qsTr("Mélange maximal"),qsTr("Différence"),qsTr("Exclusion"),qsTr("Soustraction"),qsTr("Division"),qsTr("Teinte"),qsTr("Saturation"),qsTr("Couleur"),qsTr("Luminosité","blend mode")]
    property var adjustmentDefinitions: ({
        brightnessContrast: [{key:"brightness",label:qsTr("Luminosité"),from:-100,to:100,step:1},{key:"contrast",label:qsTr("Contraste"),from:-100,to:100,step:1}],
        levels: [{key:"inputBlack",label:qsTr("Point noir d’entrée"),from:0,to:254,step:1},{key:"inputWhite",label:qsTr("Point blanc d’entrée"),from:1,to:255,step:1},{key:"gamma",label:qsTr("Gamma"),from:0.1,to:3,step:0.05},{key:"outputBlack",label:qsTr("Noir de sortie"),from:0,to:255,step:1},{key:"outputWhite",label:qsTr("Blanc de sortie"),from:0,to:255,step:1}],
        curves: [{key:"shadows",label:qsTr("Ombres"),from:-100,to:100,step:1},{key:"midtones",label:qsTr("Tons moyens"),from:-100,to:100,step:1},{key:"highlights",label:qsTr("Hautes lumières"),from:-100,to:100,step:1}],
        exposure: [{key:"exposure",label:qsTr("Exposition"),from:-5,to:5,step:0.01},{key:"offset",label:qsTr("Décalage"),from:-0.5,to:0.5,step:0.001,decimals:3},{key:"gamma",label:qsTr("Gamma"),from:0.1,to:3,step:0.01}],
        vibrance: [{key:"vibrance",label:qsTr("Vibrance"),from:-100,to:100,step:1},{key:"saturation",label:qsTr("Saturation"),from:-100,to:100,step:1}],
        hueSaturation: [{key:"hue",label:qsTr("Teinte"),from:-180,to:180,step:1},{key:"saturation",label:qsTr("Saturation"),from:-100,to:100,step:1},{key:"lightness",label:qsTr("Luminosité"),from:-100,to:100,step:1}],
        splitToning: [
            {key:"shadowHue",label:qsTr("Teinte des ombres (°)"),from:0,to:360,step:1},
            {key:"shadowSaturation",label:qsTr("Saturation des ombres (%)"),from:0,to:100,step:1},
            {key:"highlightHue",label:qsTr("Teinte des hautes lumières (°)"),from:0,to:360,step:1},
            {key:"highlightSaturation",label:qsTr("Saturation des hautes lumières (%)"),from:0,to:100,step:1},
            {key:"balance",label:qsTr("Balance"),from:-100,to:100,step:1}
        ],
        clarityDehaze: [
            {key:"clarity",label:qsTr("Clarté"),from:-100,to:100,step:1},
            {key:"dehaze",label:qsTr("Correction du voile"),from:-100,to:100,step:1}
        ],
        denoise: [{key:"amount",label:qsTr("Intensité (%)"),from:0,to:100,step:1}],
        grain: [
            {key:"amount",label:qsTr("Quantité (%)"),from:0,to:100,step:1},
            {key:"size",label:qsTr("Taille du grain (px)"),from:1,to:8,step:0.25},
            {key:"roughness",label:qsTr("Rugosité (%)"),from:0,to:100,step:1}
        ],
        texture: [{key:"amount",label:qsTr("Texture"),from:-100,to:100,step:1}],
        colorBalance: [{key:"cyanRed",label:qsTr("Cyan ↔ Rouge"),from:-100,to:100,step:1},{key:"magentaGreen",label:qsTr("Magenta ↔ Vert"),from:-100,to:100,step:1},{key:"yellowBlue",label:qsTr("Jaune ↔ Bleu"),from:-100,to:100,step:1}],
        blackWhite: [{key:"reds",label:qsTr("Rouges"),from:0,to:100,step:1},{key:"greens",label:qsTr("Verts"),from:0,to:100,step:1},{key:"blues",label:qsTr("Bleus"),from:0,to:100,step:1}],
        photoFilter: [{key:"hue",label:qsTr("Teinte du filtre"),from:0,to:360,step:1},{key:"density",label:qsTr("Densité"),from:0,to:100,step:1}],
        channelMixer: [{key:"redRed",label:qsTr("Rouge · R"),from:-200,to:200,step:1},{key:"redGreen",label:qsTr("Rouge · V"),from:-200,to:200,step:1},{key:"redBlue",label:qsTr("Rouge · B"),from:-200,to:200,step:1},{key:"greenRed",label:qsTr("Vert · R"),from:-200,to:200,step:1},{key:"greenGreen",label:qsTr("Vert · V"),from:-200,to:200,step:1},{key:"greenBlue",label:qsTr("Vert · B"),from:-200,to:200,step:1},{key:"blueRed",label:qsTr("Bleu · R"),from:-200,to:200,step:1},{key:"blueGreen",label:qsTr("Bleu · V"),from:-200,to:200,step:1},{key:"blueBlue",label:qsTr("Bleu · B"),from:-200,to:200,step:1}],
        invert: [],
        gradientMap: [],
        gaussianBlur: [{key:"radius",label:qsTr("Rayon"),from:0.1,to:100,step:0.5}],
        motionBlur: [{key:"distance",label:qsTr("Distance"),from:1,to:200,step:1},{key:"angle",label:qsTr("Angle"),from:-180,to:180,step:1}],
        boxBlur: [{key:"radius",label:qsTr("Rayon"),from:1,to:100,step:1}],
        unsharpMask: [{key:"amount",label:qsTr("Gain (%)"),from:0,to:300,step:1},{key:"radius",label:qsTr("Rayon"),from:0.5,to:20,step:0.5},{key:"threshold",label:qsTr("Seuil"),from:0,to:255,step:1}],
        highPass: [{key:"radius",label:qsTr("Rayon"),from:0.5,to:100,step:0.5}],
        mosaic: [{key:"cellSize",label:qsTr("Taille des cellules"),from:2,to:200,step:1}],
        noise: [{key:"amount",label:qsTr("Quantité (%)"),from:0,to:100,step:1}]
    })
    property var toolCatalog: [
        {name:"move", icon:"↖", label:qsTr("Déplacement"), implemented:true},
        {name:"artboard", icon:"▱", label:qsTr("Plan de travail"), implemented:false},
        {name:"select", icon:"⬚", label:qsTr("Sélection rectangulaire"), implemented:true},
        {name:"ellipticalSelect", icon:"◯", label:qsTr("Sélection elliptique"), implemented:true},
        {name:"singleRowSelect", icon:"┄", label:qsTr("Rangée unique"), implemented:true},
        {name:"singleColumnSelect", icon:"┊", label:qsTr("Colonne unique"), implemented:true},
        {name:"selectionBrush", icon:"◌", label:qsTr("Pinceau de sélection"), implemented:false},
        {name:"lasso", icon:"♧", label:qsTr("Lasso"), implemented:true},
        {name:"polygonalLasso", icon:"⌁", label:qsTr("Lasso polygonal"), implemented:true},
        {name:"magneticLasso", icon:"⌁", label:qsTr("Lasso magnétique"), implemented:false},
        {name:"objectSelection", icon:"▧", label:qsTr("Sélection d’objet"), implemented:false},
        {name:"quickSelection", icon:"◌", label:qsTr("Sélection rapide"), implemented:true},
        {name:"magicWand", icon:"✦", label:qsTr("Baguette magique"), implemented:true},
        {name:"crop", icon:"⌗", label:qsTr("Recadrage"), implemented:true},
        {name:"perspectiveCrop", icon:"⌗", label:qsTr("Recadrage en perspective"), implemented:true},
        {name:"slice", icon:"◢", label:qsTr("Tranche"), implemented:true},
        {name:"sliceSelect", icon:"◁", label:qsTr("Sélection de tranche"), implemented:true},
        {name:"frame", icon:"⊠", label:qsTr("Cadre"), implemented:false},
        {name:"picker", icon:"", label:qsTr("Pipette"), implemented:true},
        {name:"colorSampler", icon:"", label:qsTr("Échantillonnage de couleur"), implemented:true},
        {name:"ruler", icon:"", label:qsTr("Règle"), implemented:true},
        {name:"note", icon:"▤", label:qsTr("Annotation"), implemented:false},
        {name:"count", icon:"¹²³", label:qsTr("Comptage"), implemented:false},
        {name:"spotHealing", icon:"✚", label:qsTr("Correcteur localisé"), implemented:true},
        {name:"remove", icon:"✦", label:qsTr("Suppression"), implemented:true},
        {name:"healing", icon:"▰", label:qsTr("Correcteur"), implemented:true},
        {name:"patch", icon:"▧", label:qsTr("Pièce"), implemented:true},
        {name:"contentAwareMove", icon:"↝", label:qsTr("Déplacement basé sur le contenu"), implemented:true},
        {name:"redEye", icon:"◉", label:qsTr("Œil rouge"), implemented:true},
        {name:"brush", icon:"╱", label:qsTr("Pinceau"), implemented:true},
        {name:"pencil", icon:"✎", label:qsTr("Crayon"), implemented:true},
        {name:"colorReplacement", icon:"♢", label:qsTr("Remplacement de couleur"), implemented:true},
        {name:"mixerBrush", icon:"♨", label:qsTr("Pinceau mélangeur"), implemented:true},
        {name:"cloneStamp", icon:"♟", label:qsTr("Tampon de duplication"), implemented:true},
        {name:"patternStamp", icon:"♟", label:qsTr("Tampon de motif"), implemented:true},
        {name:"historyBrush", icon:"◴", label:qsTr("Forme d’historique"), implemented:true},
        {name:"artHistoryBrush", icon:"◔", label:qsTr("Forme d’historique artistique"), implemented:true},
        {name:"eraser", icon:"▱", label:qsTr("Gomme"), implemented:true},
        {name:"backgroundEraser", icon:"◇", label:qsTr("Gomme d’arrière-plan"), implemented:false},
        {name:"magicEraser", icon:"✧", label:qsTr("Gomme magique"), implemented:true},
        {name:"gradient", icon:"▨", label:qsTr("Dégradé"), implemented:true},
        {name:"fill", icon:"◩", label:qsTr("Pot de peinture"), implemented:true},
        {name:"blur", icon:"●", label:qsTr("Flou"), implemented:true},
        {name:"sharpen", icon:"▲", label:qsTr("Netteté"), implemented:true},
        {name:"smudge", icon:"≈", label:qsTr("Doigt"), implemented:true},
        {name:"adjustmentBrush", icon:"◒", label:qsTr("Pinceau de réglage"), implemented:false},
        {name:"dodge", icon:"●", label:qsTr("Densité −"), implemented:true},
        {name:"burn", icon:"◒", label:qsTr("Densité +"), implemented:true},
        {name:"sponge", icon:"◉", label:qsTr("Éponge"), implemented:true},
        {name:"pen", icon:"◇", label:qsTr("Plume"), implemented:true},
        {name:"freeformPen", icon:"♢", label:qsTr("Plume libre"), implemented:false},
        {name:"curvaturePen", icon:"♧", label:qsTr("Plume de courbure"), implemented:false},
        {name:"convertPoint", icon:"⌞", label:qsTr("Conversion de point"), implemented:true},
        {name:"text", icon:"T", label:qsTr("Texte horizontal éditable"), implemented:true},
        {name:"verticalText", icon:"↕T", label:qsTr("Texte vertical"), implemented:false},
        {name:"verticalTypeMask", icon:"↕T", label:qsTr("Masque de texte vertical"), implemented:false},
        {name:"horizontalTypeMask", icon:"T", label:qsTr("Masque de texte horizontal"), implemented:false},
        {name:"pathSelection", icon:"➤", label:qsTr("Sélection de tracé"), implemented:true},
        {name:"directSelection", icon:"➢", label:qsTr("Sélection directe"), implemented:true},
        {name:"rectangle", icon:"□", label:qsTr("Rectangle"), implemented:true},
        {name:"ellipse", icon:"○", label:qsTr("Ellipse"), implemented:true},
        {name:"triangle", icon:"△", label:qsTr("Triangle"), implemented:true},
        {name:"polygon", icon:"⬡", label:qsTr("Polygone"), implemented:true},
        {name:"star", icon:"☆", label:qsTr("Étoile"), implemented:true},
        {name:"line", icon:"╲", label:qsTr("Ligne"), implemented:true},
        {name:"customShape", icon:"✾", label:qsTr("Forme personnalisée"), implemented:false},
        {name:"hand", icon:"✥", label:qsTr("Main"), implemented:true},
        {name:"rotateView", icon:"⟳", label:qsTr("Rotation de l’affichage"), implemented:true},
        {name:"zoomTool", icon:"⌕", label:qsTr("Zoom"), implemented:true}
    ]
    property var toolLayout: []
    property int toolbarRevision: 0
    property string toolMenuGroupId: ""
    property var activeInfo: {
        const direct = editor.directAdjustmentInfo
        const list = editor.layers
        for (let i=0; i<list.length; ++i) if (list[i].layerIndex === editor.activeLayer) {
            const info = direct.direct ? Object.assign({}, list[i], direct) : Object.assign({}, list[i])
            if (info.editingVectorMask) info.editingMask = true
            return info
        }
        return {name:"", opacity:1, blend:0, locked:false, visible:false, kind:"pixel", parameters:({}), hasMask:false, maskEnabled:true, editingMask:false, editingVectorMask:false, direct:false, clippingMask:false, groupId:"", groupCollapsed:false, selected:false}
    }
    readonly property bool frequencyPrepared: isPreparedFrequency(activeInfo)
    readonly property bool relightPaintMode: activeInfo.adjustmentType === "relight" && !activeInfo.editingMask && window.paintToolActive
    readonly property bool frequencyProperties: frequencyPrepared || activeInfo.kind.indexOf("frequency") === 0
    function isPreparedFrequency(info) {
        return info.kind === "pixel" && info.parameters &&
               (info.parameters._frequencyBand === "low" || info.parameters._frequencyBand === "high")
    }
    property int frequencyPropertiesLayerCount: -1
    property var frequencyPropertiesSession: 0
    Action {
        id: portraitRetouchAction
        text: qsTr("Retoucher un portrait")
        enabled: !window.blockingModalOpen && !editor.pixelEditBusy && !editor.transformActive
        onTriggered: {
            if (editor.portraitLayers.length) portraitPanel.open()
            else editor.retouchPortrait()
        }
    }
    function createFrequencySeparation() {
        if(editor.pixelEditBusy)return
        frequencyPropertiesLayerCount=-1
        const count=editor.layers.length
        const session=editor.documentSession
        editor.addFrequencySeparation(8)
        if(editor.operationBusy) {
            frequencyPropertiesLayerCount=count+2
            frequencyPropertiesSession=session
        } else if(editor.layers.length===count+2 && activeInfo.kind.indexOf("frequency")===0) {
            window.openActiveLayerProperties()
        }
    }
    function finishFrequencyPropertiesRequest() {
        if(frequencyPropertiesLayerCount<0 || editor.operationBusy)return
        const count=frequencyPropertiesLayerCount
        const session=frequencyPropertiesSession
        const pairId=activeInfo.parameters ? activeInfo.parameters.pairId : ""
        frequencyPropertiesLayerCount=-1
        Qt.callLater(function() {
            if(editor.documentSession===session && editor.layers.length===count &&
               pairId && activeInfo.kind.indexOf("frequency")===0 &&
               activeInfo.parameters && activeInfo.parameters.pairId===pairId)
                window.openActiveLayerProperties()
        })
    }
    function openActiveLayerProperties() {
        if (activeInfo.parameters && activeInfo.parameters._portraitCorrection && !activeInfo.editingMask) {
            portraitPanel.open()
        } else if (activeInfo.kind === "model3d" && !activeInfo.editingMask) {
            window.panelsTemporarilyHidden = false
            window.model3dPropertiesShown = true
            window.requestActivate()
        } else if(activeInfo.kind==="text" && !activeInfo.editingMask) {
            if(!editor.textEditing)editor.editTextLayer(editor.activeLayer)
            if(editor.textEditing)textTypography.open()
        } else if(activeInfo.kind === "shape" && !activeInfo.editingMask) {
            editor.editPenShape()
            window.setDockPanelVisible("paths",true)
            drawingArea.forceActiveFocus()
        } else layerPropertiesDialog.open()
    }
    function canOpenLayerProperties(info) {
        return (info.kind !== "group" || info.editingMask) && (info.kind !== "pixel" || info.editingMask || isPreparedFrequency(info) || (info.parameters && !!info.parameters._portraitCorrection))
    }
    property string toolName: {
        for (let i=0; i<toolCatalog.length; ++i) if (toolCatalog[i].name === editor.tool) return toolCatalog[i].label
        return qsTr("Pinceau")
    }
    function toolData(name) {
        for (let i = 0; i < toolCatalog.length; ++i)
            if (toolCatalog[i].name === name) return toolCatalog[i]
        return null
    }
    function cloneToolLayout(source) {
        const result = []
        for (let i = 0; i < source.length; ++i) {
            const group = source[i]
            result.push({id: String(group.id), shortcut: String(group.shortcut),
                         key: String(group.key || ""), active: String(group.active),
                         tools: Array.from(group.tools || []),
                         hidden: Array.from(group.hidden || [])})
        }
        return result
    }
    function refreshToolLayout() {
        toolLayout = cloneToolLayout(workspaceSettings.toolLayout || [])
        ++toolbarRevision
    }
    function groupById(groupId) {
        for (let i = 0; i < toolLayout.length; ++i)
            if (toolLayout[i].id === groupId) return toolLayout[i]
        return null
    }
    function groupTools(group, includeHidden, includeNotImplemented) {
        const result = []
        if (!group) return result
        const hidden = group.hidden || []
        for (let i = 0; i < group.tools.length; ++i) {
            const tool = toolData(String(group.tools[i]))
            if (tool && (includeNotImplemented || tool.implemented)
                    && (includeHidden || hidden.indexOf(tool.name) < 0)) result.push(tool)
        }
        return result
    }
    function visibleToolGroups() {
        const result = []
        for (let i = 0; i < toolLayout.length; ++i)
            if (groupTools(toolLayout[i], false, false).length > 0) result.push(toolLayout[i])
        return result
    }
    function toolGroupContains(group, name) {
        return group && Array.from(group.tools || []).indexOf(name) >= 0
    }
    function toolGroupLabel(group) {
        const labels = ({move: qsTr("Déplacement"), selection: qsTr("Sélections géométriques"),
            lasso: qsTr("Lassos"), smartSelection: qsTr("Sélections intelligentes"),
            crop: qsTr("Recadrage et tranches"), frame: qsTr("Cadre"),
            measure: qsTr("Mesure et annotation"), healing: qsTr("Correction"),
            brush: qsTr("Dessin"), stamp: qsTr("Tampons"),
            historyBrush: qsTr("Historique"), eraser: qsTr("Gommes"),
            paint: qsTr("Dégradé et remplissage"), blur: qsTr("Retouche"),
            adjustmentBrush: qsTr("Réglage local"), dodge: qsTr("Densité"),
            pen: qsTr("Plumes"), type: qsTr("Texte"),
            pathSelection: qsTr("Sélection de tracé"), shape: qsTr("Formes"),
            hand: qsTr("Navigation"), zoom: qsTr("Zoom")})
        return labels[group.id] || group.id
    }
    function toolGroupShortcut(group) {
        const configured = group && group.shortcut.length > 0
                         ? shortcuts.displaySequence(group.shortcut) : ""
        return configured.length > 0 ? configured : (group ? group.key : "")
    }
    function activeToolForGroup(group) {
        const visible = groupTools(group, false, false)
        if (visible.length === 0) return null
        if (toolGroupContains(group, editor.tool)) {
            for (let i = 0; i < visible.length; ++i)
                if (visible[i].name === editor.tool) return visible[i]
        }
        for (let i = 0; i < visible.length; ++i)
            if (visible[i].name === group.active) return visible[i]
        return visible[0]
    }
    function saveToolLayout(layout) {
        toolLayout = cloneToolLayout(layout)
        ++toolbarRevision
        workspaceSettings.saveToolLayout(toolLayout)
    }
    function activateGroupTool(groupId, toolName) {
        const layout = cloneToolLayout(toolLayout)
        for (let i = 0; i < layout.length; ++i) {
            if (layout[i].id !== groupId) continue
            layout[i].active = toolName
            saveToolLayout(layout)
            window.spacePressed = false
            editor.tool = toolName
            workspace.forceActiveFocus()
            return
        }
    }
    function selectActiveGroupTool(groupId) {
        const tool = activeToolForGroup(groupById(groupId))
        if (tool) {
            window.spacePressed = false
            editor.tool = tool.name
            workspace.forceActiveFocus()
        }
    }
    function openToolGroupMenu(groupId, anchor) {
        const group = groupById(groupId)
        if (groupTools(group, false, true).length < 2) return
        toolMenuGroupId = groupId
        if (anchor) toolGroupMenu.popup(anchor, 0, anchor.height)
        else toolGroupMenu.popup()
    }
    function moveToolGroup(index, delta) {
        const target = index + delta
        if (index < 0 || target < 0 || target >= toolLayout.length) return
        const layout = cloneToolLayout(toolLayout)
        const value = layout.splice(index, 1)[0]
        layout.splice(target, 0, value)
        saveToolLayout(layout)
    }
    function moveToolInGroup(groupId, index, delta) {
        const layout = cloneToolLayout(toolLayout)
        for (let i = 0; i < layout.length; ++i) {
            if (layout[i].id !== groupId) continue
            const target = index + delta
            if (target < 0 || target >= layout[i].tools.length) return
            const value = layout[i].tools.splice(index, 1)[0]
            layout[i].tools.splice(target, 0, value)
            saveToolLayout(layout)
            return
        }
    }
    function setToolVisible(groupId, toolName, visible) {
        const layout = cloneToolLayout(toolLayout)
        for (let i = 0; i < layout.length; ++i) {
            if (layout[i].id !== groupId) continue
            const hidden = layout[i].hidden
            const at = hidden.indexOf(toolName)
            if (visible && at >= 0) hidden.splice(at, 1)
            else if (!visible && at < 0) hidden.push(toolName)
            let nextTool = ""
            if (!visible && layout[i].active === toolName) {
                for (let j = 0; j < layout[i].tools.length; ++j) {
                    if (hidden.indexOf(layout[i].tools[j]) < 0) {
                        nextTool = layout[i].tools[j]
                        break
                    }
                }
                if (nextTool.length > 0) layout[i].active = nextTool
            }
            saveToolLayout(layout)
            if (!visible && editor.tool === toolName && nextTool.length > 0)
                editor.tool = nextTool
            return
        }
    }
    function resetToolLayout() { workspaceSettings.resetToolLayout() }
    function fitCanvas() {
        if (!window.hasDocument) { zoom = 1; centerCanvas(); return }
        zoom = Math.max(0.02, Math.min(1, (viewport.width-110)/editor.width, (viewport.height-110)/editor.height))
        centerCanvas()
    }
    function setZoom(value) { zoom = Math.max(0.02, Math.min(4, value)) }
    function centerCanvas() {
        viewport.contentX = Math.max(0, (viewport.contentWidth-viewport.width)/2)
        viewport.contentY = Math.max(0, (viewport.contentHeight-viewport.height)/2)
    }
    function clampScroll(value, extent) { return Math.max(0, Math.min(value, Math.max(0, extent))) }
    function panCanvas(dx, dy) {
        viewport.contentX = clampScroll(viewport.contentX+dx, viewport.contentWidth-viewport.width)
        viewport.contentY = clampScroll(viewport.contentY+dy, viewport.contentHeight-viewport.height)
    }
    function dockPanelRow(panelId) {
        const group = dockPanelGroup(panelId)
        const column = dockPanelColumn(panelId)
        const seen = ({})
        let row = 0
        for (let i = 0; i < dockPanelOrder.length; ++i) {
            const candidate = dockPanelOrder[i]
            if (dockPanelColumn(candidate) !== column) continue
            const candidateGroup = dockPanelGroup(candidate)
            if (candidateGroup === group) return row
            if (!seen[candidateGroup]) { seen[candidateGroup] = true; ++row }
        }
        return row
    }
    function dockPanelColumn(panelId) {
        return Number(dockPanelColumns[panelId] || 0)
    }
    function dockPanelGroup(panelId) {
        return String(dockPanelGroups[panelId] || panelId)
    }
    function dockPanelTitle(panelId) {
        if (panelId === "histogram") return qsTr("Histogramme")
        if (panelId === "navigator") return qsTr("Navigateur")
        if (panelId === "color") return qsTr("Couleur")
        if (panelId === "layers") return qsTr("Calques")
        if (panelId === "channels") return qsTr("Couches")
        if (panelId === "paths") return qsTr("Tracés")
        if (panelId === "information") return qsTr("Informations")
        return qsTr("Historique")
    }
    function dockPanelVisible(panelId) {
        return dockPanelVisibility[panelId] !== false
    }
    function dockPanelObject(panelId) {
        if (panelId === "histogram") return histogramDock
        if (panelId === "navigator") return navigatorDock
        if (panelId === "color") return colorDock
        if (panelId === "layers") return layersDock
        if (panelId === "channels") return channelsDock
        if (panelId === "paths") return pathsDock
        if (panelId === "information") return informationDock
        return historyDock
    }
    function dockGroupTabs(panelId) {
        const group = dockPanelGroup(panelId)
        const tabs = []
        for (let i = 0; i < dockPanelOrder.length; ++i) {
            const id = dockPanelOrder[i]
            if (dockPanelGroup(id) === group) tabs.push({panelId:id, title:dockPanelTitle(id)})
        }
        return tabs
    }
    function activeDockPanel(panelId) {
        const group = dockPanelGroup(panelId)
        return String(dockGroupActive[group] || panelId)
    }
    function selectDockPanel(panelId) {
        const group = dockPanelGroup(panelId)
        const active = ({})
        for (const key in dockGroupActive) active[key] = dockGroupActive[key]
        active[group] = panelId
        dockGroupActive = active
    }
    function ungroupDockPanel(panelId) {
        const oldGroup = dockPanelGroup(panelId)
        const remaining = []
        for (let i = 0; i < dockPanelOrder.length; ++i) {
            const id = dockPanelOrder[i]
            if (id !== panelId && dockPanelGroup(id) === oldGroup) remaining.push(id)
        }
        const groups = ({})
        for (const key in dockPanelGroups) groups[key] = dockPanelGroups[key]
        groups[panelId] = panelId
        if (oldGroup === panelId && remaining.length > 0) {
            const remainingGroup = remaining[0]
            for (let i = 0; i < remaining.length; ++i) groups[remaining[i]] = remainingGroup
        }
        dockPanelGroups = groups
        const active = ({})
        for (const key in dockGroupActive) active[key] = dockGroupActive[key]
        active[panelId] = panelId
        if (oldGroup === panelId && remaining.length > 0) {
            const remainingGroup = remaining[0]
            active[remainingGroup] = active[oldGroup] === panelId ? remainingGroup : active[oldGroup]
        } else if (active[oldGroup] === panelId && remaining.length > 0) {
            active[oldGroup] = remaining[0]
        }
        dockGroupActive = active
    }
    function groupDockPanels(sourceId, targetId) {
        if (sourceId === targetId) return
        const targetGroup = dockPanelGroup(targetId)
        const columns = ({})
        for (const key in dockPanelColumns) columns[key] = dockPanelColumns[key]
        columns[sourceId] = dockPanelColumn(targetId)
        dockPanelColumns = columns
        const groups = ({})
        for (const key in dockPanelGroups) groups[key] = dockPanelGroups[key]
        groups[sourceId] = targetGroup
        dockPanelGroups = groups
        const active = ({})
        for (const key in dockGroupActive) active[key] = dockGroupActive[key]
        active[targetGroup] = sourceId
        dockGroupActive = active
    }
    function dockPanelAt(globalX, globalY, sourceId) {
        const panels = [histogramDock, navigatorDock, colorDock, layersDock, channelsDock, pathsDock, historyDock, informationDock]
        for (let i = 0; i < panels.length; ++i) {
            const panel = panels[i]
            if (panel.panelId === sourceId || panel.floating || !panel.visible) continue
            const point = panel.mapFromGlobal(globalX, globalY)
            if (point.x >= 0 && point.x <= panel.width && point.y >= 0 && point.y <= panel.height) {
                let zone = "after"
                if (point.y <= 16) zone = "before"
                else if (point.y <= panel.headerHeight) zone = "tab"
                else if (point.y >= panel.height - 16) zone = "after"
                else if (point.y < panel.height / 2) zone = "before"
                return {panelId:panel.panelId, zone:zone}
            }
        }
        let nearest = null
        let nearestDistance = Number.MAX_VALUE
        for (let i = 0; i < panels.length; ++i) {
            const panel = panels[i]
            if (panel.panelId === sourceId || panel.floating || !panel.visible) continue
            const topLeft = panel.mapToGlobal(0, 0)
            if (globalX < topLeft.x || globalX > topLeft.x + panel.width) continue
            const topDistance = Math.abs(globalY - topLeft.y)
            const bottomDistance = Math.abs(globalY - topLeft.y - panel.height)
            if (topDistance < nearestDistance) {
                nearestDistance = topDistance
                nearest = {panelId:panel.panelId, zone:"before"}
            }
            if (bottomDistance < nearestDistance) {
                nearestDistance = bottomDistance
                nearest = {panelId:panel.panelId, zone:"after"}
            }
        }
        if (nearest !== null && nearestDistance <= 80) return nearest
        return null
    }
    function updateDockDropIndicator(sourceId, globalX, globalY) {
        const target = dockPanelAt(globalX, globalY, sourceId)
        dockDropPanelId = target === null ? "" : target.panelId
        dockDropZone = target === null ? "" : target.zone
    }
    function clearDockDropIndicator() {
        dockDropPanelId = ""
        dockDropZone = ""
    }
    function setDockPanelVisible(panelId, shown) {
        const visibility = ({})
        for (const key in dockPanelVisibility) visibility[key] = dockPanelVisibility[key]
        visibility[panelId] = shown
        dockPanelVisibility = visibility
        if (shown) {
            selectDockPanel(panelId)
            if (panelId === "information" && informationFloating && !informationDock.floating) {
                if (informationDock.floatingX === 0 && informationDock.floatingY === 0) {
                    informationDock.floatingX = window.x + Math.max(20, window.width - dockWidth - 330)
                    informationDock.floatingY = window.y + 110
                }
                informationDock.setPanelFloating(true)
                window.requestActivate()
                Qt.callLater(drawingArea.refreshSystemCursor)
            }
        } else {
            const group = dockPanelGroup(panelId)
            if (activeDockPanel(panelId) === panelId) {
                for (let i = 0; i < dockPanelOrder.length; ++i) {
                    const candidate = dockPanelOrder[i]
                    if (candidate !== panelId && dockPanelGroup(candidate) === group &&
                        dockPanelVisible(candidate)) {
                        selectDockPanel(candidate)
                        break
                    }
                }
            }
        }
    }
    function toggleDockPanel(panelId) {
        setDockPanelVisible(panelId, !dockPanelVisible(panelId))
    }
    function workspacePanelState(panelId) {
        const panel = dockPanelObject(panelId)
        return {
            collapsed: panel.collapsed,
            dockedHeight: panel.dockedHeight,
            floating: panelId === "information" ? informationFloating : panel.floating,
            floatingX: panel.floatingX,
            floatingY: panel.floatingY,
            floatingWidth: panel.floatingWidth,
            floatingHeight: panel.floatingHeight
        }
    }
    function currentWorkspaceLayout() {
        const panels = ({})
        for (let i = 0; i < dockPanelIds.length; ++i) {
            const id = dockPanelIds[i]
            panels[id] = workspacePanelState(id)
        }
        return {
            version: 1,
            dockWidth: dockWidth,
            order: dockPanelOrder,
            columns: dockPanelColumns,
            groups: dockPanelGroups,
            active: dockGroupActive,
            visibility: dockPanelVisibility,
            panels: panels
        }
    }
    function saveWorkspaceLayout() {
        if (workspaceRestored) workspaceSettings.saveLayout(currentWorkspaceLayout())
    }
    function workspacePreset() {
        if (!workspaceSettings.portraitWorkspace) return defaultWorkspaceLayout
        const portrait = JSON.parse(JSON.stringify(defaultWorkspaceLayout))
        portrait.order = ["navigator", "histogram", "layers", "history", "color", "channels", "paths", "information"]
        portrait.groups = {navigator: "navigator", histogram: "navigator", layers: "layers", history: "layers",
                           color: "color", channels: "channels", paths: "paths", information: "information"}
        portrait.active = {navigator: "navigator", layers: "layers"}
        portrait.visibility = {navigator: true, histogram: true, layers: true, history: true,
                               color: false, channels: false, paths: false, information: false}
        portrait.panels.layers.dockedHeight = 420
        return portrait
    }
    function switchWorkspace(portrait) {
        if (workspaceSettings.portraitWorkspace === portrait) return
        workspaceSaveTimer.stop()
        saveWorkspaceLayout()
        workspaceSettings.portraitWorkspace = portrait
        restoreWorkspaceLayout()
        dockScroll.contentY = 0
    }
    function resetWorkspacePanels() {
        applyWorkspaceLayout(workspacePreset())
        dockScroll.contentY = 0
        scheduleWorkspaceSave()
    }
    function scheduleWorkspaceSave() {
        if (workspaceRestored) workspaceSaveTimer.restart()
    }
    function restoreWorkspaceLayout() {
        const saved = workspaceSettings.layout
        applyWorkspaceLayout(saved && saved.version === 1 ? saved : workspacePreset())
    }
    function applyWorkspaceLayout(saved) {
        for (const id of dockPanelIds) {
            const panel = dockPanelObject(id)
            if (panel.floating) panel.setPanelFloating(false)
        }
        if (saved && Number(saved.version) === 1) {
            const savedOrder = saved.order || []
            const order = []
            for (let i = 0; i < savedOrder.length; ++i) {
                const id = String(savedOrder[i])
                if (dockPanelIds.indexOf(id) >= 0 && order.indexOf(id) < 0) order.push(id)
            }
            for (let i = 0; i < dockPanelIds.length; ++i)
                if (order.indexOf(dockPanelIds[i]) < 0) order.push(dockPanelIds[i])
            dockPanelOrder = order
            const columns = ({})
            const groups = ({})
            const active = ({})
            const visibility = ({})
            for (let i = 0; i < dockPanelIds.length; ++i) {
                const id = dockPanelIds[i]
                columns[id] = saved.columns && saved.columns[id] === 1 ? 1 : 0
                const savedGroup = saved.groups ? String(saved.groups[id] || id) : id
                groups[id] = dockPanelIds.indexOf(savedGroup) >= 0 ? savedGroup : id
                const savedActive = saved.active ? String(saved.active[savedGroup] || id) : id
                active[groups[id]] = dockPanelIds.indexOf(savedActive) >= 0 ? savedActive : id
                visibility[id] = id === "information" ? Boolean(saved.visibility && saved.visibility[id])
                                                       : !saved.visibility || saved.visibility[id] !== false
            }
            if (!saved.groups || saved.groups.paths === undefined) {
                groups.paths = groups.layers
                columns.paths = columns.layers
                active[groups.layers] = String(saved.active && saved.active[groups.layers] || "layers")
            }
            dockPanelColumns = columns
            dockPanelGroups = groups
            dockGroupActive = active
            dockPanelVisibility = visibility
            dockWidth = Math.max(230, Math.min(760, Number(saved.dockWidth || 300)))
            const panelStates = saved.panels || ({})
            for (let i = 0; i < dockPanelIds.length; ++i) {
                const id = dockPanelIds[i]
                const state = panelStates[id]
                if (!state) continue
                const panel = dockPanelObject(id)
                if (id === "information") informationFloating = Boolean(state.floating)
                panel.collapsed = Boolean(state.collapsed)
                panel.dockedHeight = Math.max(panel.minimumContentHeight + panel.headerHeight,
                                              Number(state.dockedHeight || panel.dockedHeight))
                panel.floatingX = Number(state.floatingX ?? panel.floatingX)
                panel.floatingY = Number(state.floatingY ?? panel.floatingY)
                panel.floatingWidth = Math.max(230, Number(state.floatingWidth || panel.floatingWidth))
                panel.floatingHeight = Math.max(110, Number(state.floatingHeight || panel.floatingHeight))
            }
            for (const id of dockPanelIds) {
                if (panelStates[id] && panelStates[id].floating && dockPanelVisible(id))
                    dockPanelObject(id).setPanelFloating(true)
            }
        }
        workspaceRestored = true
    }
    function moveDockPanelTo(sourceId, targetId, after, column) {
        if (dockGroupTabs(sourceId).length > 1) ungroupDockPanel(sourceId)
        const next = dockPanelOrder.slice()
        const from = next.indexOf(sourceId)
        if (from >= 0) next.splice(from, 1)
        let target = targetId.length > 0 ? next.indexOf(targetId) : next.length
        if (target < 0) target = next.length
        if (after && targetId.length > 0) ++target
        next.splice(target, 0, sourceId)
        dockPanelOrder = next
        const columns = ({})
        for (const key in dockPanelColumns) columns[key] = dockPanelColumns[key]
        columns[sourceId] = column
        dockPanelColumns = columns
        if (column === 1) dockWidth = Math.max(dockWidth, 560)
    }
    function handleDockDrop(panelId, globalX, globalY, horizontalDelta, verticalDelta) {
        const target = dockPanelAt(globalX, globalY, panelId)
        if (target !== null && target.zone === "tab") { groupDockPanels(panelId, target.panelId); return }
        if (target !== null) {
            moveDockPanelTo(panelId, target.panelId, target.zone === "after",
                            dockPanelColumn(target.panelId))
            return
        }
        const dockPoint = dockArea.mapFromGlobal(globalX, globalY)
        const column = dockWidth >= 500 && dockPoint.x > dockArea.width / 2 ? 1 : 0
        const ids = dockPanelOrder.filter(function(id) { return id !== panelId && dockPanelColumn(id) === column })
        moveDockPanelTo(panelId, ids.length > 0 ? ids[ids.length - 1] : "", true, column)
    }
    function zoomAt(value, pointerX, pointerY) {
        const oldZoom=zoom
        const documentX=(viewport.contentX+pointerX-artboard.x)/oldZoom
        const documentY=(viewport.contentY+pointerY-artboard.y)/oldZoom
        setZoom(value)
        viewport.contentX=clampScroll(artboard.x+documentX*zoom-pointerX,viewport.contentWidth-viewport.width)
        viewport.contentY=clampScroll(artboard.y+documentY*zoom-pointerY,viewport.contentHeight-viewport.height)
    }
    function showInformationPanel() {
        if (!dockPanelVisible("information")) setDockPanelVisible("information", true)
        informationDock.collapsed = false
        selectDockPanel("information")
    }
    function updateInformationPointer(x, y) {
        informationPosition = Qt.point(Math.floor(x), Math.floor(y))
        informationPointerValid = x >= 0 && y >= 0 && x < editor.width && y < editor.height
        if (dockPanelVisible("information") && !informationPointerTimer.running)
            informationPointerTimer.start()
    }
    function refreshInformationColor() {
        if (dockPanelVisible("information") && informationPointerValid)
            informationColor = editor.sampleToolColor(informationPosition.x, informationPosition.y)
    }
    function colorText(color) {
        return "R " + Math.round(color.r*255) + "  V " + Math.round(color.g*255)
                + "  B " + Math.round(color.b*255)
    }
    function nearestColorSample(x,y) {
        let nearest=-1, best=144/(zoom*zoom)
        for(let i=0;i<colorSamples.length;++i) {
            const dx=colorSamples[i].x-x,dy=colorSamples[i].y-y,d=dx*dx+dy*dy
            if(d<best){best=d;nearest=i}
        }
        return nearest
    }
    function updateColorSample(index,x,y) {
        if(x<0 || y<0 || x>=editor.width || y>=editor.height) return
        const sampled=editor.sampleToolColor(Math.floor(x),Math.floor(y))
        const next=Array.from(colorSamples)
        next[index]={x:x,y:y,color:sampled,label:colorText(sampled)}
        colorSamples=next
        showInformationPanel()
    }
    function addColorSample(x,y) {
        if(colorSamples.length>=4 || x<0 || y<0 || x>=editor.width || y>=editor.height) return -1
        const index=colorSamples.length
        updateColorSample(index,x,y)
        return index
    }
    function refreshColorSamples() {
        colorSamples=colorSamples.map(function(sample) {
            const color=editor.sampleToolColor(Math.floor(sample.x),Math.floor(sample.y))
            return {x:sample.x,y:sample.y,color:color,label:colorText(color)}
        })
    }
    function removeColorSample(index) {
        if(index<0 || index>=colorSamples.length) return
        const next=Array.from(colorSamples);next.splice(index,1);colorSamples=next
    }
    function removeNearestColorSample(x,y) { removeColorSample(nearestColorSample(x,y)) }
    function activateLayerContent(layerIndex) {
        const document = editor
        if (layerPropertiesDialog.opened && activeInfo.adjustmentType === "relight" && document.activeLayer !== layerIndex) {
            layerPropertiesDialog.keepChanges = true
            layerPropertiesDialog.accept()
        }
        document.activeLayer = layerIndex
        document.setLayerVisible(document.activeLayer, true, true)
        if (document.editingVectorMask)
            document.setActivePenPath(-1)
        document.showCompositeView()
        document.activateLayerTool()
    }
    function activateMaskThumbnail(layerIndex, modifiers) {
        editor.activeLayer = layerIndex
        editor.setEditingMask(true)
        if (window.activeInfo.kind === "group")
            editor.tool = "brush"
        if (modifiers & Qt.AltModifier)
            editor.toggleMaskOnlyView(layerIndex)
        else {
            editor.showCompositeView()
            window.openActiveLayerProperties()
        }
    }
    function currentDocumentView() {
        return {zoom: zoom, x: viewport.contentX, y: viewport.contentY, rotation: canvasRotation,
                width: editor.width, height: editor.height}
    }
    function activateDocument(id) {
        if (window.blockingModalOpen || saveInFlight) return
        documents.activate(id)
        workspace.forceActiveFocus()
    }
    function closeDocument(id) {
        if (window.blockingModalOpen || saveInFlight) return
        documents.activate(id)
        guard("closeDocument")
    }
    function continueQuit() {
        quittingDocuments = true
        const remaining = documents.documents.find(function(d) {
            return (d.modified || d.aiBusy || d.pendingResult) && quitApprovedIds.indexOf(d.id) < 0
        })
        if (remaining) {
            documents.activate(remaining.id)
            pendingAction = "close"
            unsavedDialog.open()
        } else {
            allowClose = true
            Qt.callLater(function() { window.close() })
        }
    }
    function offerNewDocument() {
        Qt.callLater(function() {
            if (documents.needsNewDocument() && !welcomeDialog.opened &&
                    !window.blockingModalOpen && !window.quittingDocuments)
                newDialog.open()
        })
    }
    function perform(action) {
        if (action === "new") newDialog.open()
        else if (action === "open") { importing = false; openDialog.open() }
        else if (action === "demo") { documents.newDocument(1280,800,false,8); editor.createDemo(); fitCanvas() }
        else if (action === "recent") openRecentFile(pendingRecentFile)
        else if (action === "closeDocument") documents.closeDocument(documents.activeId, true)
        else if (action === "close") {
            if (aiImages.busy || aiImages.pendingResult) aiImages.cancel()
            if (meshy.busy) meshy.cancel()
            quitApprovedIds = quitApprovedIds.concat([documents.activeId])
            Qt.callLater(window.continueQuit)
        }
    }
    function guard(action) {
        if (editor.textEditing) canvasTextEditor.sync()
        editor.endStroke()
        editor.finishTextEdit()
        pendingAction = action
        if (action === "close") {
            if (saveInFlight) { quittingDocuments=true; resumeAfterSave=true; return }
            continueQuit()
        } else if (action === "closeDocument" &&
                   (editor.modified || window.activeAiWork)) unsavedDialog.open()
        else perform(action)
    }
    function guardRecent(url) {
        pendingRecentFile=url
        guard("recent")
    }
    Timer {
        interval: 100; repeat: true
        running: window.pendingNativeFiles.length > 0 && !window.blockingModalOpen && !window.saveInFlight
        onTriggered: {
            const files=window.pendingNativeFiles
            window.pendingNativeFiles=files.slice(1)
            window.openNativeDocument(files[0])
        }
    }
    function openNativeDocument(url) {
        if (window.blockingModalOpen || window.saveInFlight) {
            pendingNativeFiles = pendingNativeFiles.concat([url])
            return
        }
        nativeDocumentOpening = true
        welcomeDialog.close()
        openRecentFile(url)
    }
    function openRecentFile(url) { requestPhotoImport([url], "open") }
    function openDroppedDocuments(files) {
        nativeDocumentOpening = true
        welcomeDialog.close()
        requestPhotoImport(files, "open")
    }
    function requestPhotoImport(files, mode, insertion = -1) {
        // Copy the native picker/drop list before its event or dialog is released.
        const urls = Array.from(files)
        const target = editor
        const load = function(denoise) {
            if (mode === "layers") target.requestImportLayers(urls, insertion, denoise)
            else if (mode === "layer") target.requestImportLayer(urls[0], denoise)
            else for (const url of urls) documents.openFile(url, denoise)
        }
        const raw = urls.filter(url => target.isRawFile(url)
                                && (mode !== "open" || !documents.openedDocumentId(url)))
        if (!raw.length) { load(false); return }
        rawImportDialog.fileLabel = raw.length === 1
                ? raw[0].toString().split("/").pop() : qsTr("%1 fichiers RAW").arg(raw.length)
        rawDenoiseCheck.checked = workspaceSettings.rawDenoise
        rawImportDialog.loadFiles = load
        rawImportDialog.open()
    }
    function compactRecentPath(path) {
        const limit=36
        if(path.length<=limit) return path
        return path.substring(0,16)+"…"+path.substring(path.length-19)
    }
    function startProjectSave(url) {
        saveInFlight = true
        editor.requestSaveProject(url)
    }
    function save(asNew) {
        if (!asNew && editor.projectUrl.toString().length) startProjectSave(editor.projectUrl)
        else saveDialog.open()
    }
    function adjust(kind, label, initial) {
        adjustment = kind; adjustmentTitle = label; adjustmentSlider.value = initial
        adjustmentDialog.open()
    }
    function openDirectAdjustment(type) {
        if (editor.beginDirectAdjustment(type)) layerPropertiesDialog.open()
    }
    function addAdjustmentLayer(type) {
        editor.addAdjustmentLayer(type)
        if (type !== "denoise") window.openActiveLayerProperties()
    }
    function queueLayerPreview(key, value) {
        if(!layerPreview.checked)return
        pendingLayerPreviewKey = key
        pendingLayerPreviewValue = value
        layerPreviewPending = true
        if(!layerPreviewTimer.running)layerPreviewTimer.start()
    }
    function flushLayerPreview() {
        if(!layerPreviewPending)return
        const key = pendingLayerPreviewKey
        const value = pendingLayerPreviewValue
        layerPreviewPending = false
        if(layerPreview.checked)editor.previewLayerParameter(key,value)
    }
    function cancelLayerPreviewQueue() {
        layerPreviewTimer.stop()
        layerPreviewPending = false
    }
    function previewLayerValue(key, value, finalValue) {
        if(finalValue) {
            cancelLayerPreviewQueue()
            editor.previewLayerParameter(key,value)
            editor.finishLayerPreview(qsTr("Modifier %1").arg(activeInfo.name))
        } else if(layerPreview.checked) queueLayerPreview(key,value)
    }
    property var directPresetBefore: null
    function previewPresetParameters(values) {
        if (!layerPreview.checked) return
        if (activeInfo.direct && directPresetBefore === null)
            directPresetBefore = Object.assign({}, activeInfo.parameters)
        cancelLayerPreviewQueue()
        editor.beginLayerPreview()
        for (const key in values)
            editor.previewLayerParameter(key, values[key])
    }
    function cancelPresetPreview() {
        cancelLayerPreviewQueue()
        if (activeInfo.direct) {
            if (directPresetBefore !== null) {
                const parameters = directPresetBefore
                directPresetBefore = null
                for (const key in parameters) editor.previewLayerParameter(key, parameters[key])
            }
            return
        }
        editor.cancelLayerPreview()
    }
    function requestFlatten() {
        if (editor.layerMergeActions.hidden) flattenDialog.open()
        else editor.mergeLayers("flatten")
    }
    function openLayerContextMenu() {
        maskContextMenu.close()
        layerContextMenu.popup()
    }
    function closeLayerContextMenu() { layerContextMenu.close() }
    function openMaskContextMenu(layerIndex) {
        layerContextMenu.close()
        if(editor.activeLayer !== layerIndex || editor.selectedLayerCount !== 1)
            editor.activeLayer = layerIndex
        editor.setEditingMask(true)
        maskContextMenu.popup()
    }
    function closeMaskContextMenu() { maskContextMenu.close() }
    function setInterfaceLanguage(code) { languages.language=code }
    property bool panelsTemporarilyHidden: false
    property bool toolsTemporarilyHidden: false
    readonly property var additionalShortcutIds: ["levelsDialog", "curvesDialog", "hueDialog", "colorBalanceDialog", "blackWhiteDialog", "keyboardSettings", "newLayerNoDialog", "preferencesAdobe", "invertSelectionF7", "groupLayers", "ungroupLayers", "clippingMask", "layerUp", "layerDown", "selectLayerUp", "selectLayerDown", "selectTopLayer", "selectBottomLayer", "resizeImage", "invertImage", "zoomIn", "zoomOut", "scrollUp", "scrollDown", "scrollUpFine", "scrollDownFine", "scrollLeftFine", "scrollRightFine", "scrollLeft", "scrollRight", "scrollTopLeft", "scrollBottomRight", "hidePanels", "hideAllPanels", "toggleColorPanel", "toggleLayersPanel", "toggleInfoPanel", "brushSettings", "channel0", "channel1", "channel2", "channel3", "fillDialogF5", "blendNext", "blendPrevious", "blend0", "blend1", "blend2", "blend3", "blend4", "blend5", "blend7", "blend8", "blend9", "blend10", "blend12", "blend13", "blend14", "blend15", "blend16", "blend17", "blend18", "blend19", "blend20", "blend23", "blend24", "blend25", "blend26"]
    function openFillColor() {
        fillingMaskColor = editor.editingMask
        fillingPixelsColor = !editor.editingMask
        changingSecondary = false
        changingSolidColor = false
        changingBlackWhiteTint = false
        changingPhotoFilterColor = false
        changingShapeFill = false
        changingShapeStroke = false
        colorDialog.selectedColor = editor.color
        colorDialog.open()
    }
    function applyBlendShortcut(mode) {
        // Adobe reuses these keys for tonal ranges and Sponge saturation.
        if (editor.tool === "sponge" && (mode === 8 || mode === 9)) {
            editor.spongeSaturate = mode === 8
            return
        }
        if ((editor.tool === "dodge" || editor.tool === "burn") && [8,3,14].indexOf(mode) >= 0) {
            editor.retouchRange = mode === 8 ? 0 : mode === 3 ? 1 : 2
            return
        }
        const brushBlendTools = ["brush", "pencil", "eraser", "cloneStamp", "patternStamp", "historyBrush", "artHistoryBrush"]
        if (editor.tool === "fill") editor.fillBlend = mode
        else if (brushBlendTools.indexOf(editor.tool) >= 0) editor.brushBlend = mode
        else if (editor.tool === "move" || editor.tool === "hand" || editor.tool === "zoomTool" || window.selectionToolActive)
            editor.setLayerBlend(editor.activeLayer, mode)
    }
    function activateShortcut(id) {
        if (id === "keyboardSettings") { preferencesPage = 0; openPreferences() }
        else if (id === "preferencesAdobe") openPreferences()
        else if (id === "levelsDialog") openDirectAdjustment("levels")
        else if (id === "curvesDialog") openDirectAdjustment("curves")
        else if (id === "hueDialog") openDirectAdjustment("hueSaturation")
        else if (id === "colorBalanceDialog") openDirectAdjustment("colorBalance")
        else if (id === "blackWhiteDialog") openDirectAdjustment("blackWhite")
        else if (id === "copyMerged") editor.copyMerged()
        else if (id === "newLayerNoDialog") editor.addLayer()
        else if (id === "invertSelection" || id === "invertSelectionF7") editor.invertSelection()
        else if (id === "reselect") editor.reselect()
        else if (id === "groupLayers") editor.groupSelectedLayers()
        else if (id === "ungroupLayers") editor.ungroupActiveLayers()
        else if (id === "clippingMask") editor.setClippingMask(!activeInfo.clippingMask)
        else if (id === "layerUp" || id === "layerDown") editor.moveLayer(id === "layerUp" ? 1 : -1)
        else if (id === "selectLayerUp" || id === "selectLayerDown") {
            const rows = editor.layers
            const current = rows.findIndex(function(row) { return row.layerIndex === editor.activeLayer })
            const next = Math.max(0, Math.min(rows.length-1, current + (id === "selectLayerUp" ? -1 : 1)))
            if (rows.length) activateLayerContent(rows[next].layerIndex)
        }
        else if (id === "selectTopLayer") { if (editor.layers.length) activateLayerContent(editor.layers[0].layerIndex) }
        else if (id === "selectBottomLayer") { if (editor.layers.length) activateLayerContent(editor.layers[editor.layers.length-1].layerIndex) }
        else if (id === "selectAllLayers") editor.selectAllLayers()
        else if (id === "resizeImage") { resizeWidth.value = editor.width; resizeHeight.value = editor.height; resizeDialog.open() }
        else if (id === "invertImage") editor.invertSelectedPixels()
        else if (id === "zoomIn" || id === "zoomOut") setZoom(zoom * (id === "zoomIn" ? 1.25 : .8))
        else if (id === "scrollUp") viewport.contentY = Math.max(0, viewport.contentY - viewport.height)
        else if (id === "scrollDown") viewport.contentY = Math.min(Math.max(0, viewport.contentHeight-viewport.height), viewport.contentY + viewport.height)
        else if (id === "scrollLeft") viewport.contentX = Math.max(0, viewport.contentX - viewport.width)
        else if (id === "scrollRight") viewport.contentX = Math.min(Math.max(0, viewport.contentWidth-viewport.width), viewport.contentX + viewport.width)
        else if (id === "scrollUpFine") viewport.contentY = Math.max(0, viewport.contentY - 10)
        else if (id === "scrollDownFine") viewport.contentY = Math.min(Math.max(0, viewport.contentHeight-viewport.height), viewport.contentY + 10)
        else if (id === "scrollLeftFine") viewport.contentX = Math.max(0, viewport.contentX - 10)
        else if (id === "scrollRightFine") viewport.contentX = Math.min(Math.max(0, viewport.contentWidth-viewport.width), viewport.contentX + 10)
        else if (id === "scrollTopLeft") { viewport.contentX = 0; viewport.contentY = 0 }
        else if (id === "scrollBottomRight") { viewport.contentX = Math.max(0, viewport.contentWidth-viewport.width); viewport.contentY = Math.max(0, viewport.contentHeight-viewport.height) }
        else if (id === "hidePanels") panelsTemporarilyHidden = !panelsTemporarilyHidden
        else if (id === "hideAllPanels") {
            const hidden = !toolsTemporarilyHidden
            toolsTemporarilyHidden = hidden; panelsTemporarilyHidden = hidden
        }
        else if (id === "toggleColorPanel") toggleDockPanel("color")
        else if (id === "toggleLayersPanel") toggleDockPanel("layers")
        else if (id === "toggleInfoPanel") toggleDockPanel("information")
        else if (id === "brushSettings") brushSettingsDialog.open()
        else if (id.indexOf("channel") === 0) editor.displayChannel = Number(id.substring(7))
        else if (id === "fillDialogF5") openFillColor()
        else if (id === "blendNext" || id === "blendPrevious") {
            const brushBlendTools = ["brush", "pencil", "eraser", "cloneStamp", "patternStamp", "historyBrush", "artHistoryBrush"]
            const current = editor.tool === "fill" ? editor.fillBlend
                : brushBlendTools.indexOf(editor.tool) >= 0 ? editor.brushBlend : activeInfo.blend
            applyBlendShortcut((Number(current) + (id === "blendNext" ? 1 : 26)) % 27)
        }
        else if (id.indexOf("blend") === 0) applyBlendShortcut(Number(id.substring(5)))
    }
    property var layerMenuEntries: []
    function openPreferences() { preferencesDialog.open() }
    onClosing: function(event) {
        editor.endStroke()
        saveWorkspaceLayout()
        if (!allowClose) {
            event.accepted = false
            guard("close")
        } else Qt.callLater(Qt.quit)
    }
    Connections {
        target: documents
        function onPsdImportReport(file, imported, details) {
            psdReport.pending.push({file: file, imported: imported, details: details})
            if (!psdReport.visible)
                psdReport.showNext()
        }
        property string departingId: ""
        property var departingView: null
        property var departingPeerView: null
        function onDocumentsChanged() {
            if (window.sideBySide && !documents.documents.some(d => d.id === window.peerId))
                window.toggleSideBySide()
        }
        function onActiveAboutToChange() {
            portraitPanel.close()
            departingId = documents.activeId
            editor.cancelTransform()
            if (editor.textEditing) canvasTextEditor.sync()
            departingView = window.currentDocumentView()
            departingPeerView = window.sideBySide ? peerImage.view : null
            documents.saveView(departingView)
        }
        function onActiveChanged() {
            window.offerNewDocument()
            window.spacePressed=false
            window.rulerVisible=false
            window.colorSamples=[]
            window.informationPointerValid=false
            window.frequencyPropertiesLayerCount=-1
            window.sampleDocumentSession=editor.documentSession
            const id = documents.activeId
            let view = documents.activeView
            if (window.sideBySide && id === window.peerId) {
                if (documents.documents.some(d => d.id === departingId)) {
                    view = departingPeerView || {}
                    window.peerView = departingView
                    window.peerId = departingId
                    window.editorOnRight = !window.editorOnRight
                } else {
                    window.toggleSideBySide()
                }
            } else if (window.sideBySide && window.viewsLinked && departingView) {
                view = window.correspondingView(departingView, editor, view.rotation || 0) || view
            }
            Qt.callLater(function() {
                if(documents.activeId!==id)return
                drawingArea.refreshSystemCursor()
                if(view.zoom) {
                    window.zoom=view.zoom; window.canvasRotation=view.rotation || 0
                    Qt.callLater(function() {
                        if(documents.activeId!==id)return
                        viewport.contentX=window.clampScroll(view.x,viewport.contentWidth-viewport.width)
                        viewport.contentY=window.clampScroll(view.y,viewport.contentHeight-viewport.height)
                    })
                } else { window.canvasRotation=0; window.fitCanvas() }
            })
        }
        function onErrorOccurred(message) { errorLabel.text=message; errorDialog.open() }
    }
    onDockWidthChanged: scheduleWorkspaceSave()
    onDockPanelOrderChanged: scheduleWorkspaceSave()
    onDockPanelColumnsChanged: scheduleWorkspaceSave()
    onDockPanelGroupsChanged: scheduleWorkspaceSave()
    onDockGroupActiveChanged: scheduleWorkspaceSave()
    onDockPanelVisibilityChanged: scheduleWorkspaceSave()
    Component.onCompleted: {
        editor.fillTolerance = 32
        editor.fillAntialias = true
        editor.gradientNewLayer = true
        editor.gradientMethod = 2
        editor.gradientDither = true
        sampleDocumentSession=editor.documentSession
        refreshToolLayout()
        layerMenuEntries = MenuVisibility.capture(createLayerMenu)
        MenuVisibility.apply(createLayerMenu, layerMenuEntries, workspaceSettings.hiddenLayerAdjustments)
        defaultWorkspaceLayout = currentWorkspaceLayout()
        restoreWorkspaceLayout()
        Qt.callLater(fitCanvas)
        if (showWelcomeAtStartup) Qt.callLater(function() { if (!nativeDocumentOpening) { recentFiles.refresh(); welcomeDialog.open() } })
    }
    Connections {
        target: workspaceSettings
        function onHiddenLayerAdjustmentsChanged() {
            MenuVisibility.apply(createLayerMenu, window.layerMenuEntries, workspaceSettings.hiddenLayerAdjustments)
        }
        function onToolLayoutChanged() { window.refreshToolLayout() }
    }
    Connections {
        target: editor
        function onPortraitLayersCreated() { portraitPanel.open() }
        function onLayersChanged() {
            if (layerPropertiesDialog.opened && layerPropertiesDialog.directSession &&
                    !editor.directAdjustmentInfo.direct)
                layerPropertiesDialog.reject()
        }
        function onDenoiseLayerAdded() { window.openActiveLayerProperties() }
        function onErrorOccurred(message) {
            window.resumeAfterSave=false
            window.saveInFlight=false
            window.quittingDocuments=false
            window.quitApprovedIds=[]
            errorLabel.text=message
            errorDialog.open()
        }
        function onProjectSaved(url) {
            window.saveInFlight=false
            recentFiles.add(url)
            if(window.resumeAfterSave) {
                window.resumeAfterSave=false
                window.perform(window.pendingAction)
            }
        }
        function onOperationChanged() {
            window.finishFrequencyPropertiesRequest()
            if(window.saveInFlight && !editor.operationBusy) {
                window.saveInFlight=false
                window.resumeAfterSave=false
                window.quittingDocuments=false
                window.quitApprovedIds=[]
            }
        }
        function onXmpSettingsSkipped(added, settings) {
            xmpReport.added = added
            xmpReport.skipped = settings
            xmpReport.open()
        }
        function onStatusMessage(message) { window.status = message; statusTimer.restart() }
        function onCanvasSizeChanged() { Qt.callLater(window.fitCanvas) }
    }
    Connections {
        target: shortcuts
        function onErrorOccurred(message) { errorLabel.text = message; errorDialog.open() }
    }
    Timer {
        objectName:"mixerAirbrushTimer"
        interval:50;repeat:true
        running:editor.tool === "mixerBrush" && editor.mixerAirbrush && drawingArea.pressed
                && !window.modalOpen && !window.stampSourcePicking
        onTriggered:editor.accumulateMixerBrush()
    }
    Timer { id: informationPointerTimer; interval: 16; onTriggered: window.refreshInformationColor() }
    onInformationToolChanged: {
        if (workspaceRestored && ["picker", "colorSampler", "ruler"].indexOf(informationTool) >= 0)
            showInformationPanel()
    }
    onCurvePickerModeChanged: if (curvePickerMode.length) showInformationPanel()
    onColorPickerModeChanged: if (colorPickerMode.length) showInformationPanel()
    Timer { id: statusTimer; interval: 5000; onTriggered: window.status = qsTr("Prêt à créer") }
    Timer { id: layerPreviewTimer; interval: 16; onTriggered: window.flushLayerPreview() }
    Timer { id: workspaceSaveTimer; interval: 250; onTriggered: window.saveWorkspaceLayout() }

    Action { id: closeDocumentAction; objectName: "closeDocumentAction"; text: qsTr("Fermer le document"); shortcut: (shortcuts.revision, shortcuts.sequence("closeDocument")); enabled: window.hasDocument && !window.modalOpen && !window.saveInFlight; onTriggered: window.closeDocument(documents.activeId) }
    Shortcut { sequence: (shortcuts.revision, shortcuts.sequence("nextDocument")); enabled: documents.documents.length > 1 && !window.modalOpen && !window.saveInFlight; onActivated: { const list=documents.documents;const i=list.findIndex(function(d){return d.id===documents.activeId});window.activateDocument(list[(i+1)%list.length].id) } }
    Shortcut { sequence: (shortcuts.revision, shortcuts.sequence("previousDocument")); enabled: documents.documents.length > 1 && !window.modalOpen && !window.saveInFlight; onActivated: { const list=documents.documents;const i=list.findIndex(function(d){return d.id===documents.activeId});window.activateDocument(list[(i+list.length-1)%list.length].id) } }
    Action { id: newAction; text: qsTr("Nouveau…"); shortcut: (shortcuts.revision, shortcuts.sequence("new")); enabled: !window.modalOpen; onTriggered: guard("new") }
    Action { id: openAction; text: qsTr("Ouvrir…"); shortcut: (shortcuts.revision, shortcuts.sequence("open")); enabled: !window.modalOpen; onTriggered: guard("open") }
    Action { id: saveAction; text: qsTr("Enregistrer le projet"); shortcut: (shortcuts.revision, shortcuts.sequence("save")); enabled: window.hasDocument && !window.modalOpen && !editor.pixelEditBusy; onTriggered: { resumeAfterSave=false; save(false) } }
    Action { id: saveAsAction; text: qsTr("Enregistrer sous…"); shortcut: (shortcuts.revision, shortcuts.sequence("saveAs")); enabled: window.hasDocument && !window.modalOpen && !editor.pixelEditBusy; onTriggered: { resumeAfterSave=false; save(true) } }
    Action { id: exportAction; text: qsTr("Exporter l’image…"); shortcut: (shortcuts.revision, shortcuts.sequence("export")); enabled: window.hasDocument && !window.modalOpen && !editor.pixelEditBusy; onTriggered: exportDialog.open() }
    Action { id: importAction; text: qsTr("Importer comme calque…"); shortcut: (shortcuts.revision, shortcuts.sequence("import")); enabled: window.hasDocument && !window.modalOpen; onTriggered: { importing=true; openDialog.open() } }
    Action { id: undoAction; text: qsTr("Annuler"); shortcut: (shortcuts.revision, shortcuts.sequence("undo")); enabled: (editor.transformActive || editor.canUndo || editor.selectionBusy || editor.pixelEditBusy) && (!window.modalOpen || editor.transformActive || editor.operationBusy || editor.selectionBusy); onTriggered: editor.undo() }
    Action { id: redoAction; text: qsTr("Rétablir"); shortcut: (shortcuts.revision, shortcuts.sequence("redo")); enabled: (editor.canRedo || editor.selectionBusy || editor.pixelEditBusy) && (!window.modalOpen || editor.operationBusy); onTriggered: editor.redo() }
    Action { id: cutAction; objectName: "cutAction"; text: qsTr("Couper"); shortcut: (shortcuts.revision, shortcuts.sequence("cut")); enabled: !window.editingText && !window.modalOpen && !editor.pixelEditBusy && editor.hasSelection && !activeInfo.locked && (activeInfo.kind === "pixel" || editor.editingMask); onTriggered: editor.cut() }
    Action { id: copyAction; objectName: "copyAction"; text: qsTr("Copier"); shortcut: (shortcuts.revision, shortcuts.sequence("copy")); enabled: !window.editingText && !window.modalOpen && !editor.pixelEditBusy && editor.width > 0; onTriggered: editor.copy() }
    Action { id: copyMergedAction; text: qsTr("Copier avec fusion"); shortcut: (shortcuts.revision, shortcuts.sequence("copyMerged")); enabled: copyAction.enabled; onTriggered: editor.copyMerged() }
    Action { id: pasteAction; objectName: "pasteAction"; text: qsTr("Coller"); shortcut: (shortcuts.revision, shortcuts.sequence("paste")); enabled: !window.editingText && (!window.modalOpen || editor.clipboardTransferPending) && (!editor.pixelEditBusy || editor.clipboardTransferPending) && (editor.canPaste || editor.clipboardTransferPending) && editor.width > 0; onTriggered: editor.paste() }
    Action { id: pastePlaceAction; text: qsTr("Coller sur place"); shortcut: (shortcuts.revision, shortcuts.sequence("pasteInPlace")); enabled: pasteAction.enabled; onTriggered: editor.pasteSpecial("place") }
    Action { id: pasteInsideAction; text: qsTr("Coller dans la sélection"); shortcut: (shortcuts.revision, shortcuts.sequence("pasteInto")); enabled: copyAction.enabled && editor.canPaste && editor.hasSelection; onTriggered: editor.pasteSpecial("inside") }
    Action { id: pasteOutsideAction; text: qsTr("Coller hors de la sélection"); shortcut: (shortcuts.revision, shortcuts.sequence("pasteOutside")); enabled: pasteInsideAction.enabled; onTriggered: editor.pasteSpecial("outside") }
    Action { id: layerViaCutAction; text: qsTr("Nouveau calque par couper"); shortcut: (shortcuts.revision, shortcuts.sequence("layerViaCut")); enabled: cutAction.enabled && !editor.editingMask; onTriggered: editor.layerViaSelection(true) }
    Action { id: selectAction; text: qsTr("Tout sélectionner"); shortcut: (shortcuts.revision, shortcuts.sequence("selectAll")); enabled: !window.editingText && !window.modalOpen; onTriggered: editor.selectAll() }
    Action { id: deselectAction; text: qsTr("Désélectionner"); shortcut: (shortcuts.revision, shortcuts.sequence("deselect")); enabled: (editor.hasSelection || editor.polygonLassoActive) && !window.editingText && !window.modalOpen; onTriggered: editor.deselect() }
    Action { id: deleteAction; text: qsTr("Effacer les pixels"); shortcut: (shortcuts.revision, shortcuts.sequence("clear")); enabled: !window.editingText && !window.modalOpen; onTriggered: { if(window.penToolActive)editor.deletePenPoints();else if(window.sliceToolActive) editor.deleteActiveSlice(); else editor.clearSelected() } }
    Action { id: addAction; text: qsTr("Nouveau calque"); shortcut: (shortcuts.revision, shortcuts.sequence("newLayer")); enabled: window.hasDocument && !window.modalOpen; onTriggered: editor.addLayer() }
    Action { id: duplicateAction; text: editor.hasSelection && !editor.editingMask ? qsTr("Nouveau calque par copie de sélection") : qsTr("Dupliquer le calque"); shortcut: (shortcuts.revision, shortcuts.sequence("duplicateLayer")); enabled: !window.modalOpen && !editor.pixelEditBusy; onTriggered: { if(editor.hasSelection && !editor.editingMask)editor.layerViaSelection(false);else editor.duplicateLayer() } }
    Action { id: mergeAction; objectName: "mergeLayersAction"; text: editor.selectedLayerCount > 1 ? qsTr("Fusionner les calques sélectionnés") : activeInfo.kind === "group" ? qsTr("Fusionner le groupe") : qsTr("Fusionner vers le bas"); shortcut: (shortcuts.revision, shortcuts.sequence("mergeLayers")); enabled: !window.editingText && !window.modalOpen && editor.layerMergeActions.selected; onTriggered: editor.mergeLayers("selected") }
    Action { id: mergeVisibleAction; objectName: "mergeVisibleAction"; text: qsTr("Fusionner les calques visibles"); shortcut: (shortcuts.revision, shortcuts.sequence("mergeVisible")); enabled: !window.editingText && !window.modalOpen && editor.layerMergeActions.visible; onTriggered: editor.mergeLayers("visible") }
    Action { id: stampSelectedAction; text: qsTr("Créer un calque des sélectionnés fusionnés"); shortcut: (shortcuts.revision, shortcuts.sequence("stampSelected")); enabled: !window.editingText && !window.modalOpen && editor.layerMergeActions.stampSelected; onTriggered: editor.mergeLayers("stampSelected") }
    Action { id: stampVisibleAction; objectName: "stampVisibleAction"; text: qsTr("Créer un calque des visibles fusionnés"); shortcut: (shortcuts.revision, shortcuts.sequence("stampVisible")); enabled: !window.editingText && !window.modalOpen && editor.layerMergeActions.stampVisible; onTriggered: editor.mergeLayers("stampVisible") }
    Action { id: mergeClippingAction; text: qsTr("Fusionner le masque d’écrêtage"); shortcut: (shortcuts.revision, shortcuts.sequence("mergeClipping")); enabled: !window.editingText && !window.modalOpen && editor.layerMergeActions.clipping; onTriggered: editor.mergeLayers("clipping") }
    Action { id: flattenAction; objectName: "flattenAction"; text: qsTr("Aplatir l’image"); shortcut: (shortcuts.revision, shortcuts.sequence("flattenImage")); enabled: !window.editingText && !window.modalOpen && editor.layerMergeActions.flatten; onTriggered: window.requestFlatten() }
    Action {
        id: importModel3DAction
        text: qsTr("Importer un modèle 3D…")
        enabled: !editor.pixelEditBusy && !editor.rawLoading && !editor.transformActive
        onTriggered: importModel3DDialog.open()
    }
    Action {
        id: meshyAction
        objectName: "meshyAction"
        text: qsTr("Générer un calque 3D avec Meshy…")
        enabled: !window.modalOpen && !editor.pixelEditBusy && !editor.rawLoading && !editor.selectionBusy && !meshy.busy
        onTriggered: meshyDialog.open()
    }
    Action {
        id: model3dPaintAction
        text: qsTr("Peindre sur le modèle 3D")
        enabled: model3dControls.editableModel && !window.modalOpen && !editor.pixelEditBusy
                 && !editor.rawLoading && !editor.transformActive
        onTriggered: {
            editor.tool = "brush"
            workspace.forceActiveFocus()
        }
    }
    Action {
        id: surfacePaintAction
        objectName: "surfacePaintAction"
        text: qsTr("Peindre sur une surface")
        enabled: aiImages.localSurfaceAvailable && !window.modalOpen && !editor.pixelEditBusy
                 && !editor.selectionBusy && !aiImages.busy && !aiImages.pendingResult && editor.width > 0
        onTriggered: aiImages.analyzeSurfaceLocally()
    }
    Action {
        id: relightAction
        objectName: "relightAction"
        text: qsTr("Rééclairage…")
        enabled: surfacePaintAction.enabled && !aiImages.surfacePicking && !editor.transformActive
        onTriggered: aiImages.analyzeSurfaceLocally(true)
    }
    component Model3DMenu: DarkMenu {
        title: "3D"
        DarkMenuItem { objectName: "importModel3DMenuItem"; action: importModel3DAction }
        DarkMenuItem { objectName: "meshyMenuItem"; action: meshyAction }
        DarkMenuItem { objectName: "model3dPaintMenuItem"; action: model3dPaintAction }
        DarkMenuItem { objectName: "surfacePaintMenuItem"; action: surfacePaintAction }
        DarkMenuItem { objectName: "relightMenuItem"; property string adjustmentType: "relight"; action: relightAction }
    }
    Action {
        id: importXmpAction
        text: qsTr("Importer des réglages Adobe XMP…")
        enabled: !window.modalOpen && !editor.pixelEditBusy && editor.width > 0
        onTriggered: xmpDialog.open()
    }
    Action {
        id: referenceLookAction
        text: qsTr("Reproduire le rendu d’une image…")
        enabled: importXmpAction.enabled
        onTriggered: referenceDialog.open()
    }
    Action { id: aiAction; objectName: "aiImageAction"; text: qsTr("Créer avec l’IA…"); shortcut: (shortcuts.revision, shortcuts.sequence("aiGenerate")); enabled: !window.modalOpen && !editor.pixelEditBusy && !editor.selectionBusy && !aiImages.busy && !aiImages.pendingResult && editor.width > 0; onTriggered: aiDialog.start() }
    readonly property bool transformEnabled: !editingText && !blockingModalOpen && (!modalOpen || editor.transformActive)
                                             && !editor.pixelEditBusy && editor.width > 0
    function startTransform(mode, copy, selectionOnly) {
        if (editor.beginTransform(mode, copy === true, selectionOnly === true))
            workspace.forceActiveFocus()
    }
    Action { id: freeTransformAction; objectName: "freeTransformAction"; text: qsTr("Transformation manuelle"); shortcut: (shortcuts.revision, shortcuts.sequence("freeTransform")); enabled: window.transformEnabled; onTriggered: window.startTransform("free") }
    Action { id: transformAgainAction; objectName: "transformAgainAction"; text: qsTr("Répéter la transformation"); shortcut: (shortcuts.revision, shortcuts.sequence("transformAgain")); enabled: window.transformEnabled && editor.canRepeatTransform && !editor.transformActive; onTriggered: editor.repeatTransform(false) }
    Shortcut { sequence: (shortcuts.revision, shortcuts.sequence("transformCopy")); enabled: window.transformEnabled && !editor.transformActive; onActivated: window.startTransform("free", true) }
    Shortcut { sequence: (shortcuts.revision, shortcuts.sequence("transformAgainCopy")); enabled: transformAgainAction.enabled; onActivated: editor.repeatTransform(true) }
    Shortcut { sequence: (shortcuts.revision, shortcuts.sequence("warp")); enabled: window.transformEnabled; onActivated: window.startTransform("warp") }
    Action { id: preferencesAction; objectName: "preferencesAction"; text: Qt.platform.os === "osx" ? "Preferences…" : qsTr("Réglages…"); shortcut: (shortcuts.revision, shortcuts.sequence("preferences")); enabled: !window.modalOpen; onTriggered: window.openPreferences() }
    Instantiator {
        model: (window.toolbarRevision, window.toolLayout)
        delegate: Shortcut {
            required property var modelData
            sequence: (shortcuts.revision, shortcuts.sequence(modelData.shortcut))
            enabled: !window.editingText && !window.modalOpen && !toolInput.handlesSequence(sequence)
            onActivated: window.selectActiveGroupTool(modelData.id)
        }
    }
    Shortcut {
        enabled: !window.modalOpen || editor.transformActive || editor.operationBusy || editor.selectionBusy
        sequence: "Escape"
        onActivated: {
            if(surfacePaintBar.visible && !window.modalOpen){aiImages.cancel();return}
            if(editor.transformActive){editor.cancelTransform();return}
            if(editor.operationBusy){editor.cancelOperation();return}
            if (model3dControls.cancelGesture() || model3dPanel.cancelGesture()) return
            if(editor.selectionBusy){editor.cancelSelectionOperation();return}
            if(window.penToolActive){if(drawingArea.pressed)editor.endPenGesture(true);else if(editor.penDrawing)editor.finishPenPath();else editor.setActivePenPath(-1);return}
            if (editor.magicEraserBusy) { editor.cancelMagicErase(); return }
            if (window.cropToolActive) { editor.cancelCrop(); return }
            if (window.sliceToolActive) { editor.endSliceGesture(true); return }
            const movingContent = editor.patchBusy || editor.removeHasPending || editor.removeBusy || editor.tool === "remove" || editor.contentMoveBusy
                    || (editor.tool === "contentAwareMove" && editor.patchDragging)
            const pendingGesture=editor.polygonLassoActive || drawingArea.pressed
            editor.cancelStroke()
            editor.cancelPolygonLasso()
            drawingArea.restoreSelectionMode()
            if (!movingContent && !pendingGesture) editor.deselect()
        }
    }
    Instantiator {
        model: (shortcuts.revision, shortcuts.entries.filter(function(entry) {
            return entry.editable && window.additionalShortcutIds.indexOf(entry.id) >= 0
        }))
        delegate: Shortcut {
            required property var modelData
            objectName: "commandShortcut_" + modelData.id
            sequence: modelData.sequence
            enabled: !window.editingText && !window.modalOpen &&
                     !(window.keyboardCommandFocused && (modelData.sequence === "Tab" || modelData.sequence === "Shift+Tab")) &&
                     (!layerPropertiesDialog.opened || (modelData.id !== "hidePanels" && modelData.id !== "hideAllPanels"))
            onActivated: window.activateShortcut(modelData.id)
        }
    }
    FolderDialog {
        id: sliceFolderDialog
        objectName: "sliceFolderDialog"
        title: qsTr("Exporter les tranches utilisateur en PNG")
        onAccepted: editor.exportSlices(selectedFolder)
    }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("zoomFit")); onActivated: fitCanvas() }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("zoomActual")); onActivated: setZoom(1) }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("brushSmaller")); onActivated: window.stepBrushSize(-1) }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("brushLarger")); onActivated: window.stepBrushSize(1) }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("brushSofter")); onActivated: editor.brushHardness = editor.brushHardness-0.25 }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("brushHarder")); onActivated: editor.brushHardness = editor.brushHardness+0.25 }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("defaultColors")); onActivated: editor.resetColors() }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("swapColors")); onActivated: editor.swapColors() }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("foregroundFill")); onActivated: editor.fillWithColor(true, false) }
    Shortcut { objectName: "backgroundFillShortcut"; enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("backgroundFill")); onActivated: editor.fillWithColor(false, false) }
    Shortcut {
        objectName: "maskColorFillShortcut"
        enabled: !window.editingText && !window.modalOpen
        sequence: (shortcuts.revision, shortcuts.sequence("fillDialog"))
        onActivated: window.openFillColor()
    }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("foregroundFillPreserve")); onActivated: editor.fillWithColor(true, true) }
    Shortcut { enabled: !window.editingText && !window.modalOpen; sequence: (shortcuts.revision, shortcuts.sequence("backgroundFillPreserve")); onActivated: editor.fillWithColor(false, true) }

    menuBar: MenuBar {
        background: Rectangle { color: Studio.rail }
        delegate: MenuBarItem {
            id: menuBarItem
            contentItem: Text {
                text: menuBarItem.text
                color: menuBarItem.highlighted || menuBarItem.down ? Studio.ink : Studio.ink
                font: menuBarItem.font
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                color: menuBarItem.highlighted || menuBarItem.down
                       ? Studio.selected
                       : menuBarItem.hovered ? Studio.hover : "transparent"
            }
        }
        DarkMenu {
            title: qsTr("Fichier")
            DarkMenuItem { text: qsTr("Accueil…"); enabled: !window.modalOpen; onTriggered: { recentFiles.refresh(); welcomeDialog.open() } }
            DarkMenuItem { action: newAction }
            DarkMenuItem { action: openAction }
            DarkMenuItem {
                text: qsTr("Débruiter les RAW à l’import")
                checkable: true
                checked: workspaceSettings.rawDenoise
                onTriggered: workspaceSettings.rawDenoise = checked
            }
            DarkMenuItem { action: closeDocumentAction }
            DarkMenu {
                id: recentFilesMenu
                objectName: "recentFilesMenu"
                title: qsTr("Ouvrir les fichiers récents")
                implicitWidth: 300
                width: implicitWidth
                enabled: recentFiles.entries.length>0
                onAboutToShow: recentFiles.refresh()
                Instantiator {
                    model: recentFiles.entries
                    delegate: DarkMenuItem {
                        id: recentFileEntry
                        required property var modelData
                        objectName: "recentFileItem"
                        implicitWidth: 300
                        width: recentFilesMenu.width
                        text: window.compactRecentPath(modelData.path)
                        contentItem: Label {
                            objectName: "recentFilePathLabel"
                            text: recentFileEntry.text
                            color: recentFileEntry.highlighted ? "#ffffff" : "#dbe1e8"
                            font: recentFileEntry.font
                            verticalAlignment: Text.AlignVCenter
                            maximumLineCount: 1
                        }
                        ToolTip.visible: hovered
                        ToolTip.text: modelData.path
                        ToolTip.delay: 500
                        onTriggered: window.guardRecent(modelData.url)
                    }
                    onObjectAdded: function(index, object) { recentFilesMenu.insertItem(index,object) }
                    onObjectRemoved: function(index, object) { recentFilesMenu.removeItem(object) }
                }
                MenuSeparator { visible: recentFiles.entries.length>0 }
                DarkMenuItem { text: qsTr("Effacer la liste des fichiers récents"); enabled: recentFiles.entries.length>0; onTriggered: recentFiles.clear() }
            }
            DarkMenuItem { action: importAction }
            DarkMenuItem { action: aiAction }
            MenuSeparator {}
            DarkMenuItem { action: saveAction }
            DarkMenuItem { action: saveAsAction }
            DarkMenuItem { action: exportAction }
            MenuSeparator {}
            DarkMenuItem { text: qsTr("Ouvrir la composition de démonstration"); onTriggered: guard("demo") }
            DarkMenuItem { text: qsTr("Quitter"); onTriggered: guard("close") }
        }
        DarkMenu {
            title: qsTr("Édition")
            DarkMenuItem { action: undoAction }
            DarkMenuItem { action: redoAction }
            MenuSeparator {}
            DarkMenuItem { action: cutAction }
            DarkMenuItem { action: copyAction }
            DarkMenuItem { action: copyMergedAction }
            DarkMenuItem { action: pasteAction }
            DarkMenu {
                title: qsTr("Collage spécial")
                DarkMenuItem { action: pastePlaceAction }
                DarkMenuItem { action: pasteInsideAction }
                DarkMenuItem { action: pasteOutsideAction }
            }
            DarkMenuItem { action: deleteAction }
            MenuSeparator {}
            DarkMenuItem { action: freeTransformAction }
            TransformMenu {
                objectName: "layerTransformMenu"
                document: editor
                enabled: window.transformEnabled
                againAction: transformAgainAction
                startTransform: function(mode) { window.startTransform(mode) }
            }
            MenuSeparator {}
            DarkMenuItem { action: preferencesAction }
        }
        DarkMenu {
            title: qsTr("Image")
            DarkMenuItem { text: qsTr("Dimensions de l’image…"); onTriggered: { resizeWidth.value=editor.width; resizeHeight.value=editor.height; resizeDialog.open() } }
            DarkMenu {
                title: qsTr("Profondeur des couleurs")
                DarkMenuItem { text: qsTr("8 bits par canal"); checkable: true; checked: editor.channelBits === 8; onTriggered: editor.requestChannelBits(8) }
                DarkMenuItem { text: qsTr("16 bits par canal"); checkable: true; checked: editor.channelBits === 16; onTriggered: editor.requestChannelBits(16) }
            }
            DarkMenuItem { text: qsTr("Recadrer selon la sélection"); enabled: editor.hasSelection; onTriggered: editor.cropToSelection() }
            MenuSeparator {}
            DarkMenuItem { text: qsTr("Rotation de 90° à droite"); onTriggered: editor.transformImage("rotateRight") }
            DarkMenuItem { text: qsTr("Rotation de 90° à gauche"); onTriggered: editor.transformImage("rotateLeft") }
            DarkMenuItem { text: qsTr("Symétrie horizontale"); onTriggered: editor.transformImage("flipH") }
            DarkMenuItem { text: qsTr("Symétrie verticale"); onTriggered: editor.transformImage("flipV") }
        }
        DarkMenu {
            title: qsTr("Calque")
            DarkMenuItem { action: addAction }
            DarkMenuItem { action: duplicateAction }
            DarkMenuItem { action: layerViaCutAction }
            DarkMenuItem { action: importXmpAction }
            DarkMenuItem { action: referenceLookAction }
            DarkMenuItem { action: aiAction }
            DarkMenu {
                objectName: "newAdjustmentLayerMenu"
                title: qsTr("Nouveau calque de réglage")
                DarkMenuItem { text: qsTr("Couleur unie…"); onTriggered: addAdjustmentLayer("solidColor") }
                DarkMenuItem { text: qsTr("Lumière"); onTriggered: addAdjustmentLayer("light") }
                DarkMenuItem { action: relightAction }
                DarkMenuItem { text: qsTr("Niveaux"); onTriggered: addAdjustmentLayer("levels") }
                DarkMenuItem { text: qsTr("Courbes"); onTriggered: addAdjustmentLayer("curves") }
                DarkMenuItem { text: qsTr("Exposition"); onTriggered: addAdjustmentLayer("exposure") }
                DarkMenuItem { text: qsTr("Couleur"); onTriggered: addAdjustmentLayer("color") }
                DarkMenuItem { text: qsTr("Teinte / Saturation"); onTriggered: addAdjustmentLayer("hueSaturation") }
                DarkMenuItem { text: qsTr("Balance des couleurs"); onTriggered: addAdjustmentLayer("colorBalance") }
                DarkMenuItem { text: qsTr("Virage partiel"); onTriggered: addAdjustmentLayer("splitToning") }
                DarkMenuItem { text: qsTr("Texture"); onTriggered: addAdjustmentLayer("texture") }
                DarkMenuItem { text: qsTr("Clarté / Correction du voile"); onTriggered: addAdjustmentLayer("clarityDehaze") }
                DarkMenuItem { text: qsTr("Réduction du bruit RVB"); onTriggered: addAdjustmentLayer("denoise") }
                DarkMenuItem { text: qsTr("Grain"); onTriggered: addAdjustmentLayer("grain") }
                DarkMenuItem { text: qsTr("Noir et blanc"); onTriggered: addAdjustmentLayer("blackWhite") }
                DarkMenuItem { text: qsTr("Filtre photo"); onTriggered: addAdjustmentLayer("photoFilter") }
                DarkMenuItem { text: qsTr("Mélangeur de couches"); onTriggered: addAdjustmentLayer("channelMixer") }
                DarkMenuItem { text: qsTr("Style colorimétrique (LUT)"); onTriggered: addAdjustmentLayer("colorLookup") }
                DarkMenuItem { text: qsTr("Négatif"); onTriggered: addAdjustmentLayer("invert") }
                DarkMenuItem { text: qsTr("Isohélie"); onTriggered: addAdjustmentLayer("posterize") }
                DarkMenuItem { text: qsTr("Seuil"); onTriggered: addAdjustmentLayer("threshold") }
                DarkMenuItem { text: qsTr("Courbe de transfert de dégradé"); onTriggered: addAdjustmentLayer("gradientMap") }
                DarkMenuItem { text: qsTr("Correction sélective"); onTriggered: addAdjustmentLayer("selectiveColor") }
                MenuSeparator {}
                DarkMenu {
                    title: qsTr("Filtres")
                    DarkMenuItem { text: qsTr("Flou gaussien…"); onTriggered: addAdjustmentLayer("gaussianBlur") }
                    DarkMenuItem { text: qsTr("Flou directionnel…"); onTriggered: addAdjustmentLayer("motionBlur") }
                    DarkMenuItem { text: qsTr("Flou de boîte…"); onTriggered: addAdjustmentLayer("boxBlur") }
                    MenuSeparator {}
                    DarkMenuItem { text: qsTr("Netteté optimisée…"); onTriggered: addAdjustmentLayer("unsharpMask") }
                    DarkMenuItem { text: qsTr("Passe-haut…"); onTriggered: addAdjustmentLayer("highPass") }
                    MenuSeparator {}
                    DarkMenuItem { text: qsTr("Mosaïque…"); onTriggered: addAdjustmentLayer("mosaic") }
                    DarkMenuItem { text: qsTr("Ajout de bruit…"); onTriggered: addAdjustmentLayer("noise") }
                }
            }
            Model3DMenu { objectName: "layerModel3DMenu" }
            DarkMenuItem { action: portraitRetouchAction }
            DarkMenuItem { text: qsTr("Séparation de fréquences…"); enabled: !editor.pixelEditBusy; onTriggered: window.createFrequencySeparation() }
            MenuSeparator {}
            DarkMenu {
                title: qsTr("Masque de fusion")
                DarkMenuItem { text: qsTr("Tout faire apparaître"); enabled: !activeInfo.hasMask; onTriggered: editor.addLayerMask(true) }
                DarkMenuItem { text: qsTr("Tout masquer"); enabled: !activeInfo.hasMask; onTriggered: editor.addLayerMask(false) }
                DarkMenuItem { text: activeInfo.maskEnabled ? qsTr("Désactiver le masque") : qsTr("Activer le masque"); enabled: activeInfo.hasMask; onTriggered: editor.setMaskEnabled(!activeInfo.maskEnabled) }
                DarkMenuItem { text: qsTr("Inverser le masque"); enabled: activeInfo.hasMask; onTriggered: editor.invertLayerMask() }
                DarkMenuItem { text: qsTr("Supprimer le masque"); enabled: activeInfo.hasMask; onTriggered: editor.removeLayerMask() }
            }
            DarkMenu {
                title: qsTr("Masque vectoriel")
                DarkMenuItem { text: qsTr("Créer depuis le tracé actif"); enabled: editor.activePenPath >= 0 && activeInfo.kind !== "group"; onTriggered: editor.addVectorMask() }
                DarkMenuItem { text: qsTr("Modifier le tracé"); enabled: activeInfo.hasVectorMask === true; onTriggered: editor.editVectorMask() }
                DarkMenuItem { text: qsTr("Propriétés…"); enabled: activeInfo.hasVectorMask === true; onTriggered: { editor.editVectorMask(); window.openActiveLayerProperties() } }
                DarkMenuItem { text: activeInfo.vectorMaskEnabled ? qsTr("Désactiver le masque") : qsTr("Activer le masque"); enabled: activeInfo.hasVectorMask === true; onTriggered: editor.setVectorMaskEnabled(!activeInfo.vectorMaskEnabled) }
                DarkMenuItem { text: qsTr("Pixelliser le masque"); enabled: activeInfo.hasVectorMask === true && !activeInfo.hasMask; onTriggered: editor.rasterizeVectorMask() }
                DarkMenuItem { text: qsTr("Supprimer le masque"); enabled: activeInfo.hasVectorMask === true; onTriggered: editor.removeVectorMask() }
            }
            DarkMenuItem { text: qsTr("Renommer…"); onTriggered: { layerName.text=activeInfo.name; renameDialog.open() } }
            DarkMenuItem { text: qsTr("Propriétés…"); enabled: window.canOpenLayerProperties(activeInfo); onTriggered: window.openActiveLayerProperties() }
            MenuSeparator {}
            DarkMenuItem { action: mergeAction }
            DarkMenuItem { action: mergeClippingAction }
            DarkMenuItem { action: mergeVisibleAction }
            DarkMenuItem { action: stampSelectedAction }
            DarkMenuItem { action: stampVisibleAction }
            DarkMenuItem { action: flattenAction }
            DarkMenuItem { text: qsTr("Supprimer le calque"); enabled: editor.layers.length>1; onTriggered: editor.removeLayer() }
        }
        SelectionMenu {
            id: selectionMenu; objectName: "selectionMenu"
            document: editor; manager: shortcuts
            selectAllAction: selectAction; deselectAction: deselectAction
            interactionEnabled: !window.editingText && !window.modalOpen
            onTransformRequested: window.startTransform("free", false, true)
            onColorRequested: colorSelectionDialog.start()
            onModifyRequested: function(operation) { selectionModifyDialog.edit(operation) }
        }
        DarkMenu {
            title: qsTr("Réglages","image adjustments")
            DarkMenuItem { objectName: "settingsLightMenuItem"; text: qsTr("Lumière"); onTriggered: window.openDirectAdjustment("light") }
            DarkMenuItem { text: qsTr("Niveaux"); onTriggered: window.openDirectAdjustment("levels") }
            DarkMenuItem { text: qsTr("Courbes"); onTriggered: window.openDirectAdjustment("curves") }
            DarkMenuItem { text: qsTr("Couleur"); onTriggered: window.openDirectAdjustment("color") }
            DarkMenuItem { text: qsTr("Teinte / Saturation"); onTriggered: window.openDirectAdjustment("hueSaturation") }
            DarkMenuItem { text: qsTr("Balance des couleurs"); onTriggered: window.openDirectAdjustment("colorBalance") }
            MenuSeparator {}
            DarkMenuItem { text: qsTr("Noir et blanc"); onTriggered: window.openDirectAdjustment("blackWhite") }
            DarkMenuItem { text: qsTr("Filtre photo"); onTriggered: window.openDirectAdjustment("photoFilter") }
            DarkMenuItem { text: qsTr("Mélangeur de couches"); onTriggered: window.openDirectAdjustment("channelMixer") }
            DarkMenuItem { text: qsTr("Style colorimétrique (LUT)"); onTriggered: window.openDirectAdjustment("colorLookup") }
            MenuSeparator {}
            DarkMenuItem { text: qsTr("Négatif"); onTriggered: window.openDirectAdjustment("invert") }
            DarkMenuItem { text: qsTr("Isohélie"); onTriggered: window.openDirectAdjustment("posterize") }
            DarkMenuItem { text: qsTr("Seuil"); onTriggered: window.openDirectAdjustment("threshold") }
            DarkMenuItem { text: qsTr("Transfert de dégradé"); onTriggered: window.openDirectAdjustment("gradientMap") }
            DarkMenuItem { text: qsTr("Correction sélective"); onTriggered: window.openDirectAdjustment("selectiveColor") }
        }
        DarkMenu {
            title: qsTr("Filtre")
            enabled: !editor.operationBusy && !editor.pixelEditBusy
            DarkMenuItem { objectName: "directGaussianBlurMenuItem"; text: qsTr("Flou gaussien…"); onTriggered: window.openDirectAdjustment("gaussianBlur") }
            DarkMenuItem { text: qsTr("Flou directionnel…"); onTriggered: window.openDirectAdjustment("motionBlur") }
            DarkMenuItem { text: qsTr("Flou de boîte…"); onTriggered: window.openDirectAdjustment("boxBlur") }
            MenuSeparator {}
            DarkMenuItem { text: qsTr("Netteté optimisée…"); onTriggered: window.openDirectAdjustment("unsharpMask") }
            DarkMenuItem { text: qsTr("Passe-haut…"); onTriggered: window.openDirectAdjustment("highPass") }
            DarkMenuItem { text: qsTr("Mosaïque…"); onTriggered: window.openDirectAdjustment("mosaic") }
            DarkMenuItem { text: qsTr("Ajout de bruit…"); onTriggered: window.openDirectAdjustment("noise") }
        }
        DarkMenu {
            title: qsTr("Affichage")
            DarkMenuItem {
                objectName: "sideBySideMenu"
                text: qsTr("Documents côte à côte")
                checkable: true; checked: window.sideBySide
                enabled: documents.count >= 2 && !window.blockingModalOpen
                onTriggered: window.toggleSideBySide()
            }
            DarkMenuItem {
                text: qsTr("Lier le zoom et le déplacement")
                checkable: true; checked: window.sideBySide && window.viewsLinked
                enabled: window.sideBySide && !window.blockingModalOpen
                onTriggered: window.toggleViewLink()
            }
            DarkMenu {
                title: qsTr("Afficher")
                DarkMenuItem { action: selectionMenu.edgesAction }
            }
            DarkMenu {
                title: qsTr("Espace de travail")
                ButtonGroup { id: workspaceChoices }
                DarkMenuItem {
                    objectName: "generalWorkspaceMenuItem"
                    text: qsTr("Retouche générale")
                    checkable: true; ButtonGroup.group: workspaceChoices
                    checked: !workspaceSettings.portraitWorkspace
                    onTriggered: window.switchWorkspace(false)
                }
                DarkMenuItem {
                    objectName: "portraitWorkspaceMenuItem"
                    text: qsTr("Retouche portrait")
                    checkable: true; ButtonGroup.group: workspaceChoices
                    checked: workspaceSettings.portraitWorkspace
                    onTriggered: window.switchWorkspace(true)
                }
            }
            DarkMenu {
                title: qsTr("Panneaux")
                DarkMenuItem { text: qsTr("Histogramme"); checkable: true; checked: window.dockPanelVisible("histogram"); onTriggered: window.toggleDockPanel("histogram") }
                DarkMenuItem { text: qsTr("Navigateur"); checkable: true; checked: window.dockPanelVisible("navigator"); onTriggered: window.toggleDockPanel("navigator") }
                DarkMenuItem { text: qsTr("Couleur"); checkable: true; checked: window.dockPanelVisible("color"); onTriggered: window.toggleDockPanel("color") }
                DarkMenuItem { text: qsTr("Calques"); checkable: true; checked: window.dockPanelVisible("layers"); onTriggered: window.toggleDockPanel("layers") }
                DarkMenuItem { text: qsTr("Couches"); checkable: true; checked: window.dockPanelVisible("channels"); onTriggered: window.toggleDockPanel("channels") }
                DarkMenuItem { objectName: "pathsPanelMenuItem"; text: qsTr("Tracés"); checkable: true; checked: window.dockPanelVisible("paths"); onTriggered: window.toggleDockPanel("paths") }
                DarkMenuItem { objectName: "informationPanelMenuItem"; text: qsTr("Informations"); checkable: true; checked: window.dockPanelVisible("information"); onTriggered: window.toggleDockPanel("information") }
                DarkMenuItem { text: qsTr("Historique"); checkable: true; checked: window.dockPanelVisible("history"); onTriggered: window.toggleDockPanel("history") }
                MenuSeparator {}
                DarkMenuItem { text: qsTr("Rétablir la disposition de retouche"); onTriggered: window.resetWorkspacePanels() }
            }
            DarkMenuItem { text: qsTr("Parcourir les commandes au clavier"); onTriggered: Qt.callLater(function() { openWorkspaceButton.forceActiveFocus(Qt.TabFocusReason) }) }
            MenuSeparator {}
            // Avoid Qt's macOS Preferences heuristic (Options/Settings/Config prefixes).
            DarkMenuItem { objectName: "brushOptionsMenuItem"; text: qsTr("Pinceau…"); onTriggered: brushSettingsDialog.open() }
            MenuSeparator {}
            DarkMenuItem { text: qsTr("Adapter à la fenêtre"); onTriggered: fitCanvas() }
            DarkMenuItem { text: qsTr("Taille réelle · 100 %"); onTriggered: setZoom(1) }
            DarkMenuItem { text: qsTr("Zoom avant"); onTriggered: setZoom(zoom*1.25) }
            DarkMenuItem { text: qsTr("Zoom arrière"); onTriggered: setZoom(zoom/1.25) }
        }
        DarkMenu {
            title: qsTr("Aide")
            DarkMenuItem {
                text: qsTr("Guide de PhotoCrap en ligne…")
                onTriggered: Qt.openUrlExternally("https://github.com/fguilleme/PhotoCrap/blob/v" +
                    Qt.application.version + (languages.language === "en" ? "/README.en.md" : "/README.md"))
            }
            DarkMenuItem { text: qsTr("Raccourcis clavier…"); onTriggered: window.activateShortcut("keyboardSettings") }
            DarkMenuItem {
                text: qsTr("Notes de version…")
                onTriggered: Qt.openUrlExternally(languages.language === "en"
                    ? "https://github.com/fguilleme/PhotoCrap/blob/v" + Qt.application.version + "/CHANGELOG.en.md"
                    : "https://github.com/fguilleme/PhotoCrap/releases/tag/v" + Qt.application.version)
            }
            DarkMenuItem {
                objectName: "checkUpdatesMenuItem"
                text: qsTr("Rechercher des mises à jour…")
                onTriggered: { updateDialog.open(); updates.check() }
            }
            DarkMenuItem { text: qsTr("À propos de PhotoCrap"); onTriggered: aboutDialog.open() }
        }
    }

    DarkMenu {
        id: toolGroupMenu
        objectName: "toolGroupMenu"
        Instantiator {
            model: (window.toolbarRevision, window.groupTools(window.groupById(window.toolMenuGroupId), false, true))
            delegate: DarkMenuItem {
                required property var modelData
                text: modelData.label + (!modelData.implemented ? qsTr(" (NYI)") : (editor.channelBits, editor.editingMask, editor.toolSupportsDepth(modelData.name)) ? "" : qsTr(" (8 bits)"))
                enabled: modelData.implemented && (editor.channelBits, editor.editingMask, editor.toolSupportsDepth(modelData.name))
                checkable: true
                checked: window.groupById(window.toolMenuGroupId)
                         && window.groupById(window.toolMenuGroupId).active === modelData.name
                onTriggered: window.activateGroupTool(window.toolMenuGroupId, modelData.name)
            }
            onObjectAdded: function(index, object) { toolGroupMenu.insertItem(index, object) }
            onObjectRemoved: function(index, object) { toolGroupMenu.removeItem(object) }
        }
    }

    DarkMenu {
        id: vectorMaskMenu
        DarkMenuItem { text: qsTr("Propriétés du masque vectoriel…"); onTriggered: window.openActiveLayerProperties() }
        DarkMenuItem { text: qsTr("Modifier le tracé"); onTriggered: editor.editVectorMask() }
        DarkMenuItem { text: activeInfo.vectorMaskEnabled ? qsTr("Désactiver le masque vectoriel") : qsTr("Activer le masque vectoriel"); onTriggered: editor.setVectorMaskEnabled(!activeInfo.vectorMaskEnabled) }
        DarkMenuItem { text: qsTr("Pixelliser le masque vectoriel"); enabled: !activeInfo.hasMask; onTriggered: editor.rasterizeVectorMask() }
        MenuSeparator {}
        DarkMenuItem { text: qsTr("Supprimer le masque vectoriel"); onTriggered: editor.removeVectorMask() }
    }
    ColorSelectionDialog { id: colorSelectionDialog; document: editor }
    MouseArea {
        id: colorSelectionCanvasPicker
        objectName: "colorSelectionCanvasPicker"
        parent: Overlay.overlay
        anchors.fill: parent
        z: colorSelectionDialog.z-1
        visible: colorSelectionDialog.visible
        enabled: visible
        hoverEnabled: true
        preventStealing: true
        acceptedButtons: Qt.LeftButton|Qt.MiddleButton|Qt.RightButton
        property bool panning: false
        property bool inCanvas: false
        property point pressPoint
        property point initialScroll
        property point pointerPoint: Qt.point(-1,-1)
        cursorShape: panning?Qt.ClosedHandCursor:inCanvas?Qt.CrossCursor:Qt.ArrowCursor
        function documentPoint(x,y) {return artboard.mapFromItem(colorSelectionCanvasPicker,x,y)}
        function insideViewport(x,y) {
            const point=viewport.mapFromItem(colorSelectionCanvasPicker,x,y)
            return point.x>=0 && point.y>=0 && point.x<viewport.width && point.y<viewport.height
        }
        function refreshCursor() {
            const point=documentPoint(pointerPoint.x,pointerPoint.y)
            inCanvas=containsMouse && insideViewport(pointerPoint.x,pointerPoint.y)
                        && point.x>=0 && point.y>=0 && point.x<artboard.width && point.y<artboard.height
            imageCanvas.setSystemCursor(panning?Qt.ClosedHandCursor:inCanvas?Qt.CrossCursor:Qt.ArrowCursor,
                                         enabled && containsMouse && window.active,inCanvas && !panning?"picker":"hand",0)
        }
        onContainsMouseChanged: refreshCursor()
        onEnabledChanged: refreshCursor()
        onPanningChanged: refreshCursor()
        onPressed: function(mouse) {
            colorSelectionDialog.contentItem.forceActiveFocus()
            pressPoint=Qt.point(mouse.x,mouse.y)
            initialScroll=Qt.point(viewport.contentX,viewport.contentY)
            panning=insideViewport(mouse.x,mouse.y) && mouse.button!==Qt.LeftButton
        }
        onPositionChanged: function(mouse) {
            pointerPoint=Qt.point(mouse.x,mouse.y)
            if(pressed && insideViewport(pressPoint.x,pressPoint.y)) {
                const dx=mouse.x-pressPoint.x,dy=mouse.y-pressPoint.y
                if(Math.abs(dx)+Math.abs(dy)>4)panning=true
                if(panning) {
                    viewport.contentX=clampScroll(initialScroll.x-dx,viewport.contentWidth-viewport.width)
                    viewport.contentY=clampScroll(initialScroll.y-dy,viewport.contentHeight-viewport.height)
                }
            }
            refreshCursor()
        }
        onReleased: function(mouse) {
            if(!panning && mouse.button===Qt.LeftButton && insideViewport(mouse.x,mouse.y)) {
                const point=documentPoint(mouse.x,mouse.y)
                colorSelectionDialog.sampleAt(Math.floor(point.x/window.zoom),Math.floor(point.y/window.zoom),mouse.modifiers)
            }
            panning=false
        }
        onCanceled: panning=false
        onWheel: function(wheel) {
            if(insideViewport(wheel.x,wheel.y)) {
                const point=viewport.mapFromItem(colorSelectionCanvasPicker,wheel.x,wheel.y)
                const vertical=wheel.pixelDelta.y!==0?wheel.pixelDelta.y:wheel.angleDelta.y/2
                const horizontal=wheel.pixelDelta.x!==0?wheel.pixelDelta.x:wheel.angleDelta.x/2
                if(wheel.modifiers&(Qt.ControlModifier|Qt.MetaModifier)) {
                    const steps=wheel.angleDelta.y!==0?wheel.angleDelta.y/120:vertical/40
                    zoomAt(window.zoom*Math.pow(1.15,steps),point.x,point.y)
                } else if(wheel.modifiers&Qt.ShiftModifier)panCanvas(-(vertical!==0?vertical:horizontal),0)
                else panCanvas(-horizontal,-vertical)
                refreshCursor()
            }
            wheel.accepted=true
        }
    }
    Instantiator {
        model: ["zoomIn","zoomOut","zoomFit","zoomActual"]
        delegate: Shortcut {
            required property string modelData
            sequence: (shortcuts.revision,shortcuts.sequence(modelData))
            enabled: colorSelectionDialog.visible && !window.editingText
            onActivated: {
                if(modelData==="zoomFit")fitCanvas()
                else if(modelData==="zoomActual")setZoom(1)
                else setZoom(window.zoom*(modelData==="zoomIn"?1.25:.8))
                colorSelectionCanvasPicker.refreshCursor()
            }
        }
    }

    SelectionModifyDialog { id: selectionModifyDialog; objectName: "selectionModifyDialog"; document: editor }
    Rectangle {
        objectName: "operationProgress"
        parent: Overlay.overlay
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 48
        width: 420; height: 76; radius: 6; color: "#29323c"; border.color: "#657383"
        visible: editor.operationBusy
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 10
            RowLayout {
                Label { text: editor.operationLabel; color: "#dbe1e8"; Layout.fillWidth: true; elide: Text.ElideRight }
                Button { objectName: "operationCancel"; text: qsTr("Annuler"); enabled: editor.operationCancellable; onClicked: editor.cancelOperation() }
            }
            ProgressBar { Layout.fillWidth: true; from: 0; to: 1; value: Math.max(0,editor.operationProgress); indeterminate: editor.operationProgress < 0 }
        }
    }
    Rectangle {
        objectName: "selectionProgress"
        parent: Overlay.overlay
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 48
        width: 340; height: 48; radius: 6; color: "#29323c"; border.color: "#657383"
        visible: editor.selectionBusy && !colorSelectionDialog.opened
        RowLayout {
            anchors.fill: parent; anchors.margins: 6
            BusyIndicator { running: editor.selectionBusy; Layout.preferredWidth: 28; Layout.preferredHeight: 28 }
            Label { text: qsTr("Calcul de la sélection…"); color: "#dbe1e8"; Layout.fillWidth: true }
            Button { text: qsTr("Annuler"); onClicked: editor.cancelSelectionOperation() }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        Rectangle {
            Layout.fillWidth: true; implicitHeight: 44; color: Studio.rail
            RowLayout {
                anchors.fill: parent; anchors.leftMargin: 12; anchors.rightMargin: 12; spacing: 6
                ToolIcon { toolName: "studioMark"; iconColor: Studio.accent; Layout.preferredWidth: 22; Layout.preferredHeight: 22 }
                Label { text: "PhotoCrap"; color: Studio.ink; font.pixelSize: 16; font.weight: Font.DemiBold; Layout.rightMargin: 12 }
                Rectangle { color: Studio.line; implicitWidth: 1; implicitHeight: 20 }
                IconButton { id: openWorkspaceButton; toolName: "open"; hint: qsTr("Ouvrir…"); enabled: openAction.enabled; onClicked: openAction.trigger() }
                IconButton { glyph: "+"; hint: qsTr("Nouveau document"); onClicked: guard("new") }
                Flickable {
                    id: documentTabs
                    objectName: "documentTabs"
                    function revealActive() {
                        for(let i=0;i<documentTabRepeater.count;++i) {
                            const tab=documentTabRepeater.itemAt(i)
                            if(!tab || tab.modelData.id!==documents.activeId)continue
                            if(tab.x<contentX)contentX=tab.x
                            else if(tab.x+tab.width>contentX+width)contentX=tab.x+tab.width-width
                            contentX=window.clampScroll(contentX,contentWidth-width)
                        }
                    }
                    onWidthChanged: Qt.callLater(revealActive)
                    onContentWidthChanged: Qt.callLater(revealActive)
                    Connections {
                        target: documents
                        function onActiveChanged() { Qt.callLater(documentTabs.revealActive) }
                    }
                    ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                    Layout.fillWidth: true; Layout.preferredHeight: 36; Layout.minimumWidth: 85
                    contentWidth: tabsRow.width; contentHeight: height
                    clip: true; boundsBehavior: Flickable.StopAtBounds
                    Row {
                        id: tabsRow; height: parent.height; spacing: 1
                        Repeater {
                            id: documentTabRepeater
                            onCountChanged: Qt.callLater(documentTabs.revealActive)
                            model: documents.documents
                            delegate: Rectangle {
                                required property var modelData
                                objectName: "documentTab_"+modelData.id
                                width: Math.min(250,Math.max(150,tabName.implicitWidth+55)); height: 36
                                color: modelData.id===documents.activeId ? Studio.raised : tabHover.hovered ? Studio.hover : "transparent"
                                activeFocusOnTab: true
                                readonly property bool keyboardCommand: true
                                Accessible.role: Accessible.PageTab
                                Accessible.name: modelData.name
                                Accessible.selected: modelData.id === documents.activeId
                                Accessible.onPressAction: window.activateDocument(modelData.id)
                                Keys.onSpacePressed: window.activateDocument(modelData.id)
                                Keys.onReturnPressed: window.activateDocument(modelData.id)
                                border.color: Studio.accent; border.width: activeFocus ? 2 : 0
                                HoverHandler { id: tabHover }
                                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 2; color: Studio.accent; visible: modelData.id===documents.activeId }
                                MouseArea { anchors.fill: parent; onClicked: window.activateDocument(modelData.id) }
                                RowLayout {
                                    anchors.fill: parent; anchors.leftMargin: 10; spacing: 5
                                    Label { id: tabName; text: (modelData.modified ? "● " : "")+modelData.name; color: modelData.id===documents.activeId ? Studio.ink : Studio.secondary; font.weight: modelData.id===documents.activeId ? Font.DemiBold : Font.Normal; elide: Text.ElideRight; Layout.fillWidth: true; Layout.minimumWidth: 0 }
                                    Label { visible: modelData.aiBusy || modelData.busy || modelData.pendingResult; text: modelData.pendingResult && !modelData.aiBusy ? "!" : "…"; color: Studio.accent }
                                    ToolButton {
                                        objectName: "closeDocument_"+modelData.id
                                        text: "×"; implicitWidth: 28; implicitHeight: 28
                                        Accessible.name: qsTr("Fermer le document") + " : " + modelData.name; palette.buttonText: Studio.secondary
                                        enabled: !window.blockingModalOpen && !window.saveInFlight
                                        onClicked: window.closeDocument(modelData.id)
                                        ToolTip.visible: hovered; ToolTip.text: qsTr("Fermer le document")
                                    }
                                }
                            }
                        }
                    }
                }
                IconButton {
                    objectName: "sideBySideButton"; toolName: "sideBySide"
                    hint: qsTr("Documents côte à côte"); selected: window.sideBySide
                    enabled: documents.count >= 2 && !window.blockingModalOpen
                    onClicked: window.toggleSideBySide()
                }
                IconButton {
                    objectName: "linkViewsButton"; toolName: "linkViews"
                    visible: window.sideBySide; enabled: !window.blockingModalOpen
                    hint: qsTr("Lier le zoom et le déplacement")
                    selected: window.viewsLinked
                    Accessible.checkable: true; Accessible.checked: selected
                    onClicked: window.toggleViewLink()
                }
                IconButton { toolName: "undo"; hint: qsTr("Annuler"); enabled: editor.canUndo; onClicked: editor.undo() }
                IconButton { toolName: "redo"; hint: qsTr("Rétablir"); enabled: editor.canRedo; onClicked: editor.redo() }
                Rectangle { color: Studio.line; implicitWidth: 1; implicitHeight: 20; Layout.rightMargin: 4 }
                Button {
                    id: exportButton; objectName: "workspaceExport"; text: qsTr("Exporter"); enabled: exportAction.enabled
                    implicitHeight: 30; implicitWidth: 100; onClicked: exportAction.trigger()
                    background: Rectangle { radius: 4; color: exportButton.down ? Studio.line : exportButton.hovered ? Studio.hover : Studio.raised; border.color: exportButton.visualFocus ? Studio.accent : Studio.line }
                    contentItem: Row { spacing: 6; leftPadding: 5
                        ToolIcon { anchors.verticalCenter: parent.verticalCenter; width: 16; height: 16; toolName: "export"; iconColor: exportButton.enabled ? Studio.ink : Studio.disabled }
                        Label { anchors.verticalCenter: parent.verticalCenter; text: exportButton.text; color: exportButton.enabled ? Studio.ink : Studio.disabled; font.weight: Font.DemiBold }
                    }
                }
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Studio.field }
        Rectangle {
            id: surfacePaintBar
            objectName: "surfacePaintBar"
            property var controller: aiImages
            visible: controller.surfaceAnalysis && (controller.busy || controller.surfacePicking)
            onVisibleChanged: if (!visible) { surfaceProtect.checked = false; surfaceText.checked = false }
            onControllerChanged: { surfaceProtect.checked = false; surfaceText.checked = false }
            Layout.fillWidth: true
            implicitHeight: 44
            color: Studio.panel
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 12
                ComboBox {
                    id: surfaceMode
                    objectName: "surfaceSelectionMode"
                    readonly property bool followRelief: currentIndex === 1
                    Accessible.name: qsTr("Mode de sélection de la surface")
                    model: [qsTr("Face plane"), qsTr("Tissu / relief")]
                    visible: surfacePaintBar.controller.surfacePicking
                    enabled: !surfacePaintBar.controller.busy
                    ToolTip.visible: hovered
                    ToolTip.text: surfaceMode.followRelief
                                  ? qsTr("Cliquez sur le tissu pour inclure ses plis.")
                                  : qsTr("Pour poser du texte sur un angle, sélectionnez les deux faces avant de le placer.")
                }
                AiActionButton {
                    id: surfaceProtect
                    objectName: "surfaceProtectObject"
                    checkable: true
                    primary: checked
                    visible: surfacePaintBar.controller.surfacePicking && surfacePaintBar.controller.surfaceProtectionAvailable
                    enabled: !surfacePaintBar.controller.busy
                    text: qsTr("Protéger un objet")
                    onClicked: if (checked) surfaceText.checked = false
                }
                BusyIndicator {
                    visible: surfacePaintBar.controller.busy
                    running: visible
                    Layout.preferredWidth: 28
                    Layout.preferredHeight: 28
                }
                Label {
                    text: surfaceText.checked && !surfacePaintBar.controller.busy
                          ? qsTr("Cliquez sur une surface sélectionnée pour placer le texte.")
                          : surfaceProtect.checked && surfacePaintBar.controller.surfacePickingHint
                          ? qsTr("Cliquez au centre de l’objet. Clic droit pour retirer sa protection.")
                          : surfaceMode.followRelief && surfacePaintBar.controller.surfacePickingHint
                          && surfacePaintBar.controller.surfaceProtectionAvailable
                          ? qsTr("Cliquez sur le tissu pour sélectionner l’ensemble de la pièce.")
                          : !surfaceMode.followRelief && surfacePaintBar.controller.surfacePickingHint
                          ? qsTr("Cliquez sur chaque face plane. Clic droit pour en retirer une.")
                          : surfacePaintBar.controller.status
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    elide: Text.ElideRight
                }
                AiActionButton {
                    id: surfaceText
                    objectName: "surfaceTextApply"
                    checkable: true
                    primary: checked
                    text: qsTr("Texte")
                    visible: surfacePaintBar.controller.surfacePicking
                    enabled: !surfacePaintBar.controller.busy && surfacePaintBar.controller.hasSurfaceSelection
                    onClicked: if (checked) surfaceProtect.checked = false
                }
                AiActionButton {
                    objectName: "surfacePaintApply"
                    text: qsTr("Peindre")
                    visible: surfacePaintBar.controller.surfacePicking
                    enabled: !surfacePaintBar.controller.busy && surfacePaintBar.controller.hasSurfaceSelection
                    onClicked: surfacePaintBar.controller.applySurfaceSelection()
                }
                AiActionButton {
                    objectName: "surfacePaintCancel"
                    text: qsTr("Annuler")
                    onClicked: surfacePaintBar.controller.cancel()
                }
            }
        }
        TransformOptions {
            objectName: "transformOptions"
            Layout.fillWidth: true
            visible: editor.transformActive
            document: editor
            onEditCommitted: workspace.forceActiveFocus()
        }
        Rectangle {
            id: toolOptionsBar
            visible: !editor.transformActive && (window.relightPaintMode || (window.paintToolActive && editor.tool !== "mixerBrush")
                     || window.opacityToolActive || window.smartSelectionToolActive
                     || window.shapeToolActive || editor.tool === "gradient"
                     || (editor.textEditing && canvasTextEditor.state.surfaceText === true)
                     || editor.tool === "rotateView" || editor.tool === "zoomTool")
            Layout.fillWidth: true; Layout.preferredHeight: 42; color: Studio.panel
            Button {
                anchors.left: parent.left; anchors.leftMargin: 12; anchors.verticalCenter: parent.verticalCenter
                visible: window.relightPaintMode
                text: qsTr("Rééclairage…")
                onClicked: window.openActiveLayerProperties()
            }
            RowLayout {
                visible: !window.relightPaintMode
                anchors.fill: parent; anchors.leftMargin: 12; anchors.rightMargin: 12; spacing: 8
                RowLayout {
                    visible: window.paintToolActive && !window.shapeToolActive
                    spacing: 7
                    ToolIcon { toolName: editor.tool; iconColor: Studio.ink; Layout.preferredWidth: 19; Layout.preferredHeight: 19 }
                    Label { text: window.toolName; color: Studio.ink; font.weight: Font.DemiBold }
                    Rectangle { Layout.leftMargin: 4; Layout.rightMargin: 4; implicitWidth: 1; implicitHeight: 18; color: Studio.line }
                }
                RowLayout {
                    visible: editor.textEditing && canvasTextEditor.state.surfaceText === true
                    ScrubLabel { control: surfaceTextAngle; text: qsTr("Orientation du texte"); color: Studio.muted }
                    DarkSpinBox {
                        id: surfaceTextAngle
                        objectName: "surfaceTextAngle"
                        from: -180; to: 180; suffix: " °"
                        value: Math.round(canvasTextEditor.state.surfaceAngle || 0)
                        onValueModified: editor.setSurfaceTextAngle(value)
                    }
                    CheckBox {
                        visible: !canvasTextEditor.state.surfaceEdge
                        text: qsTr("Suivre les plis")
                        checked: canvasTextEditor.state.surfaceRelief === true
                        onToggled: editor.setSurfaceTextRelief(checked)
                    }
                    ScrubLabel {
                        control: surfaceTextStrength
                        visible: canvasTextEditor.state.surfaceRelief === true
                        text: qsTr("Déformation")
                        color: Studio.muted
                    }
                    DarkSpinBox {
                        id: surfaceTextStrength
                        objectName: "surfaceTextStrength"
                        visible: canvasTextEditor.state.surfaceRelief === true
                        from: 0; to: 300; suffix: " %"
                        value: Math.round((canvasTextEditor.state.surfaceStrength ?? 1) * 100)
                        onValueModified: editor.setSurfaceTextStrength(value / 100)
                    }
                }
                ScrollView {
                    visible: editor.tool === "gradient"
                    Layout.fillWidth: visible
                    Layout.minimumWidth: 0
                    Layout.preferredHeight: 40
                    contentWidth: gradientOptions.implicitWidth
                    contentHeight: 38
                    clip: true
                    ScrollBar.vertical.policy: ScrollBar.AlwaysOff
                    GradientOptions {
                        id: gradientOptions
                        objectName: "gradientOptions"
                        width: implicitWidth
                        height: 34
                        document: editor
                        onEditCommitted: workspace.forceActiveFocus()
                    }
                }
                ScrollView {
                    visible: editor.tool === "fill"
                    Layout.fillWidth: visible
                    Layout.minimumWidth: 0
                    Layout.preferredHeight: 40
                    contentWidth: fillOptions.implicitWidth
                    contentHeight: 38
                    clip: true
                    ScrollBar.vertical.policy: ScrollBar.AlwaysOff
                    FillOptions {
                        id: fillOptions
                        objectName: "fillOptions"
                        width: implicitWidth
                        height: 34
                        document: editor
                        blendModes: window.blendModeNames
                        onEditCommitted: workspace.forceActiveFocus()
                    }
                }
                RowLayout {
                    visible: window.smartSelectionToolActive
                    spacing: 1
                    Repeater {
                        model: [
                            {glyph:"□", hint:qsTr("Nouvelle sélection")},
                            {glyph:"+", hint:qsTr("Ajouter à la sélection")},
                            {glyph:"−", hint:qsTr("Soustraire de la sélection")},
                            {glyph:"∩", hint:qsTr("Intersection avec la sélection")}
                        ]
                        delegate: IconButton {
                            required property var modelData
                            required property int index
                            implicitWidth: 30; implicitHeight: 30
                            glyph: modelData.glyph
                            hint: modelData.hint
                            selected: editor.selectionMode === index
                            onClicked: editor.selectionMode = index
                        }
                    }
                }
                ScrubLabel { objectName: "brushSizeLabel"; control: brushSizeTop; visible: (window.paintToolActive && editor.tool !== "mixerBrush") || editor.tool === "quickSelection"; text: qsTr("Taille"); color: Studio.muted }
                DarkSpinBox { id: brushSizeTop; objectName: "brushSizeTop"; visible: (window.paintToolActive && editor.tool !== "mixerBrush") || editor.tool === "quickSelection"; from: 1; to: 500; value: Math.round(editor.brushSize); suffix: " px"; implicitWidth: 110; onValueModified: editor.brushSize=value }
                ScrubLabel { control: brushHardnessTop; visible: editor.tool==="brush" || editor.tool==="eraser" || window.stampToolActive || editor.tool === "healing" || (editor.tool === "historyBrush" || editor.tool === "artHistoryBrush") || editor.tool === "spotHealing" || editor.tool === "smudge" || editor.tool === "colorReplacement" || editor.tool === "quickSelection"; text: qsTr("Dureté"); color: Studio.muted; Layout.leftMargin: 4 }
                DarkSpinBox { id: brushHardnessTop; objectName: "brushHardnessTop"; visible: editor.tool==="brush" || editor.tool==="eraser" || window.stampToolActive || editor.tool === "healing" || (editor.tool === "historyBrush" || editor.tool === "artHistoryBrush") || editor.tool === "spotHealing" || editor.tool === "smudge" || editor.tool === "colorReplacement" || editor.tool === "quickSelection"; from: 0; to: 100; value: Math.round(editor.brushHardness*100); suffix: " %"; implicitWidth: 100; onValueModified: editor.brushHardness=value/100 }
                ScrubLabel { control: selectionTolerance; visible: editor.tool === "magicWand"; text: qsTr("Tolérance"); color: Studio.muted }
                DarkSpinBox { id: selectionTolerance;
                    objectName: "selectionTolerance"
                    visible: editor.tool === "magicWand"
                    from: 0; to: 255; value: editor.selectionTolerance
                    implicitWidth: 82
                    onValueModified: editor.selectionTolerance = value
                }
                CheckBox {
                    objectName: "selectionContiguous"
                    visible: editor.tool === "magicWand"
                    text: qsTr("Pixels contigus")
                    checked: editor.selectionContiguous
                    onToggled: editor.selectionContiguous = checked
                }
                CheckBox {
                    objectName: "selectionSampleAllLayers"
                    enabled: !editor.editingMask
                    visible: window.smartSelectionToolActive
                    text: qsTr("Tous les calques")
                    checked: editor.selectionSampleAllLayers
                    onToggled: editor.selectionSampleAllLayers = checked
                }
                CheckBox {
                    objectName: "selectionEnhanceEdge"
                    visible: editor.tool === "quickSelection"
                    text: qsTr("Améliorer le contour")
                    checked: editor.selectionEnhanceEdge
                    onToggled: editor.selectionEnhanceEdge = checked
                }
                ScrubLabel { control: magicEraserTolerance; visible: editor.tool === "magicEraser"; text: qsTr("Tolérance"); color: Studio.muted }
                DarkSpinBox { id: magicEraserTolerance;
                    objectName: "magicEraserTolerance"
                    visible: editor.tool === "magicEraser"
                    from: 0; to: 255; value: editor.magicEraserTolerance
                    implicitWidth: 82
                    onValueModified: editor.magicEraserTolerance = value
                }
                CheckBox {
                    objectName: "magicEraserAntialias"
                    visible: editor.tool === "magicEraser"; text: qsTr("Lissage")
                    checked: editor.magicEraserAntialias
                    onToggled: editor.magicEraserAntialias = checked
                }
                CheckBox {
                    objectName: "magicEraserContiguous"
                    visible: editor.tool === "magicEraser"; text: qsTr("Pixels contigus")
                    checked: editor.magicEraserContiguous
                    onToggled: editor.magicEraserContiguous = checked
                }
                CheckBox {
                    objectName: "magicEraserSampleAllLayers"
                    enabled: !editor.editingMask
                    visible: editor.tool === "magicEraser"; text: qsTr("Tous les calques")
                    checked: editor.magicEraserSampleAllLayers
                    onToggled: editor.magicEraserSampleAllLayers = checked
                }
                Label {
                    visible: editor.magicEraserBusy
                    text: qsTr("Effacement… Échap pour annuler")
                    color: "#c8d0d9"
                }
                ScrubLabel { control: brushOpacityTop; visible: window.opacityToolActive && editor.tool !== "fill"; text: qsTr("Opacité"); color: Studio.muted; Layout.leftMargin: 8 }
                DarkSpinBox { id: brushOpacityTop; objectName: "brushOpacityTop"; visible: window.opacityToolActive && editor.tool !== "fill"; from: 1; to: 100; value: Math.round(editor.brushOpacity*100); suffix: " %"; implicitWidth: 100; onValueModified: editor.brushOpacity=value/100 }
                ScrubLabel { control: brushFlowTop; visible: editor.tool==="brush" || editor.tool==="pencil" || editor.tool==="eraser" || window.stampToolActive || editor.tool === "healing" || (editor.tool === "historyBrush" || editor.tool === "artHistoryBrush") || editor.tool === "spotHealing"; text: qsTr("Débit"); color: Studio.muted; Layout.leftMargin: 4 }
                DarkSpinBox { id: brushFlowTop; objectName: "brushFlowTop"; visible: editor.tool==="brush" || editor.tool==="pencil" || editor.tool==="eraser" || window.stampToolActive || editor.tool === "healing" || (editor.tool === "historyBrush" || editor.tool === "artHistoryBrush") || editor.tool === "spotHealing"; from: 1; to: 100; value: Math.round(editor.brushFlow*100); suffix: " %"; implicitWidth: 100; onValueModified: editor.brushFlow=value/100 }
                Button { objectName: "brushOptionsButton"; visible: editor.tool==="brush" || editor.tool==="pencil" || editor.tool==="eraser" || window.stampToolActive || editor.tool === "healing" || (editor.tool === "historyBrush" || editor.tool === "artHistoryBrush") || editor.tool === "spotHealing" || editor.tool === "smudge"; text: qsTr("Réglages…"); implicitHeight: 32; onClicked: brushSettingsDialog.open() }
                CheckBox {
                    objectName: "stampAligned"
                    visible: window.stampToolActive
                    text: qsTr("Aligné")
                    checked: editor.stampAligned
                    onToggled: editor.stampAligned = checked
                }
                ComboBox {
                    objectName: "cloneSampleMode"
                    visible: editor.tool === "cloneStamp"
                    model: editor.editingMask ? [qsTr("Masque de fusion")] : [qsTr("Calque actif"), qsTr("Actif et inférieurs"), qsTr("Tous les calques")]
                    enabled: !editor.editingMask
                    currentIndex: editor.editingMask ? 0 : editor.cloneSampleMode
                    implicitWidth: 165; implicitHeight: 30
                    onActivated: editor.cloneSampleMode = currentIndex
                }
                ComboBox {
                    objectName: "stampPattern"
                    visible: editor.tool === "patternStamp"
                    model: editor.hasCustomStampPattern
                           ? [qsTr("Damier"), qsTr("Points"), qsTr("Rayures"), qsTr("Motif personnalisé")]
                           : [qsTr("Damier"), qsTr("Points"), qsTr("Rayures")]
                    currentIndex: editor.stampPattern
                    implicitWidth: 145; implicitHeight: 30
                    onActivated: editor.stampPattern = currentIndex
                }
                Button {
                    objectName: "defineStampPattern"
                    visible: editor.tool === "patternStamp"
                    enabled: editor.hasSelection
                    text: qsTr("Définir le motif…")
                    implicitHeight: 32
                    onClicked: editor.defineStampPattern()
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Utiliser la zone sélectionnée comme motif répétitif")
                }
                CheckBox {
                    objectName: "pencilAutoErase"
                    visible: editor.tool === "pencil"
                    text: qsTr("Effacement auto")
                    checked: editor.pencilAutoErase
                    onToggled: editor.pencilAutoErase=checked
                }
                ScrubLabel { control: retouchStrength; visible: editor.tool === "blur" || editor.tool === "sharpen" || editor.tool === "smudge"; text: qsTr("Intensité"); color: Studio.muted }
                DarkSpinBox { id: retouchStrength;
                    objectName: "retouchStrength"
                    visible: editor.tool === "blur" || editor.tool === "sharpen" || editor.tool === "smudge"
                    from: 1; to: 100; value: Math.round(editor.toolStrength*100); suffix: " %"
                    implicitWidth: 92
                    onValueModified: editor.toolStrength=value/100
                }
                ComboBox {
                    objectName: "smudgeBlendMode"
                    visible: editor.tool === "smudge"
                    model: window.blendModeNames
                    currentIndex: editor.brushBlend
                    implicitWidth: 135; implicitHeight: 30
                    onActivated: editor.brushBlend = currentIndex
                }
                CheckBox {
                    objectName: "smudgeSampleAllLayers"
                    visible: editor.tool === "smudge"
                    enabled: !editor.editingMask
                    text: qsTr("Tous les calques")
                    checked: editor.smudgeSampleAllLayers
                    onToggled: editor.smudgeSampleAllLayers = checked
                }
                CheckBox {
                    objectName: "smudgeFingerPainting"
                    visible: editor.tool === "smudge"
                    text: qsTr("Peinture au doigt")
                    checked: editor.smudgeFingerPainting
                    onToggled: editor.smudgeFingerPainting = checked
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Commencer avec la couleur de premier plan ; Option/Alt l’active temporairement")
                }
                ComboBox {
                    objectName: "replacementMode"
                    visible: editor.tool === "colorReplacement"
                    model: [qsTr("Couleur"), qsTr("Teinte"), qsTr("Saturation"), qsTr("Luminosité")]
                    currentIndex: editor.replacementMode
                    implicitWidth: 116; implicitHeight: 30
                    onActivated: editor.replacementMode = currentIndex
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Mode de remplacement")
                }
                ComboBox {
                    objectName: "replacementSampling"
                    visible: editor.tool === "colorReplacement"
                    model: [qsTr("En continu"), qsTr("Une fois"), qsTr("Arrière-plan")]
                    currentIndex: editor.replacementSampling
                    implicitWidth: 126; implicitHeight: 30
                    onActivated: editor.replacementSampling = currentIndex
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Couleur à remplacer : sous la pointe, au début du trait ou couleur d’arrière-plan")
                }
                ComboBox {
                    objectName: "replacementLimits"
                    visible: editor.tool === "colorReplacement"
                    model: [qsTr("Contiguës"), qsTr("Discontiguës"), qsTr("Contours")]
                    currentIndex: editor.replacementLimits
                    implicitWidth: 126; implicitHeight: 30
                    onActivated: editor.replacementLimits = currentIndex
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Limites du remplacement")
                }
                ScrubLabel { control: replacementTolerance; visible: editor.tool === "colorReplacement"; text: qsTr("Tolérance"); color: Studio.muted }
                DarkSpinBox { id: replacementTolerance;
                    objectName: "replacementTolerance"
                    visible: editor.tool === "colorReplacement"
                    from: 0; to: 100; value: editor.replacementTolerance
                    suffix: " %"; implicitWidth: 90
                    onValueModified: editor.replacementTolerance = value
                }
                CheckBox {
                    objectName: "replacementAntialias"
                    visible: editor.tool === "colorReplacement"
                    text: qsTr("Lissage")
                    checked: editor.replacementAntialias
                    onToggled: editor.replacementAntialias = checked
                }
                Label { visible: editor.tool === "dodge" || editor.tool === "burn"; text: qsTr("Gamme"); color: Studio.muted }
                ComboBox {
                    objectName: "retouchRange"
                    visible: editor.tool === "dodge" || editor.tool === "burn"
                    model: [qsTr("Tons foncés"), qsTr("Tons moyens"), qsTr("Tons clairs")]
                    currentIndex: editor.retouchRange
                    implicitWidth: 118; implicitHeight: 30
                    onActivated: editor.retouchRange=currentIndex
                }
                ScrubLabel { control: scrubValue9; visible: editor.tool === "dodge" || editor.tool === "burn"; text: qsTr("Exposition"); color: Studio.muted }
                DarkSpinBox { id: scrubValue9;
                    visible: editor.tool === "dodge" || editor.tool === "burn"
                    from: 1; to: 100; value: Math.round(editor.toolStrength*100); suffix: " %"
                    implicitWidth: 92
                    onValueModified: editor.toolStrength=value/100
                }
                CheckBox {
                    objectName: "protectTones"
                    visible: editor.tool === "dodge" || editor.tool === "burn"
                    text: qsTr("Protéger les tons")
                    checked: editor.protectTones
                    onToggled: editor.protectTones=checked
                }
                Label { visible: editor.tool === "sponge"; text: qsTr("Mode"); color: Studio.muted }
                ComboBox {
                    objectName: "spongeMode"
                    visible: editor.tool === "sponge"
                    model: [qsTr("Désaturer"), qsTr("Saturer")]
                    currentIndex: editor.spongeSaturate ? 1 : 0
                    implicitWidth: 108; implicitHeight: 30
                    onActivated: editor.spongeSaturate=currentIndex === 1
                }
                ScrubLabel { control: scrubValue10; visible: editor.tool === "sponge"; text: qsTr("Débit"); color: Studio.muted }
                DarkSpinBox { id: scrubValue10;
                    visible: editor.tool === "sponge"
                    from: 1; to: 100; value: Math.round(editor.toolStrength*100); suffix: " %"
                    implicitWidth: 92
                    onValueModified: editor.toolStrength=value/100
                }
                ComboBox {
                    objectName: "shapeLayerMode"
                    visible: window.shapeToolActive
                    implicitWidth: 165; implicitHeight: 30
                    model: editor.editingMask ? [qsTr("Masque de fusion")] : [qsTr("Nouveau calque"), qsTr("Pixels sur calque actif")]
                    currentIndex: editor.editingMask ? 0 : editor.shapeNewLayer ? 0 : 1
                    enabled: !editor.editingMask
                    onActivated: editor.shapeNewLayer = currentIndex === 0
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Créer une forme sur son propre calque ou dessiner dans les pixels du calque actif")
                }
                CheckBox {
                    objectName: "shapeFillEnabled"
                    visible: window.closedShapeToolActive
                    text: qsTr("Fond")
                    checked: editor.filledShapes
                    onToggled: editor.filledShapes=checked
                }
                Button {
                    objectName: "shapeFillColor"
                    visible: window.closedShapeToolActive
                    implicitWidth: 38; implicitHeight: 30
                    enabled: editor.filledShapes
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Couleur de remplissage")
                    background: Rectangle {
                        radius: 4; color: "#161b21"; border.color: "#606a75"
                        Rectangle { anchors.fill: parent; anchors.margins: 5; color: editor.shapeFillColor; border.color: "#d5d9dd" }
                    }
                    onClicked: {
                        changingShapeFill=true
                        changingShapeStroke=false
                        colorDialog.selectedColor=editor.shapeFillColor
                        colorDialog.open()
                    }
                }
                CheckBox {
                    objectName: "shapeStrokeEnabled"
                    visible: window.shapeToolActive
                    text: qsTr("Contour")
                    checked: editor.shapeStrokeEnabled
                    onToggled: editor.shapeStrokeEnabled=checked
                }
                Button {
                    objectName: "shapeStrokeColor"
                    visible: window.shapeToolActive
                    implicitWidth: 38; implicitHeight: 30
                    enabled: editor.shapeStrokeEnabled
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Couleur du contour")
                    background: Rectangle {
                        radius: 4; color: "#161b21"; border.color: "#606a75"
                        Rectangle { anchors.fill: parent; anchors.margins: 5; color: editor.shapeStrokeColor; border.color: "#d5d9dd" }
                    }
                    onClicked: {
                        changingShapeStroke=true
                        changingShapeFill=false
                        colorDialog.selectedColor=editor.shapeStrokeColor
                        colorDialog.open()
                    }
                }
                DarkSpinBox {
                    objectName: "shapeStrokeWidth"
                    visible: window.shapeToolActive
                    enabled: editor.shapeStrokeEnabled
                    from: 1; to: 500; value: Math.round(editor.shapeStrokeWidth); suffix: " px"
                    implicitWidth: 88
                    onValueModified: editor.shapeStrokeWidth=value
                }
                ComboBox {
                    objectName: "shapeStrokeStyle"
                    visible: window.shapeToolActive
                    enabled: editor.shapeStrokeEnabled
                    model: [qsTr("Trait plein"), qsTr("Tirets"), qsTr("Pointillés")]
                    currentIndex: editor.shapeStrokeStyle
                    implicitWidth: 104; implicitHeight: 30
                    onActivated: editor.shapeStrokeStyle=currentIndex
                }
                ScrubLabel { control: shapeCornerRadius; visible: editor.tool === "rectangle"; text: qsTr("Rayon"); color: Studio.muted }
                DarkSpinBox { id: shapeCornerRadius;
                    objectName: "shapeCornerRadius"
                    visible: editor.tool === "rectangle"
                    from: 0; to: 500; value: Math.round(editor.shapeCornerRadius); suffix: " px"
                    implicitWidth: 88
                    onValueModified: editor.shapeCornerRadius=value
                }
                ScrubLabel { control: shapeSides; visible: editor.tool === "polygon" || editor.tool === "star"; text: qsTr("Côtés"); color: Studio.muted }
                DarkSpinBox { id: shapeSides;
                    objectName: "shapeSides"
                    visible: editor.tool === "polygon" || editor.tool === "star"
                    from: 3; to: 100; value: editor.shapeSides
                    implicitWidth: 70
                    onValueModified: editor.shapeSides=value
                }
                ScrubLabel { control: shapeStarRatio; visible: editor.tool === "star"; text: qsTr("Creux"); color: Studio.muted }
                DarkSpinBox { id: shapeStarRatio;
                    objectName: "shapeStarRatio"
                    visible: editor.tool === "star"
                    from: 5; to: 95; value: Math.round(editor.shapeStarRatio*100); suffix: " %"
                    implicitWidth: 86
                    onValueModified: editor.shapeStarRatio=value/100
                }
                CheckBox {
                    objectName: "shapeAlignPixels"
                    visible: window.shapeToolActive && window.width >= 1420
                    text: qsTr("Aligner les pixels")
                    checked: editor.shapeAlignPixels
                    onToggled: editor.shapeAlignPixels=checked
                }
                ScrubLabel { control: viewRotationAngle; visible: editor.tool === "rotateView"; text: qsTr("Angle"); color: Studio.muted }
                DarkSpinBox { id: viewRotationAngle;
                    objectName: "viewRotationAngle"
                    visible: editor.tool === "rotateView"
                    from: -180; to: 180; value: Math.round(window.canvasRotation); suffix: " °"
                    implicitWidth: 92
                    onValueModified: window.canvasRotation=value
                }
                Button {
                    objectName: "resetViewRotation"
                    visible: editor.tool === "rotateView"
                    text: qsTr("Réinitialiser la vue")
                    implicitHeight: 32
                    onClicked: window.canvasRotation=0
                }
                Button {
                    visible: editor.tool === "zoomTool"
                    text: qsTr("−")
                    implicitHeight: 32
                    onClicked: setZoom(zoom/1.25)
                }
                Button {
                    visible: editor.tool === "zoomTool"
                    text: qsTr("+")
                    implicitHeight: 32
                    onClicked: setZoom(zoom*1.25)
                }
                Button {
                    visible: editor.tool === "zoomTool"
                    text: qsTr("Adapter")
                    implicitHeight: 32
                    onClicked: fitCanvas()
                }
                Item { visible: editor.tool !== "gradient" && editor.tool !== "fill"; Layout.fillWidth: true }
            }
        }
        Rectangle { visible: toolOptionsBar.visible; Layout.fillWidth: true; height: 1; color: Studio.field }
        SelectionOptions {
            objectName: "selectionOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && window.geometricSelectionToolActive
            document: editor
            onEditCommitted: workspace.forceActiveFocus()
        }
        PenOptions {
            id:penOptionsControl
            objectName: "penOptions"
            Layout.fillWidth:true
            visible: !editor.transformActive && window.penToolActive
            document:editor
            onEditCommitted:workspace.forceActiveFocus()
            onPathsRequested: {window.setDockPanelVisible("paths",true);pathsDock.collapsed=false}
        }
        SliceOptions {
            objectName: "sliceOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && window.sliceToolActive
            document: editor
            onExportRequested: sliceFolderDialog.open()
        }
        CropOptions {
            id: cropOptions
            onEditCommitted: workspace.forceActiveFocus()
            objectName: "cropOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && window.cropToolActive
            document: editor
        }
        RulerOptions {
            objectName:"rulerOptions"
            Layout.fillWidth:true
            visible: !editor.transformActive && editor.tool==="ruler"
            start:window.rulerStart;end:window.rulerEnd;hasMeasure:window.rulerVisible
            onClearMeasure:window.rulerVisible=false
        }
        EyedropperOptions {
            objectName: "eyedropperOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && window.eyedropperToolActive
            document: editor
            samples: window.colorSamples
            onClearSamples: window.colorSamples=[]
        }
        HistoryBrushOptions {
            objectName: "historyBrushOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && !window.relightPaintMode && editor.tool === "historyBrush"
            document: editor
            blendModes: window.blendModeNames
        }
        ArtHistoryBrushOptions {
            objectName: "artHistoryBrushOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && !window.relightPaintMode && editor.tool === "artHistoryBrush"
            document: editor
            blendModes: window.blendModeNames
        }
        RemoveOptions {
            objectName: "removeOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && !window.relightPaintMode && editor.tool === "remove"
            document: editor
        }
        ContentAwareMoveOptions {
            objectName: "contentAwareMoveOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && editor.tool === "contentAwareMove"
            document: editor
        }
        PatchOptions {
            objectName: "patchOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && editor.tool === "patch"
            document: editor
        }
        SpotHealingOptions {
            objectName: "spotHealingOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && !window.relightPaintMode && editor.tool === "spotHealing"
            document: editor
        }
        HealingBrushOptions {
            objectName: "healingBrushOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && !window.relightPaintMode && editor.tool === "healing"
            document: editor
        }
        RedEyeOptions {
            objectName: "redEyeOptions"
            Layout.fillWidth: true
            visible: !editor.transformActive && editor.tool === "redEye"
            document: editor
        }
        MixerBrushOptions {
            objectName: "mixerBrushOptions"
            onBrushSettingsRequested: brushSettingsDialog.open()
            Layout.fillWidth: true
            visible: !editor.transformActive && !window.relightPaintMode && editor.tool === "mixerBrush"
            document: editor
            onColorRequested: {
                changingSecondary = false
                colorDialog.selectedColor = editor.mixerLoadColor
                colorDialog.open()
            }
        }
        RowLayout {
            Layout.fillWidth: true; Layout.fillHeight: true; spacing: 0
            Rectangle {
                visible: !window.toolsTemporarilyHidden
                id: toolRail
                readonly property bool twoColumns: toolGroups.count * 34 + 59 > height
                Layout.preferredWidth: twoColumns ? 78 : 46; Layout.fillHeight: true; color: Studio.rail
                Flickable {
                    anchors.fill: parent; anchors.bottomMargin: 48; contentHeight: toolColumn.height + 12; clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    Grid {
                    id: toolColumn
                    y: 6; anchors.horizontalCenter: parent.horizontalCenter; spacing: 2
                    flow: Grid.TopToBottom; rows: Math.max(1, toolRail.twoColumns ? Math.ceil(toolGroups.count / 2) : toolGroups.count)
                    Repeater {
                        id: toolGroups
                        model: (window.toolbarRevision, window.visibleToolGroups())
                        delegate: IconButton {
                            id: toolButton
                            implicitWidth: 34; implicitHeight: 32
                            required property var modelData
                            objectName: "toolGroup_" + modelData.id
                            groupId: modelData.id
                            readonly property var displayedTool: window.activeToolForGroup(modelData)
                            readonly property var displayedTools: window.groupTools(modelData, false, false)
                            glyph: displayedTool ? displayedTool.icon : "?"
                            toolName: displayedTool ? displayedTool.name : ""
                            hint: displayedTool ? displayedTool.label + " (" + window.toolGroupShortcut(modelData) + ")" : ""
                            selected: !window.relightPaintMode && window.toolGroupContains(modelData, editor.tool)
                            hasMenu: window.groupTools(modelData, false, true).length > 1
                            onClicked: if (!toolGroupMenu.visible) window.selectActiveGroupTool(modelData.id)
                            onAlternateClicked: window.cycleGroupTool(modelData.id)
                            onContextRequested: window.openToolGroupMenu(modelData.id, toolButton)
                        }
                    }
                    }
                }
                Rectangle { anchors.bottom: swatches.top; anchors.horizontalCenter: parent.horizontalCenter; width: parent.width - 12; height: 1; color: Studio.line }
                Item {
                    id: swatches; anchors.bottom: parent.bottom; anchors.horizontalCenter: parent.horizontalCenter; width: 38; height: 46
                    Repeater {
                        model: 2
                        delegate: Button {
                            required property int index
                            readonly property bool foreground: index === 1
                            x: foreground ? 1 : 13; y: foreground ? 6 : 17; width: 24; height: 24
                            Accessible.name: foreground ? qsTr("Couleur de premier plan") : qsTr("Couleur d’arrière-plan")
                            ToolTip.visible: hovered; ToolTip.text: Accessible.name
                            background: Rectangle { radius: 3; color: parent.foreground ? editor.color : editor.secondaryColor; border.width: parent.visualFocus || parent.hovered ? 2 : 1; border.color: parent.visualFocus || parent.hovered ? Studio.accent : Studio.muted }
                            onClicked: { changingSecondary = !foreground; colorDialog.selectedColor = foreground ? editor.color : editor.secondaryColor; colorDialog.open() }
                        }
                    }
                }
            }
            Item {
                id: documentArea
                Layout.fillWidth: true; Layout.fillHeight: true
                readonly property real paneWidth: window.sideBySide ? Math.floor((width - 1) / 2) : width
            ColumnLayout {
                x: window.sideBySide && window.editorOnRight ? documentArea.width - width : 0
                width: documentArea.paneWidth; height: parent.height; spacing: 0
                Label {
                    visible: window.sideBySide; Layout.fillWidth: true; Layout.preferredHeight: 26
                    leftPadding: 10; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
                    text: editor.name; color: Studio.ink; font.bold: true
                    background: Rectangle { color: Studio.raised }
                }
                Item {
                    id: workspace
                    Layout.fillWidth: true; Layout.fillHeight: true; focus: true
                    Keys.priority: Keys.BeforeItem
                    Keys.onPressed: function(event) {
                        if (aiImages.surfacePicking && !window.modalOpen) {
                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                if (!surfaceText.checked) aiImages.applySurfaceSelection()
                                event.accepted = true
                            }
                            return
                        }
                        if (editor.transformActive) {
                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                editor.applyTransform(); event.accepted = true; return
                            }
                            const axes = [Qt.Key_Left, Qt.Key_Right, Qt.Key_Up, Qt.Key_Down]
                            const direction = axes.indexOf(event.key)
                            if (direction >= 0) {
                                const step = event.modifiers & Qt.ShiftModifier ? 10 : 1
                                const key = direction < 2 ? "x" : "y"
                                editor.setTransformParameter(key, editor.transformOptions[key] + (direction % 2 ? step : -step))
                                event.accepted = true; return
                            }
                        }
                        if(window.penToolActive && !window.editingText && !window.modalOpen) {
                            if(event.key===Qt.Key_Return || event.key===Qt.Key_Enter) {
                                if(event.modifiers & Qt.ControlModifier)editor.penPathToSelection((event.modifiers & Qt.ShiftModifier)?((event.modifiers & Qt.AltModifier)?3:1):(event.modifiers & Qt.AltModifier)?2:0)
                                else editor.finishPenPath()
                                event.accepted=true;return
                            }
                            if(event.key===Qt.Key_Backspace || event.key===Qt.Key_Delete) {
                                editor.deletePenPoints();event.accepted=true;return
                            }
                            if([Qt.Key_Left,Qt.Key_Right,Qt.Key_Up,Qt.Key_Down].indexOf(event.key)>=0) {
                                const step=(event.modifiers & Qt.ShiftModifier)?10:1
                                editor.nudgePenPoints(event.key===Qt.Key_Left?-step:event.key===Qt.Key_Right?step:0,event.key===Qt.Key_Up?-step:event.key===Qt.Key_Down?step:0)
                                event.accepted=true;return
                            }
                        }
                        if (!window.editingText && !window.modalOpen && !window.primaryPressed && (!window.stampSourcePicking || editor.tool === "mixerBrush")
                                && event.key >= Qt.Key_0 && event.key <= Qt.Key_9
                                && (window.paintToolActive || window.opacityToolActive || editor.tool === "move")) {
                            window.setNumericToolValue(event.key,Boolean(event.modifiers & Qt.ShiftModifier))
                            event.accepted=true; return
                        }
                        if (!window.editingText && !window.modalOpen
                                && [Qt.Key_Left,Qt.Key_Right,Qt.Key_Up,Qt.Key_Down].indexOf(event.key)>=0) {
                            const step=(event.modifiers & Qt.ShiftModifier) ? 10 : 1
                            const previous=editor.tool
                            const moveContents=window.primaryPressed && window.selectionToolActive
                            if(moveContents) editor.tool="move"
                            editor.nudgeTool(event.key===Qt.Key_Left ? -step : event.key===Qt.Key_Right ? step : 0,
                                             event.key===Qt.Key_Up ? -step : event.key===Qt.Key_Down ? step : 0,
                                             Boolean(event.modifiers & Qt.AltModifier))
                            if(moveContents) editor.tool=previous
                            event.accepted=true; return
                        }
                        if (window.cropToolActive && !window.editingText && !window.modalOpen
                                && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                            editor.applyCrop()
                            event.accepted = true
                            return
                        }
                        if (editor.polygonLassoActive && !event.isAutoRepeat
                                && (event.key === Qt.Key_Backspace || event.key === Qt.Key_Delete)) {
                            editor.removeLastPolygonLassoPoint()
                            event.accepted = true
                            return
                        }
                        if (editor.tool === "remove" && !window.editingText && !window.modalOpen
                                && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                            editor.applyRemoval()
                            event.accepted = true
                            return
                        }
                        if (editor.polygonLassoActive && !event.isAutoRepeat
                                && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                            editor.finishPolygonLasso()
                            drawingArea.restoreSelectionMode()
                            event.accepted = true
                            return
                        }
                    }
                    Rectangle { anchors.fill: parent; color: Studio.canvas }
                    // Rulers keep their visible ticks in the scene graph.
                    ViewportRuler {
                        id: horizontalRuler
                        objectName: "horizontalViewportRuler"
                        visible: window.hasDocument
                        x: 24; width: parent.width-24; height: 24
                        documentLength: editor.width
                        zoom: window.zoom
                        offset: artboard.x-viewport.contentX
                    }
                    ViewportRuler {
                        id: verticalRuler
                        objectName: "verticalViewportRuler"
                        visible: window.hasDocument
                        y: 24; width: 24; height: parent.height-24
                        vertical: true
                        documentLength: editor.height
                        zoom: window.zoom
                        offset: artboard.y-viewport.contentY
                    }
                    Flickable {
                        id: viewport
                        objectName: "viewport"
                        anchors.fill: parent; anchors.leftMargin: 24; anchors.topMargin: 24
                        clip: true; boundsBehavior: Flickable.StopAtBounds
                        contentWidth: artboard.width+width
                        contentHeight: artboard.height+height
                        interactive: false
                        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                        // Navigation covers the whole viewport and stays active with every tool.
                        WheelHandler {
                            id: wheelHandler
                            objectName: "wheelHandler"
                            target: null
                            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                            acceptedModifiers: Qt.KeyboardModifierMask
                            onWheel: function(wheel) {
                                // Flickable hosts handlers in content coordinates.
                                const viewportPoint = wheelHandler.parent.mapToItem(
                                            viewport, wheel.x, wheel.y)
                                const pixelY=wheel.pixelDelta.y
                                const pixelX=wheel.pixelDelta.x
                                const vertical=pixelY!==0 ? pixelY : wheel.angleDelta.y/2
                                const horizontal=pixelX!==0 ? pixelX : wheel.angleDelta.x/2
                                const primaryModifier=wheel.modifiers&(Qt.ControlModifier|Qt.MetaModifier)
                                if(primaryModifier) {
                                    const steps=wheel.angleDelta.y!==0 ? wheel.angleDelta.y/120 : vertical/40
                                    zoomAt(zoom*Math.pow(1.15,steps),viewportPoint.x,viewportPoint.y)
                                } else if(wheel.modifiers&Qt.ShiftModifier) {
                                    panCanvas(-(vertical!==0?vertical:horizontal),0)
                                } else if (model3dControls.wheelActive) {
                                    const steps = wheel.angleDelta.y !== 0 ? wheel.angleDelta.y / 120 : vertical / 40
                                    if (steps !== 0)
                                        model3dControls.scaleBy(steps)
                                } else {
                                    panCanvas(-horizontal,-vertical)
                                }
                                wheel.accepted=true
                            }
                        }
                        RelightHandles {
                            id: lightHandles
                            anchors.centerIn: artboard
                            width: viewport.contentWidth
                            height: viewport.contentHeight
                            rotation: artboard.rotation
                            imageWidth: artboard.width
                            imageHeight: artboard.height
                            workspace: window.contentItem
                            settingsPanel: layerPropertiesDialog.visible ? layerPropertiesDialog.contentItem.parent : null
                            rightDock: dockArea
                            z: 43
                            visible: activeInfo.adjustmentType === "relight" && activeInfo.visible &&
                                     !activeInfo.editingMask && !activeInfo.locked && !activeInfo.direct &&
                                     !window.modalOpen && !editor.operationBusy && !aiImages.surfacePicking &&
                                     (!activeInfo.groupId || !editor.layers.some(layer => layer.kind === "group" &&
                                         layer.groupId === activeInfo.groupId && (layer.locked || !layer.visible)))
                            enabled: !window.spacePressed && editor.tool !== "hand" && editor.tool !== "rotateView"
                            panel: lightPanel
                            zoom: window.zoom
                            onDragStarted: {
                                if (!layerPropertiesDialog.opened) layerPreview.checked = true
                                editor.beginLayerPreview()
                            }
                            onDragCanceled: {
                                window.cancelLayerPreviewQueue()
                                editor.cancelLayerPreview()
                            }
                        }
                        Item {
                            id: artboard
                            objectName: "artboard"
                            visible: window.hasDocument
                            property real selectionAntPhase: 0
                            x: (viewport.contentWidth-width)/2; y: (viewport.contentHeight-height)/2
                            width: editor.width*zoom; height: editor.height*zoom
                            rotation: window.canvasRotation
                            transformOrigin: Item.Center
                            Rectangle { x: 5; y: 9; width: parent.width; height: parent.height; color: "#0c1015"; opacity: 0.6 }
                            ImageCanvas {
                                id: imageCanvas
                                objectName: "imageCanvas"
                                anchors.fill: parent
                                document: editor
                                textureCacheMiB: workspaceSettings.textureCacheMiB
                                selectionPhase: artboard.selectionAntPhase
                                gpuTonePreviewEnabled: GraphicsInfo.api === GraphicsInfo.Metal
                                    || GraphicsInfo.api === GraphicsInfo.Vulkan || GraphicsInfo.api === GraphicsInfo.OpenGL
                                    || GraphicsInfo.api === GraphicsInfo.Direct3D11 || GraphicsInfo.api === GraphicsInfo.Direct3D12
                                gpuStackEnabled: GraphicsInfo.api === GraphicsInfo.Metal
                                    || GraphicsInfo.api === GraphicsInfo.Vulkan || GraphicsInfo.api === GraphicsInfo.OpenGL
                                    || GraphicsInfo.api === GraphicsInfo.Direct3D11 || GraphicsInfo.api === GraphicsInfo.Direct3D12
                                // Depend explicitly on scrolling/rotation: coordinate mapping alone
                                // does not notify a binding when the Flickable moves its content.
                                viewportRect: {
                                    const scrollX=viewport.contentX, scrollY=viewport.contentY
                                    const angle=window.canvasRotation, scale=window.zoom
                                    const points=[viewport.mapToItem(artboard,0,0),viewport.mapToItem(artboard,viewport.width,0),
                                                  viewport.mapToItem(artboard,viewport.width,viewport.height),viewport.mapToItem(artboard,0,viewport.height)]
                                    const left=Math.max(0,Math.floor(Math.min.apply(null,points.map(p=>p.x))))
                                    const top=Math.max(0,Math.floor(Math.min.apply(null,points.map(p=>p.y))))
                                    const right=Math.min(width,Math.ceil(Math.max.apply(null,points.map(p=>p.x))))
                                    const bottom=Math.min(height,Math.ceil(Math.max.apply(null,points.map(p=>p.y))))
                                    return Qt.rect(left,top,Math.max(0,right-left),Math.max(0,bottom-top))
                                }
                                Component.onCompleted: editor.setPreviewSize(Math.round(width), Math.round(height))
                                onWidthChanged: editor.setPreviewSize(Math.round(width), Math.round(height))
                                onHeightChanged: editor.setPreviewSize(Math.round(width), Math.round(height))
                            }
                            Image {
                                objectName: "surfaceSelectionOverlay"
                                anchors.fill: parent
                                z: 6
                                visible: aiImages.hasSurfacePreview
                                source: visible ? "image://layers/" + editor.documentId + "/surfacePreview/" + aiImages.surfacePreviewRevision : ""
                                cache: false
                                fillMode: Image.Stretch
                            }
                            GradientGuide {
                                id: gradientGuideControl
                                objectName: "gradientGuide"
                                anchors.fill: parent
                                z: 3
                                document: editor
                                zoom: window.zoom
                                onColorRequested: function(index, value) {
                                    editor.endStroke()
                                    window.gradientStopToEdit = index
                                    colorDialog.selectedColor = value
                                    colorDialog.open()
                                }
                            }
                            SliceOverlay {
                                id: sliceOverlay
                                objectName: "sliceOverlay"
                                viewportItem: viewport
                                z: 3
                                document: editor
                                zoom: window.zoom
                            }
                            CropOverlay {
                                id: cropOverlay
                                objectName: "cropOverlay"
                                viewportItem: viewport
                                z: 3
                                document: editor
                                zoom: window.zoom
                                showGrid: cropOptions.showGrid
                            }
                            NumberAnimation on selectionAntPhase {
                                objectName: "selectionAntAnimation"
                                from: 0
                                to: 10
                                duration: 700
                                loops: Animation.Infinite
                                // Do not wake the scene graph for invisible marching ants.
                                running: editor.selectionEdgesVisible && editor.hasSelection
                                         && window.visible && window.visibility !== Window.Minimized
                            }
                            Rectangle {
                                objectName: "redEyeRegionOverlay"
                                x: editor.redEyeRegion.x * zoom
                                y: editor.redEyeRegion.y * zoom
                                width: editor.redEyeRegion.width * zoom
                                height: editor.redEyeRegion.height * zoom
                                z: 2
                                enabled: false
                                visible: editor.tool === "redEye" && width > 1 && height > 1
                                color: "transparent"
                                border.color: "#f5f7f9"
                                border.width: 1
                                Rectangle {
                                    anchors.fill: parent; anchors.margins: 1
                                    color: "transparent"; border.color: "#172028"; border.width: 1
                                }
                            }
                            LassoGuide {
                                id: lassoSelectionOverlay
                                objectName: "lassoSelectionOverlay"
                                viewportItem: viewport
                                document: editor
                                zoom: window.zoom
                                phase: artboard.selectionAntPhase
                                pointerX: drawingArea.pointerX
                                pointerY: drawingArea.pointerY
                                pointerInside: drawingArea.containsMouse
                                z: 2
                            }
                            PenOverlay {
                                id:penOverlay;objectName:"penOverlay"
                                viewportItem:viewport
                                document:editor;zoom:window.zoom
                                visible:editor.activePenPath>=0 && !editor.transformActive
                                z:3
                            }
                            Rectangle {
                                visible: window.penToolActive && editor.penSelectionRect.width > 0 && editor.penSelectionRect.height > 0
                                x: editor.penSelectionRect.x * window.zoom
                                y: editor.penSelectionRect.y * window.zoom
                                width: editor.penSelectionRect.width * window.zoom
                                height: editor.penSelectionRect.height * window.zoom
                                color: "#2073c5ff"; border.color: "#b5dfff"; border.width: 1
                                z: 4
                            }
                            Item {
                                anchors.fill: parent
                                clip: canvasTextEditor.state.surfaceText === true
                                z: 30
                                TextLayerEditor {
                                    id: canvasTextEditor
                                    objectName: "textLayerOverlay"
                                    document: editor
                                    zoom: window.zoom
                                }
                            }
                            MouseArea {
                                id: drawingArea
                                objectName: "drawingArea"
                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                property bool brushAdjusting: false
                                property real brushAdjustX: 0
                                property real brushAdjustY: 0
                                property real brushAdjustSize: 0
                                property real brushAdjustHardness: 0
                                property real pointerX: 0
                                property real pointerY: 0
                                property int selectionModeBeforeGesture: -1
                                function restoreSelectionMode() {
                                    if(selectionModeBeforeGesture>=0) {
                                        const previous=selectionModeBeforeGesture;selectionModeBeforeGesture=-1
                                        editor.selectionMode=previous
                                    }
                                }
                                property bool patchInsideSelection: false
                                function updatePatchCursor() {
                                    patchInsideSelection = (editor.tool === "patch" || editor.tool === "contentAwareMove")
                                            && editor.selectionContains(pointerX / zoom, pointerY / zoom)
                                }
                                anchors.fill: parent
                                hoverEnabled: true
                                enabled: !aiImages.surfacePicking && !editor.operationBusy && !editor.magicEraserBusy && !editor.sliceBusy && !editor.cropBusy && editor.tool!=="hand" && editor.tool!=="rotateView"
                                         && editor.tool!=="zoomTool"
                                         && !window.relightPaintMode
                                preventStealing: true
                                cursorShape: window.canvasCursorShape
                                function syncSystemCursor() {
                                    const calibration=curvePickerArea.enabled && curvePickerArea.containsMouse
                                    const pickingSurface=surfacePickerArea.enabled && surfacePickerArea.containsMouse
                                    const measuring=measureToolArea.enabled && measureToolArea.containsMouse
                                    const gradientControl=gradientGuideControl.pointerActive
                                    const controllingModel = model3dControls.enabled
                                        && (model3dControls.pressed || (!window.paintToolActive && model3dControls.containsMouse))
                                    const tool=controllingModel ? "move"
                                              : pickingSurface ? ""
                                              : gradientControl ? "gradientControl"
                                              : calibration ? "curvePicker_" + (window.colorPickerMode || window.curvePickerMode)
                                              : measuring && editor.tool==="colorSampler" && measureToolArea.deleteHovered ? "colorSamplerDelete"
                                              : window.temporaryPickerActive ? "picker"
                                              : window.penToolActive ? editor.penCursorAt(pointerX/zoom,pointerY/zoom,7/zoom,window.primaryPressed,window.stampSourcePicking) : editor.tool
                                    imageCanvas.setSystemCursor(controllingModel ? model3dControls.cursorShape
                                                                : pickingSurface ? surfacePickerArea.cursorShape
                                                                : calibration || measuring ? Qt.CrossCursor : window.canvasCursorShape,
                                                                (controllingModel || containsMouse || canvasTextEditor.pointerInside || pickingSurface || calibration || measuring || gradientControl) && window.active && !window.modalOpen && (!window.spacePressed || window.repositioningGesture),
                                                                tool, editor.selectionMode, window.stampSourcePicking, !gradientControl && editor.tool!=="text" && toolInput.precise)
                                }
                                function refreshSystemCursor() {
                                    syncSystemCursor()
                                    // Native window creation and tool bindings can finish after
                                    // the initial focus/hover notification. Reapply the settled state.
                                    Qt.callLater(syncSystemCursor)
                                }
                                onEnabledChanged: refreshSystemCursor()
                                onContainsMouseChanged: {
                                    refreshSystemCursor()
                                    if (!containsMouse) window.informationPointerValid = false
                                }
                                onPressed: function(mouse) {
                                    workspace.forceActiveFocus()
                                    pointerX = mouse.x
                                    pointerY = mouse.y
                                    window.updateInformationPointer(mouse.x / zoom, mouse.y / zoom)
                                    const adjust = window.paintToolActive && (mouse.modifiers & Qt.AltModifier)
                                        && (Qt.platform.os === "osx" ? Boolean(mouse.modifiers & Qt.MetaModifier)
                                                                     : mouse.button===Qt.RightButton)
                                    if (adjust) {
                                        brushAdjusting=true;brushAdjustX=mouse.x;brushAdjustY=mouse.y
                                        brushAdjustSize=editor.brushSize;brushAdjustHardness=editor.brushHardness
                                        return
                                    }
                                    if (mouse.button===Qt.RightButton) {
                                        if(window.penToolActive)penContextMenu.popup()
                                        else if (window.paintToolActive) brushSettingsDialog.open()
                                        else mouse.accepted=false
                                        return
                                    }
                                    editor.setToolModifiers(Boolean(mouse.modifiers & Qt.ShiftModifier),Boolean(mouse.modifiers & Qt.AltModifier),false)
                                    if(window.penToolActive) {
                                        editor.beginPenGesture(mouse.x/zoom,mouse.y/zoom,7/zoom,window.primaryPressed || Boolean(mouse.modifiers & Qt.ControlModifier),Boolean(mouse.modifiers & Qt.AltModifier),Boolean(mouse.modifiers & Qt.ShiftModifier))
                                        refreshSystemCursor();return
                                    }
                                    if (window.temporaryMoveActive) {
                                        window.gesturePreviousTool=editor.tool
                                        editor.tool="move"
                                    }
                                    if (window.temporaryPickerActive) {
                                        window.pickerDragging=true
                                        editor.pickToolColor(Math.floor(mouse.x/zoom),Math.floor(mouse.y/zoom),false)
                                        return
                                    }
                                    if (window.sliceToolActive) {
                                        editor.beginSliceGesture(mouse.x/zoom,mouse.y/zoom,10/zoom,Boolean(mouse.modifiers & Qt.AltModifier))
                                        return
                                    }
                                    if (window.cropToolActive) {
                                        editor.beginCropGesture(mouse.x/zoom,mouse.y/zoom,10/zoom)
                                        return
                                    }
                                    if (editor.tool === "picker") {
                                        window.showInformationPanel()
                                        if (mouse.modifiers & Qt.ShiftModifier) {
                                            window.addColorSample(mouse.x/zoom,mouse.y/zoom)
                                            return
                                        }
                                        window.pickerPreviousColor=(mouse.modifiers & Qt.AltModifier) ? editor.secondaryColor : editor.color
                                        window.pickerDragging=true
                                        window.pickerPosition=Qt.point(mouse.x,mouse.y)
                                        editor.pickToolColor(Math.floor(mouse.x/zoom),Math.floor(mouse.y/zoom),Boolean(mouse.modifiers & Qt.AltModifier))
                                        window.pickerSampleColor=(mouse.modifiers & Qt.AltModifier) ? editor.secondaryColor : editor.color
                                        return
                                    }
                                    if (editor.tool === "cloneStamp" && (mouse.modifiers & Qt.AltModifier)) {
                                        editor.setCloneSource(mouse.x / zoom, mouse.y / zoom)
                                        return
                                    }
                                    if (window.selectionToolActive && !editor.polygonLassoActive) {
                                        selectionModeBeforeGesture = editor.selectionMode
                                        if ((mouse.modifiers & Qt.ShiftModifier) && (mouse.modifiers & Qt.AltModifier))
                                            editor.selectionMode = 3
                                        else if (mouse.modifiers & Qt.ShiftModifier)
                                            editor.selectionMode = 1
                                        else if (mouse.modifiers & Qt.AltModifier)
                                            editor.selectionMode = 2
                                    }
                                    if (editor.tool === "polygonalLasso" || editor.polygonLassoActive)
                                        editor.addPolygonLassoPoint(mouse.x / zoom, mouse.y / zoom)
                                    else
                                        editor.beginStroke(mouse.x / zoom, mouse.y / zoom, Boolean(mouse.modifiers & Qt.AltModifier), Boolean(mouse.modifiers & Qt.ShiftModifier))
                                }
                                onPositionChanged: function(mouse) {
                                    pointerX = mouse.x
                                    pointerY = mouse.y
                                    window.updateInformationPointer(mouse.x / zoom, mouse.y / zoom)
                                    if(window.penToolActive) {
                                        editor.updatePenHover(mouse.x/zoom,mouse.y/zoom)
                                        if(pressed)editor.updatePenGesture(mouse.x/zoom,mouse.y/zoom,Boolean(mouse.modifiers & Qt.ShiftModifier),Boolean(mouse.modifiers & Qt.AltModifier),window.spacePressed)
                                        refreshSystemCursor();return
                                    }
                                    if(brushAdjusting) {
                                        editor.brushSize=brushAdjustSize+(mouse.x-brushAdjustX)
                                        editor.brushHardness=brushAdjustHardness-(mouse.y-brushAdjustY)/100
                                        return
                                    }
                                    updatePatchCursor()
                                    editor.setToolModifiers(window.shiftPressed || Boolean(mouse.modifiers & Qt.ShiftModifier),window.stampSourcePicking || Boolean(mouse.modifiers & Qt.AltModifier),window.spacePressed)
                                    window.status = "X " + Math.round(mouse.x/zoom) + "   Y " + Math.round(mouse.y/zoom)
                                    if (window.temporaryPickerActive && window.pickerDragging) {
                                        editor.pickToolColor(Math.floor(mouse.x/zoom),Math.floor(mouse.y/zoom),false)
                                    } else if (editor.tool === "picker" && window.pickerDragging) {
                                        window.pickerPosition=Qt.point(mouse.x,mouse.y)
                                        editor.pickToolColor(Math.floor(mouse.x/zoom),Math.floor(mouse.y/zoom),Boolean(mouse.modifiers & Qt.AltModifier))
                                        window.pickerSampleColor=(mouse.modifiers & Qt.AltModifier) ? editor.secondaryColor : editor.color
                                    } else if (editor.polygonLassoActive) {
                                        if (pressed && ((editor.tool === "polygonalLasso" && (mouse.modifiers & Qt.AltModifier))
                                                || (editor.tool === "lasso" && !(mouse.modifiers & Qt.AltModifier))))
                                            editor.continuePolygonLasso(mouse.x/zoom,mouse.y/zoom)
                                    }
                                    else if(pressed) editor.continueStroke(mouse.x/zoom,mouse.y/zoom)
                                }
                                onReleased: function(mouse) {
                                    if(brushAdjusting) { brushAdjusting=false; return }
                                    window.pickerDragging=false
                                    if (editor.tool === "lasso" && editor.polygonLassoActive && !(mouse.modifiers & Qt.AltModifier))
                                        editor.finishPolygonLasso()
                                    else if (editor.tool !== "polygonalLasso") editor.endStroke()
                                    if (window.gesturePreviousTool.length) {
                                        editor.tool=window.gesturePreviousTool;window.gesturePreviousTool=""
                                    }
                                    if (selectionModeBeforeGesture >= 0 && !editor.polygonLassoActive) {
                                        editor.selectionMode = selectionModeBeforeGesture
                                        selectionModeBeforeGesture = -1
                                    }
                                }
                                onDoubleClicked: {
                                    if (editor.polygonLassoActive) {
                                        editor.finishPolygonLasso()
                                        if (selectionModeBeforeGesture>=0) {
                                            editor.selectionMode=selectionModeBeforeGesture;selectionModeBeforeGesture=-1
                                        }
                                    }
                                }
                                onCanceled: {
                                    if(brushAdjusting) {
                                        editor.brushSize=brushAdjustSize;editor.brushHardness=brushAdjustHardness;brushAdjusting=false
                                        return
                                    }
                                    window.pickerDragging=false
                                    if (editor.tool !== "polygonalLasso") editor.cancelStroke()
                                    if (window.gesturePreviousTool.length) {
                                        editor.tool=window.gesturePreviousTool;window.gesturePreviousTool=""
                                    }
                                    if (selectionModeBeforeGesture >= 0) {
                                        editor.selectionMode = selectionModeBeforeGesture
                                        selectionModeBeforeGesture = -1
                                    }
                                }
                            }
                            MouseArea {
                                id: model3dControls
                                objectName: "model3dCanvasControls"
                                anchors.fill: parent
                                z: 40
                                readonly property bool editableModel: window.activeInfo.kind === "model3d"
                                    && window.activeInfo.visible && !window.activeInfo.locked
                                    && !window.activeInfo.editingMask && !window.activeInfo.editingVectorMask
                                    && (!window.activeInfo.groupId || !editor.layers.some(layer =>
                                        layer.kind === "group" && layer.groupId === window.activeInfo.groupId
                                        && (layer.locked || !layer.visible)))
                                // Keep the wheel reserved for the model while its render is pending.
                                readonly property bool wheelActive: editableModel && !aiImages.surfacePicking
                                    && !window.spacePressed && !window.editingText
                                    && (!window.modalOpen || editor.operationBusy)
                                enabled: wheelActive && !window.modalOpen
                                acceptedButtons: window.paintToolActive ? Qt.RightButton : Qt.LeftButton | Qt.RightButton
                                hoverEnabled: enabled && !window.paintToolActive
                                preventStealing: true
                                cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor

                                readonly property string layerId: enabled
                                    ? editor.layerIdentity(editor.activeLayer) : ""
                                property var gesture: null
                                onLayerIdChanged: cancelGesture()
                                onEnabledChanged: {
                                    if (!enabled) cancelGesture()
                                    drawingArea.refreshSystemCursor()
                                }
                                onContainsMouseChanged: drawingArea.refreshSystemCursor()
                                onPressedChanged: drawingArea.refreshSystemCursor()

                                function startGesture(kind, x, y) {
                                    if (!enabled || !layerId.length || editor.pixelEditBusy
                                            || (window.paintToolActive && drawingArea.pressed))
                                        return false
                                    const params = window.activeInfo.parameters
                                    gesture = {kind: kind, document: editor, id: layerId, x: x, y: y,
                                               initial: params.pose3d, light: params.light3d, pose: null}
                                    return true
                                }
                                function preview(pose) {
                                    gesture.pose = pose
                                    editor.previewModel3D(editor.activeLayer, pose, gesture.light)
                                }
                                function finishGesture() {
                                    const current = gesture
                                    gesture = null
                                    wheelCommit.stop()
                                    if (current && current.pose && current.document === editor && current.id === layerId
                                            && editor.editModel3D(editor.activeLayer, current.pose, current.light)
                                            && editor.operationBusy)
                                        return
                                    if (current)
                                        current.document.cancelModel3DPreview()
                                }
                                function cancelGesture() {
                                    if (!gesture)
                                        return false
                                    const current = gesture
                                    gesture = null
                                    wheelCommit.stop()
                                    current.document.cancelModel3DPreview()
                                    return true
                                }
                                function scaleBy(steps) {
                                    if (!enabled || pressed || (gesture && gesture.kind !== "scale"))
                                        return
                                    if (!gesture && !startGesture("scale", 0, 0))
                                        return
                                    const pose = Object.assign({}, gesture.pose || gesture.initial)
                                    pose.scale = Math.max(1, Math.min(1000, pose.scale * Math.pow(1.15, steps)))
                                    preview(pose)
                                    wheelCommit.restart()
                                }
                                Timer {
                                    id: wheelCommit
                                    interval: 180
                                    onTriggered: model3dControls.finishGesture()
                                }
                                onPressed: function(mouse) {
                                    if (gesture && gesture.kind === "scale")
                                        finishGesture()
                                    workspace.forceActiveFocus()
                                    if (!gesture)
                                        startGesture(mouse.button === Qt.RightButton ? "pan" : "rotate", mouse.x, mouse.y)
                                }
                                onPositionChanged: function(mouse) {
                                    if (!pressed || !gesture || gesture.kind === "scale")
                                        return
                                    const dx = mouse.x - gesture.x, dy = mouse.y - gesture.y
                                    if (!gesture.pose && dx === 0 && dy === 0)
                                        return
                                    const pose = Object.assign({}, gesture.initial)
                                    if (gesture.kind === "pan") {
                                        pose.x = Math.max(-1000000, Math.min(1000000, pose.x + dx / window.zoom))
                                        pose.y = Math.max(-1000000, Math.min(1000000, pose.y + dy / window.zoom))
                                    } else {
                                        pose.yaw = ((pose.yaw + dx * 0.5 + 180) % 360 + 360) % 360 - 180
                                        pose.pitch = Math.max(-180, Math.min(180, pose.pitch + dy * 0.5))
                                    }
                                    preview(pose)
                                }
                                onReleased: function(mouse) {
                                    if (gesture && gesture.kind === (mouse.button === Qt.RightButton ? "pan" : "rotate"))
                                        finishGesture()
                                }
                                onCanceled: cancelGesture()
                                Connections {
                                    target: documents
                                    function onActiveAboutToChange() { model3dControls.cancelGesture() }
                                }
                            }
                            Connections {
                                target: window
                                function onCanvasCursorShapeChanged() { drawingArea.refreshSystemCursor() }
                                function onZoomChanged() { drawingArea.syncSystemCursor() }
                                function onModalOpenChanged() { drawingArea.syncSystemCursor() }
                                function onActiveChanged() { drawingArea.refreshSystemCursor() }
                                function onCurvePickerModeChanged() { drawingArea.refreshSystemCursor() }
                                function onColorPickerModeChanged() { drawingArea.refreshSystemCursor() }
                                function onStampSourcePickingChanged() { drawingArea.syncSystemCursor() }
                                function onPrimaryPressedChanged() { drawingArea.refreshSystemCursor() }
                            }
                            Connections {
                                target: gradientGuideControl
                                function onPointerActiveChanged() { drawingArea.refreshSystemCursor() }
                                function onPointerCursorChanged() { drawingArea.refreshSystemCursor() }
                            }
                            Connections {
                                target: canvasTextEditor
                                function onPointerInsideChanged(){drawingArea.refreshSystemCursor()}
                            }
                            Connections {
                                target: toolInput
                                function onPreciseChanged() { drawingArea.refreshSystemCursor() }
                            }
                            Connections {
                                target: editor
                                function onImageChanged() { if (!sampleRefreshTimer.running) sampleRefreshTimer.start() }
                                function onDocumentChanged() {
                                    if(window.sampleDocumentSession!==editor.documentSession) {
                                        window.sampleDocumentSession=editor.documentSession
                                        window.colorSamples=[];window.rulerVisible=false;window.informationPointerValid=false
                                    } else if(window.colorSamples.length) {
                                        window.colorSamples=window.colorSamples.filter(function(s){return s.x<editor.width && s.y<editor.height})
                                        sampleRefreshTimer.restart()
                                    }
                                }
                                function onSettingsChanged() { drawingArea.updatePatchCursor(); drawingArea.refreshSystemCursor(); if (!sampleRefreshTimer.running) sampleRefreshTimer.start() }
                                function onSelectionChanged() { drawingArea.updatePatchCursor() }
                                function onPatchPreviewChanged() { drawingArea.updatePatchCursor() }
                            }
                            Timer {
                                id: sampleRefreshTimer; interval:40
                                onTriggered: { window.refreshColorSamples(); window.refreshInformationColor() }
                            }
                            RulerOverlay {
                                id: rulerOverlay
                                objectName: "rulerOverlay"
                                viewportItem: viewport
                                zoom: window.zoom
                                startPoint: window.rulerStart
                                endPoint: window.rulerEnd
                                z: 4
                                visible: window.rulerVisible
                            }
                            SamplingRing {
                                id: samplingRing
                                objectName: "samplingRing"
                                x: window.pickerPosition.x-width/2
                                y: window.pickerPosition.y-height/2
                                z: 7
                                sampleColor: window.pickerSampleColor
                                previousColor: window.pickerPreviousColor
                                visible: window.pickerDragging && editor.eyedropperRing && editor.tool==="picker"
                            }
                            Repeater {
                                model: window.colorSamples
                                delegate: Canvas {
                                    required property var modelData
                                    required property int index
                                    x:modelData.x*zoom-10;y:modelData.y*zoom-10
                                    z:5;width:28;height:28;enabled:false
                                    onPaint: {
                                        const c=getContext("2d");c.reset();c.clearRect(0,0,width,height)
                                        for(const style of [{color:"#111111",width:3},{color:"#ffffff",width:1}]) {
                                            c.strokeStyle=style.color;c.lineWidth=style.width
                                            c.beginPath();c.arc(10,10,5,0,Math.PI*2);c.stroke()
                                            c.beginPath();c.moveTo(0,10);c.lineTo(20,10);c.moveTo(10,0);c.lineTo(10,20);c.stroke()
                                        }
                                        c.font="bold 10px sans-serif";c.lineWidth=3;c.strokeStyle="#111111";c.strokeText(index+1,19,26)
                                        c.fillStyle="#ffffff";c.fillText(index+1,19,26)
                                    }
                                }
                            }
                            MouseArea {
                                id: measureToolArea
                                objectName: "measureToolArea"
                                property int draggedSample: -1
                                property point pointer:Qt.point(-100,-100)
                                readonly property bool deleteHovered: window.stampSourcePicking && window.nearestColorSample(pointer.x/zoom,pointer.y/zoom)>=0
                                anchors.fill: parent; z:5
                                enabled: (editor.tool === "ruler" || editor.tool === "colorSampler") && !window.temporaryMoveActive
                                hoverEnabled: enabled; preventStealing:true
                                cursorShape: Qt.CrossCursor
                                onEnabledChanged: drawingArea.refreshSystemCursor()
                                onContainsMouseChanged: {
                                    drawingArea.refreshSystemCursor()
                                    if (!containsMouse) window.informationPointerValid = false
                                }
                                onDeleteHoveredChanged: drawingArea.syncSystemCursor()
                                onPressed: function(mouse) {
                                    workspace.forceActiveFocus()
                                    const x=mouse.x/zoom,y=mouse.y/zoom
                                    window.showInformationPanel()
                                    window.updateInformationPointer(x, y)
                                    if(editor.tool==="colorSampler") {
                                        const existing=window.nearestColorSample(x,y)
                                        if(mouse.modifiers&Qt.AltModifier) window.removeColorSample(existing)
                                        else draggedSample=existing>=0 ? existing : window.addColorSample(x,y)
                                    } else {
                                        window.rulerStart=Qt.point(x,y);window.rulerEnd=Qt.point(x,y);window.rulerVisible=true
                                    }
                                }
                                onPositionChanged: function(mouse) {
                                    const x=mouse.x/zoom,y=mouse.y/zoom
                                    pointer=Qt.point(mouse.x,mouse.y)
                                    window.updateInformationPointer(x, y)
                                    if(pressed && editor.tool==="ruler") {
                                        const dx=x-window.rulerStart.x,dy=y-window.rulerStart.y
                                        const angle=Math.round(Math.atan2(dy,dx)/(Math.PI/4))*Math.PI/4
                                        const length=Math.sqrt(dx*dx+dy*dy)
                                        window.rulerEnd=(mouse.modifiers&Qt.ShiftModifier)
                                                ? Qt.point(window.rulerStart.x+Math.cos(angle)*length,window.rulerStart.y+Math.sin(angle)*length)
                                                : Qt.point(x,y)
                                    }
                                    else if(pressed && draggedSample>=0) window.updateColorSample(draggedSample,x,y)
                                }
                                onReleased: function(mouse) {
                                    if(draggedSample>=0 && (mouse.x<0 || mouse.y<0 || mouse.x>=width || mouse.y>=height)) window.removeColorSample(draggedSample)
                                    draggedSample=-1
                                }
                                onCanceled: draggedSample=-1
                            }
                            MouseArea {
                                id: surfacePickerArea
                                objectName: "surfacePickerArea"
                                anchors.fill: parent
                                z: 45
                                enabled: aiImages.surfacePicking && !window.modalOpen && !window.spacePressed
                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                hoverEnabled: enabled
                                preventStealing: true
                                cursorShape: aiImages.busy ? Qt.WaitCursor
                                           : surfaceText.checked ? Qt.IBeamCursor : Qt.PointingHandCursor
                                onContainsMouseChanged: drawingArea.refreshSystemCursor()
                                onEnabledChanged: drawingArea.refreshSystemCursor()
                                onCursorShapeChanged: drawingArea.refreshSystemCursor()
                                onClicked: function(mouse) {
                                    workspace.forceActiveFocus()
                                    const x = Math.floor(mouse.x / zoom), y = Math.floor(mouse.y / zoom)
                                    const subtract = mouse.button === Qt.RightButton
                                    if (surfaceText.checked) {
                                        if (subtract) surfaceText.checked = false
                                        else aiImages.applySurfaceText(x, y, surfaceMode.followRelief)
                                    } else if (surfaceProtect.checked)
                                        aiImages.protectSurfaceObject(x, y, subtract)
                                    else
                                        aiImages.pickSurface(x, y, surfaceMode.followRelief, subtract)
                                }
                            }
                            MouseArea {
                                id: curvePickerArea
                                objectName: "curvePickerArea"
                                property real pointerX: 0
                                property real pointerY: 0
                                anchors.fill: parent
                                z: 6
                                enabled: (window.curvePickerMode.length > 0 || window.colorPickerMode.length > 0) && layerPropertiesDialog.opened
                                hoverEnabled: enabled
                                cursorShape: Qt.BlankCursor
                                onContainsMouseChanged: drawingArea.refreshSystemCursor()
                                onEnabledChanged: drawingArea.refreshSystemCursor()
                                onPositionChanged: function(mouse) {
                                    pointerX = mouse.x
                                    pointerY = mouse.y
                                    window.updateInformationPointer(mouse.x / zoom, mouse.y / zoom)
                                }
                                onClicked: function(mouse) {
                                    const documentX = Math.floor(mouse.x/zoom)
                                    const documentY = Math.floor(mouse.y/zoom)
                                    if (window.colorPickerMode === "whiteBalance")
                                        colorEditorControl.applyWhiteBalance(editor.sampleCompositeColor(documentX,documentY))
                                    else if (window.curvePickerMode === "color")
                                        curvesEditorControl.addColorSample(
                                            editor.sampleCompositeColor(documentX,documentY))
                                    else
                                        editor.sampleCurvePoint(window.curvePickerMode,
                                                                documentX,documentY)
                                }
                            }
                            Canvas {
                                id: cloneSourceMarker
                                objectName: "cloneSourceMarker"
                                width: 21; height: 21; z: 5; enabled: false
                                visible: drawingArea.containsMouse && drawingArea.pressed
                                         && ((editor.tool === "cloneStamp" && editor.cloneSourceValid)
                                             || (editor.tool === "healing" && editor.healingSourceValid))
                                         && !window.stampSourcePicking
                                x: drawingArea.pointerX + (editor.tool === "healing" ? editor.healingOffset.x : editor.cloneOffset.x) * zoom - width / 2
                                y: drawingArea.pointerY + (editor.tool === "healing" ? editor.healingOffset.y : editor.cloneOffset.y) * zoom - height / 2
                                onPaint: {
                                    const c = getContext("2d")
                                    c.reset(); c.clearRect(0, 0, width, height)
                                    c.beginPath(); c.moveTo(10, 2); c.lineTo(10, 18)
                                    c.moveTo(2, 10); c.lineTo(18, 10)
                                    c.lineWidth = 3; c.strokeStyle = "#111111"; c.stroke()
                                    c.lineWidth = 1; c.strokeStyle = "#ffffff"; c.stroke()
                                }
                            }
                            BrushCursor {
                                id: brushCursor
                                objectName: "brushCursor"
                                viewportItem: viewport
                                zoom: window.zoom
                                pointerX: drawingArea.pointerX
                                pointerY: drawingArea.pointerY
                                diameter: editor.brushSize*zoom
                                roundness: editor.brushRoundness
                                angle: editor.brushAngle
                                selectionSign: editor.tool === "quickSelection" ? (editor.selectionMode === 2 ? -1 : 1) : 0
                                visible: drawingArea.containsMouse && !toolInput.precise && !window.temporaryPickerActive && !window.temporaryMoveActive && !window.spacePressed && !window.stampToolActive && editor.tool !== "remove" && editor.tool !== "historyBrush" && editor.tool !== "artHistoryBrush" && editor.tool !== "smudge" && editor.tool !== "healing" && editor.tool !== "spotHealing" && editor.tool !== "colorReplacement" && editor.tool !== "mixerBrush" && (window.paintToolActive || editor.tool === "quickSelection")
                                z: 5
                            }
                        }
                    }
                    MouseArea {
                        id: zoomToolArea
                        objectName: "zoomToolArea"
                        anchors.fill: viewport
                        z: 22
                        enabled: ((editor.tool === "zoomTool" && !aiImages.surfacePicking && !model3dControls.enabled) || (window.spacePressed && (window.primaryPressed || window.stampSourcePicking))) && !window.repositioningGesture
                        hoverEnabled: enabled
                        preventStealing: true
                        cursorShape: Qt.CrossCursor
                        property real pressX: 0
                        property real pressY: 0
                        property real initialZoom: 1
                        property bool dragged: false
                        property bool zoomOut: false
                        onPressed: function(mouse) {
                            workspace.forceActiveFocus()
                            pressX=mouse.x;pressY=mouse.y;initialZoom=window.zoom;dragged=false
                            zoomOut=Boolean(mouse.modifiers & Qt.AltModifier)
                        }
                        onPositionChanged: function(mouse) {
                            if(!pressed) return
                            const delta=mouse.x-pressX
                            if(Math.abs(delta)<3 && !dragged) return
                            dragged=true
                            const factor=Math.exp((zoomOut?-delta:delta)/160)
                            window.zoomAt(initialZoom*factor,pressX,pressY)
                        }
                        onReleased: function(mouse) {
                            if(!dragged) window.zoomAt(window.zoom*(zoomOut?0.8:1.25),mouse.x,mouse.y)
                        }
                    }
                    MouseArea {
                        id: rotateToolArea
                        objectName: "rotateToolArea"
                        anchors.fill: viewport
                        z: 22
                        enabled: editor.tool === "rotateView" && !aiImages.surfacePicking && !window.spacePressed && !model3dControls.enabled
                        hoverEnabled: enabled
                        preventStealing: true
                        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                        property real startPointerAngle: 0
                        property real startCanvasRotation: 0
                        function pointerAngle(x,y) {
                            const center=artboard.mapToItem(rotateToolArea,artboard.width/2,artboard.height/2)
                            return Math.atan2(y-center.y,x-center.x)*180/Math.PI
                        }
                        onPressed: function(mouse) {
                            workspace.forceActiveFocus()
                            startPointerAngle=pointerAngle(mouse.x,mouse.y)
                            startCanvasRotation=window.canvasRotation
                        }
                        onPositionChanged: function(mouse) {
                            if(pressed) window.canvasRotation=startCanvasRotation
                                    + pointerAngle(mouse.x,mouse.y)-startPointerAngle
                        }
                        onDoubleClicked: window.canvasRotation=0
                    }
                    MouseArea {
                        id: panArea
                        objectName: "panArea"
                        anchors.fill: viewport
                        z: 21
                        enabled: portraitPanel.visible || (window.spacePressed && !window.primaryPressed && !window.stampSourcePicking && !window.repositioningGesture) || (editor.tool==="hand" && !aiImages.surfacePicking && !model3dControls.enabled)
                        hoverEnabled: enabled
                        preventStealing: true
                        cursorShape: pressed ? Qt.ClosedHandCursor : portraitPanel.visible ? Qt.OpenHandCursor : window.canvasCursorShape
                        property real pressX: 0
                        property real pressY: 0
                        property real initialContentX: 0
                        property real initialContentY: 0
                        onPressed: function(mouse) {
                            workspace.forceActiveFocus()
                            pressX=mouse.x;pressY=mouse.y
                            initialContentX=viewport.contentX;initialContentY=viewport.contentY
                        }
                        onPositionChanged: function(mouse) {
                            if(!pressed) return
                            viewport.contentX=clampScroll(initialContentX-(mouse.x-pressX),viewport.contentWidth-viewport.width)
                            viewport.contentY=clampScroll(initialContentY-(mouse.y-pressY),viewport.contentHeight-viewport.height)
                        }
                    }
                    TransformOverlay {
                        anchors.fill: viewport
                        z: 29
                        document: editor
                        artboard: artboard
                        zoom: window.zoom
                        angle: window.canvasRotation
                        scroll: Qt.point(viewport.contentX, viewport.contentY)
                        panning: window.spacePressed
                        onFocusRequested: workspace.forceActiveFocus()
                    }
                    DocumentImageDropArea {
                        objectName: "documentImageDropArea"
                        anchors.fill: viewport
                        z: 30
                        document: editor
                        enabled: !window.blockingModalOpen && !editor.transformActive
                        documentManager: documents
                        onFilesDropped: function(files) { window.openDroppedDocuments(files) }
                    }
                }
                Rectangle {
                    Layout.fillWidth: true; visible: editor.tool === "text" || window.cropToolActive; implicitHeight: 40; color: Studio.panel
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 15; anchors.rightMargin: 15
                        Label { text: editor.tool==="text" ? qsTr("Texte") : window.cropToolActive ? qsTr("Tracez le cadre, ajustez les poignées ; Entrée pour recadrer, Échap pour annuler") : ""; color: "#8e9aa7" }
                        Label {
                            visible: editor.tool==="text";Layout.fillWidth:true;color:"#bec8d2"
                            text: editor.textEditing ? qsTr("Saisie sur l’image · ⌘/Ctrl Entrée : valider · Échap : annuler") : qsTr("Cliquez pour écrire ; glissez pour créer un bloc de paragraphe")
                            elide:Text.ElideRight
                        }
                        Button {
                            id: typographyButton
                            objectName: "textTypographyButton"
                            visible: editor.tool === "text"
                            enabled: editor.textEditing || editor.selectedTextEditable
                            text: qsTr("Caractère / Paragraphe…")
                            onClicked: {
                                if (editor.textEditing) textTypography.open()
                                else window.openActiveLayerProperties()
                            }
                        }
                        Button {visible:editor.textEditing;text:qsTr("Annuler");onClicked:editor.finishTextEdit(true)}
                        Button {visible:editor.textEditing;text:qsTr("Valider");onClicked:{canvasTextEditor.sync();editor.finishTextEdit()}}
                        Item { Layout.fillWidth: true; visible: editor.tool!=="text" }

                    }
                }
            }
                Rectangle {
                    objectName: "peerPane"
                    visible: window.sideBySide; clip: true
                    x: window.editorOnRight ? 0 : documentArea.paneWidth + 1
                    width: Math.max(0, documentArea.width - documentArea.paneWidth - 1); height: parent.height
                    color: Studio.canvas
                    Label {
                        width: parent.width; height: 26; leftPadding: 10
                        verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
                        text: window.peerDocument ? window.peerDocument.name : ""
                        color: Studio.secondary; background: Rectangle { color: Studio.panel }
                    }
                    Item {
                        id: peerViewport
                        anchors.fill: parent; anchors.topMargin: 50; anchors.leftMargin: 24; clip: true
                        Image {
                            id: peerImage
                            objectName: "peerImage"
                            readonly property var doc: window.peerDocument
                            readonly property var view: window.viewsLinked && doc
                                ? window.correspondingView(window.currentDocumentView(), doc, window.peerView?.rotation || 0)
                                : window.peerView
                            readonly property real scaleFactor: !doc ? 0 : view ? view.zoom
                                : Math.max(0.02, Math.min(1, (parent.width-110)/Math.max(1,doc.width),
                                                             (parent.height-110)/Math.max(1,doc.height)))
                            width: doc ? doc.width * scaleFactor : 0
                            height: doc ? doc.height * scaleFactor : 0
                            x: parent.width / 2 - (view ? view.x : width / 2)
                            y: parent.height / 2 - (view ? view.y : height / 2)
                            rotation: view ? view.rotation : 0
                            // Keep the same pixels during small wheel-zoom steps.
                            readonly property real previewScale: Math.min(1, Math.pow(2,
                                Math.ceil(Math.log2(Math.max(0.02, scaleFactor * Screen.devicePixelRatio)))))
                            sourceSize.width: Math.max(1, Math.min(4096, Math.ceil((doc?.width || 1) * previewScale)))
                            sourceSize.height: Math.max(1, Math.min(4096, Math.ceil((doc?.height || 1) * previewScale)))
                            cache: false
                            source: doc ? "image://layers/"+doc.documentId+"/composite/"+doc.revision : ""
                        }
                    }
                    MouseArea {
                        id: peerNavigation
                        anchors.fill: parent
                        property point pressPoint
                        property var pressView: null
                        property bool dragged: false
                        cursorShape: pressed && dragged ? Qt.ClosedHandCursor : Qt.PointingHandCursor
                        onPressed: function(mouse) {
                            dragged = false
                            pressPoint = Qt.point(mouse.x, mouse.y)
                            pressView = window.viewsLinked && mouse.y >= peerViewport.y ? peerImage.view : null
                        }
                        onPositionChanged: function(mouse) {
                            if (!pressed || !pressView) return
                            const dx = mouse.x - pressPoint.x, dy = mouse.y - pressPoint.y
                            if (!dragged && Math.hypot(dx, dy) < Qt.styleHints.startDragDistance) return
                            dragged = true
                            window.navigateFromPeer(pressView.zoom, pressView.x - dx, pressView.y - dy)
                        }
                        onReleased: pressView = null
                        onCanceled: { pressView = null; dragged = false }
                        onClicked: { if (!dragged) window.activateDocument(window.peerId); dragged = false }
                        onWheel: function(wheel) {
                            const view = peerImage.view
                            if (!window.viewsLinked || !view || wheel.y < peerViewport.y) {
                                wheel.accepted = false
                                return
                            }
                            const dx = wheel.pixelDelta.x || wheel.angleDelta.x / 2
                            const dy = wheel.pixelDelta.y || wheel.angleDelta.y / 2
                            if (wheel.modifiers & (Qt.ControlModifier | Qt.MetaModifier)) {
                                const steps = wheel.angleDelta.y ? wheel.angleDelta.y / 120 : dy / 40
                                const scale = Math.max(0.02, Math.min(4, view.zoom * Math.pow(1.15, steps)))
                                const p = peerViewport.mapFromItem(peerNavigation, wheel.x, wheel.y)
                                const x = p.x - peerViewport.width / 2, y = p.y - peerViewport.height / 2
                                window.navigateFromPeer(scale, (view.x + x) * scale / view.zoom - x,
                                                        (view.y + y) * scale / view.zoom - y)
                            } else if (wheel.modifiers & Qt.ShiftModifier) {
                                window.navigateFromPeer(view.zoom, view.x - (dy || dx), view.y)
                            } else {
                                window.navigateFromPeer(view.zoom, view.x - dx, view.y - dy)
                            }
                            wheel.accepted = true
                        }
                    }
                }
            }
            Rectangle { width: 1; Layout.fillHeight: true; color: Studio.field }
            Rectangle {
                id: dockArea
                objectName: "rightPanelDock"
                enabled: window.hasDocument
                visible: !window.panelsTemporarilyHidden
                Layout.preferredWidth: window.dockWidth
                Layout.minimumWidth: 230
                Layout.maximumWidth: 760
                Layout.fillHeight: true
                color: Studio.rail

                MouseArea {
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: 7
                    z: 20
                    cursorShape: Qt.SizeHorCursor
                    property real pressX: 0
                    property real initialWidth: 0
                    onPressed: function(mouse) {
                        pressX = mapToGlobal(mouse.x, mouse.y).x
                        initialWidth = window.dockWidth
                    }
                    onPositionChanged: function(mouse) {
                        if (!pressed) return
                        const globalX = mapToGlobal(mouse.x, mouse.y).x
                        window.dockWidth = Math.max(230, Math.min(760, initialWidth + pressX - globalX))
                    }
                }

                Model3DPanel {
                    id: model3dPanel
                    anchors.top: parent.top
                    anchors.left: parent.left
                    anchors.leftMargin: 7
                    anchors.right: parent.right
                    height: visible ? Math.min(300, parent.height * 0.57) : 0
                    visible: window.model3dPropertiesShown && hasModel
                    document: editor
                    layerInfo: window.activeInfo
                    onCloseRequested: {
                        window.model3dPropertiesShown = false
                        workspace.forceActiveFocus()
                    }
                }

                ColumnLayout {
                    id: portraitTools
                    objectName: "portraitTools"
                    anchors.top: model3dPanel.bottom
                    anchors.left: parent.left
                    anchors.leftMargin: 7
                    anchors.right: parent.right
                    height: visible ? implicitHeight : 0
                    visible: workspaceSettings.portraitWorkspace
                    enabled: !window.blockingModalOpen && !editor.pixelEditBusy
                    spacing: 2
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Repeater {
                            model: [{group: "healing", tool: "spotHealing"}, {group: "healing", tool: "healing"},
                                    {group: "stamp", tool: "cloneStamp"}, {group: "dodge", tool: "dodge"},
                                    {group: "dodge", tool: "burn"}]
                            delegate: IconButton {
                                required property var modelData
                                Layout.fillWidth: true
                                toolName: modelData.tool
                                hint: window.toolData(toolName).label
                                selected: editor.tool === toolName
                                onClicked: window.activateGroupTool(modelData.group, toolName)
                            }
                        }
                    }
                    Button { Layout.fillWidth: true; action: portraitRetouchAction }
                    Button {
                        Layout.fillWidth: true
                        text: qsTr("Séparation de fréquences…")
                        onClicked: window.createFrequencySeparation()
                    }
                }

                Flickable {
                    id: dockScroll
                    anchors.top: portraitTools.bottom
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.leftMargin: 7
                    clip: true
                    contentWidth: width
                    contentHeight: dockGrid.implicitHeight
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    GridLayout {
                    id: dockGrid
                    width: dockScroll.width
                    columns: 2
                    columnSpacing: 4
                    rowSpacing: 4

                    DockablePanel {
                        id: histogramDock
                        objectName: "histogramDockPanel"
                        panelId: "histogram"
                        applicationClosing: window.allowClose || !window.visible
                        title: qsTr("Histogramme")
                        panelShown: window.dockPanelVisible(panelId)
                        temporarilyHidden: window.panelsTemporarilyHidden
                        dockedHeight: 142
                        minimumContentHeight: 70
                        property int dockColumn: window.dockPanelColumn(panelId)
                        groupTabs: window.dockGroupTabs(panelId)
                        activeGroupPanel: window.activeDockPanel(panelId)
                        dropIndicator: window.dockDropPanelId === panelId ? window.dockDropZone : ""
                        Layout.column: dockColumn
                        Layout.row: window.dockPanelRow(panelId)
                        Layout.fillWidth: true
                        Layout.preferredHeight: implicitHeight
                        onGroupTabSelected: function(id) { window.selectDockPanel(id) }
                        onUngroupRequested: function(id) { window.ungroupDockPanel(id) }
                        onDropRequested: function(gx, gy, dx, dy) { window.handleDockDrop(panelId, gx, gy, dx, dy) }
                        onDragUpdated: function(gx, gy) { window.updateDockDropIndicator(panelId, gx, gy) }
                        onDragFinished: window.clearDockDropIndicator()
                        onFloatingChangedByUser: function(isFloating) { if (isFloating) window.ungroupDockPanel(panelId) }
                        onLayoutChanged: window.scheduleWorkspaceSave()
                        contentComponent: Component { Rectangle {
                            anchors.fill: parent
                            color: "#181e25"; radius: 5
                            property var histogramData: (editor.revision, editor.colorHistogram())
                            HistogramChart {
                                id: histogramCanvas
                                objectName: "colorHistogramCanvas"
                                anchors.fill: parent; anchors.margins: 8
                                histogramData: parent.histogramData
                            }
                        } }
                    }

                    DockablePanel {
                        id: navigatorDock
                        objectName: "navigatorDockPanel"
                        panelId: "navigator"
                        applicationClosing: window.allowClose || !window.visible
                        title: qsTr("Navigateur")
                        panelShown: window.dockPanelVisible(panelId)
                        temporarilyHidden: window.panelsTemporarilyHidden
                        dockedHeight: 155
                        minimumContentHeight: 80
                        property int dockColumn: window.dockPanelColumn(panelId)
                        groupTabs: window.dockGroupTabs(panelId)
                        activeGroupPanel: window.activeDockPanel(panelId)
                        dropIndicator: window.dockDropPanelId === panelId ? window.dockDropZone : ""
                        Layout.column: dockColumn
                        Layout.row: window.dockPanelRow(panelId)
                        Layout.fillWidth: true
                        Layout.preferredHeight: implicitHeight
                        onGroupTabSelected: function(id) { window.selectDockPanel(id) }
                        onUngroupRequested: function(id) { window.ungroupDockPanel(id) }
                        onDropRequested: function(gx, gy, dx, dy) { window.handleDockDrop(panelId, gx, gy, dx, dy) }
                        onDragUpdated: function(gx, gy) { window.updateDockDropIndicator(panelId, gx, gy) }
                        onDragFinished: window.clearDockDropIndicator()
                        onFloatingChangedByUser: function(isFloating) { if (isFloating) window.ungroupDockPanel(panelId) }
                        onLayoutChanged: window.scheduleWorkspaceSave()
                        contentComponent: Component { ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 7
                            spacing: 4
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            color: "#181e25"; radius: 5
                            Image {
                                anchors.fill: parent; anchors.margins: 8
                                source: "image://layers/"+editor.documentId+"/composite/"+editor.revision
                                sourceSize.width: 240; sourceSize.height: 105
                                fillMode: Image.PreserveAspectFit; cache: false
                            }
                        }
                    RowLayout {
                        visible: window.height >= 800 && !window.inspectorCollapsed
                        Layout.fillWidth: true
                        Label { visible: window.hasDocument; text: editor.width+" × "+editor.height+" px"; color: "#9ba7b5"; font.pixelSize: 11 }
                        Item { Layout.fillWidth: true }
                        Label { text: qsTr("sRGB"); color: "#74828e"; font.pixelSize: 10 }
                    }
                        } }
                    }

                    DockablePanel {
                        id: colorDock
                        objectName: "colorDockPanel"
                        panelId: "color"
                        applicationClosing: window.allowClose || !window.visible
                        title: qsTr("Couleur")
                        panelShown: window.dockPanelVisible(panelId)
                        temporarilyHidden: window.panelsTemporarilyHidden
                        dockedHeight: 118
                        minimumContentHeight: 65
                        property int dockColumn: window.dockPanelColumn(panelId)
                        groupTabs: window.dockGroupTabs(panelId)
                        activeGroupPanel: window.activeDockPanel(panelId)
                        dropIndicator: window.dockDropPanelId === panelId ? window.dockDropZone : ""
                        Layout.column: dockColumn
                        Layout.row: window.dockPanelRow(panelId)
                        Layout.fillWidth: true
                        Layout.preferredHeight: implicitHeight
                        onGroupTabSelected: function(id) { window.selectDockPanel(id) }
                        onUngroupRequested: function(id) { window.ungroupDockPanel(id) }
                        onDropRequested: function(gx, gy, dx, dy) { window.handleDockDrop(panelId, gx, gy, dx, dy) }
                        onDragUpdated: function(gx, gy) { window.updateDockDropIndicator(panelId, gx, gy) }
                        onDragFinished: window.clearDockDropIndicator()
                        onFloatingChangedByUser: function(isFloating) { if (isFloating) window.ungroupDockPanel(panelId) }
                        onLayoutChanged: window.scheduleWorkspaceSave()
                        contentComponent: Component { ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 7
                            spacing: 5
                    RowLayout {
                        Layout.fillWidth: true
                        Rectangle {
                            width: 35; height: 33; radius: 5; color: editor.color; border.color: "#899b96"
                            MouseArea { anchors.fill: parent; onClicked: { changingSecondary=false; colorDialog.selectedColor=editor.color; colorDialog.open() } }
                        }
                        TextField {
                            id: hexField; Layout.fillWidth: true; text: editor.color.toString().toUpperCase()
                            maximumLength: 9; selectByMouse: true
                            validator: RegularExpressionValidator { regularExpression: /#[0-9a-fA-F]{6}([0-9a-fA-F]{2})?/ }
                            onEditingFinished: if(acceptableInput) editor.color=text
                        }
                        IconButton { glyph: "⇄"; hint: qsTr("Échanger les couleurs"); onClicked: editor.swapColors() }
                    }
                    Row {
                        spacing: 7
                        Repeater {
                            model: ["#f0f0e6","#b1f5cb","#ffdca3","#edafa1","#bdabdc","#87b9d0","#243644","#14191f"]
                            delegate: Rectangle {
                                required property string modelData
                                width: 25; height: 21; radius: 4; color: modelData
                                border.width: editor.color.toString()===modelData?2:0; border.color: "#ffffff"
                                MouseArea { anchors.fill: parent; onClicked: editor.color=parent.modelData }
                            }
                        }
                    }
                        } }
                    }

                    DockablePanel {
                        id: layersDock
                        objectName: "layersDockPanel"
                        panelId: "layers"
                        applicationClosing: window.allowClose || !window.visible
                        title: qsTr("Calques")
                        panelShown: window.dockPanelVisible(panelId)
                        temporarilyHidden: window.panelsTemporarilyHidden
                        dockedHeight: 316
                        minimumContentHeight: 170
                        property int dockColumn: window.dockPanelColumn(panelId)
                        groupTabs: window.dockGroupTabs(panelId)
                        activeGroupPanel: window.activeDockPanel(panelId)
                        dropIndicator: window.dockDropPanelId === panelId ? window.dockDropZone : ""
                        Layout.column: dockColumn
                        Layout.row: window.dockPanelRow(panelId)
                        Layout.fillWidth: true
                        Layout.minimumHeight: floating || collapsed ? implicitHeight : 210
                        Layout.preferredHeight: implicitHeight
                        onGroupTabSelected: function(id) { window.selectDockPanel(id) }
                        onUngroupRequested: function(id) { window.ungroupDockPanel(id) }
                        onDropRequested: function(gx, gy, dx, dy) { window.handleDockDrop(panelId, gx, gy, dx, dy) }
                        onDragUpdated: function(gx, gy) { window.updateDockDropIndicator(panelId, gx, gy) }
                        onDragFinished: window.clearDockDropIndicator()
                        onFloatingChangedByUser: function(isFloating) { if (isFloating) window.ungroupDockPanel(panelId) }
                        onLayoutChanged: window.scheduleWorkspaceSave()
                        contentComponent: Component { ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 7
                            spacing: 5
                    RowLayout {
                        Layout.fillWidth: true
                        ComboBox {
                            id: layerBlendMode
                            Accessible.name: qsTr("Mode de fusion"); Layout.minimumWidth: 60; implicitHeight: 32
                            objectName: "layerBlendMode"
                            property bool previewActive: false
                            Layout.fillWidth: true
                            enabled: activeInfo.kind!=="group"
                            model: window.blendModeNames
                            currentIndex: window.activeInfo.blend
                            popup.onOpened: {
                                previewActive = true
                                editor.beginLayerPreview()
                            }
                            onHighlightedIndexChanged: {
                                if(previewActive && popup.visible && highlightedIndex>=0)
                                    editor.previewLayerBlend(editor.activeLayer,highlightedIndex)
                            }
                            onActivated: {
                                editor.previewLayerBlend(editor.activeLayer,currentIndex)
                                editor.finishLayerPreview(qsTr("Mode de fusion"))
                                previewActive = false
                            }
                            popup.onClosed: {
                                if(previewActive) editor.cancelLayerPreview()
                                previewActive = false
                            }
                        }
                        IconButton { toolName: activeInfo.locked ? "locked" : "unlocked"; implicitWidth: 32; selected: activeInfo.locked; hint: qsTr("Verrouiller / déverrouiller"); onClicked: editor.setLayerLocked(editor.activeLayer,!activeInfo.locked) }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label { text: qsTr("Opacité"); color: Studio.muted; font.pixelSize: 11 }
                        DarkSlider {
                            id: layerOpacity; Accessible.name: qsTr("Opacité du calque"); Layout.fillWidth: true; Layout.minimumWidth: 30; from: 0; to: 1; stepSize: 0.01
                            objectName: "layerOpacitySlider"
                            onMoved: {
                                if (pressed) editor.previewLayerOpacity(editor.activeLayer, value)
                                else editor.setLayerOpacity(editor.activeLayer, value)
                            }
                            enabled: !activeInfo.locked
                            value: window.activeInfo.opacity
                            onPressedChanged: {
                                if (pressed) editor.beginLayerPreview()
                                else {
                                    editor.previewLayerOpacity(editor.activeLayer, value)
                                    editor.finishLayerPreview(qsTr("Opacité du calque"))
                                }
                            }
                        }
                        Label { text: Math.round(layerOpacity.value*100)+" %"; color: Studio.secondary; font.pixelSize: 11; Layout.preferredWidth: 38 }
                    }
                    ListView {
                        id: layerList
                        objectName: "layerListView"
                        reuseItems: true
                        Layout.fillWidth: true; Layout.fillHeight: true; Layout.minimumHeight: 100
                        clip: true; spacing: 5; model: layerRows
                        readonly property var layerRows: editor.layers
                        readonly property bool clippingEnabled: !window.modalOpen && !editor.pixelEditBusy && !editor.rawLoading

                        function toggleEye(row, isolate) {
                            const offset = contentY - originY
                            if (isolate)
                                editor.toggleLayerIsolation(row.layerIndex)
                            else
                                editor.setLayerVisible(row.layerIndex, !row.visible)
                            // Updating editor.layers resets the delegate model. Finish its
                            // pending layout before restoring the position of the clicked row.
                            forceLayout()
                            contentY = originY + window.clampScroll(offset, contentHeight - height)
                        }

                        function clippingTargetAt(scenePosition) {
                            // contentY can change while ListView is replacing its delegate model.
                            const rows = layerRows
                            const position = mapFromItem(null, scenePosition)
                            const x = position.x + contentX
                            const y = position.y + contentY
                            if (indexAt(x, y) !== -1)
                                return null
                            const above = indexAt(x, y - spacing)
                            const below = indexAt(x, y + spacing)
                            if (above < 0 || below !== above + 1 || below >= rows.length)
                                return null
                            const upper = rows[above]
                            const lower = rows[below]
                            const adjacent = upper.layerIndex === lower.layerIndex + 1 &&
                                             upper.groupId === lower.groupId && lower.kind !== "group"
                            return upper.kind !== "group" && (upper.clippingMask || adjacent) ? upper : null
                        }

                        ScrollBar.vertical: ScrollBar {}
                        ToolInput {
                            id: clippingInput
                            modifiersOnly: true
                            enabled: Qt.application.state === Qt.ApplicationActive
                        }
                        HoverHandler {
                            id: clippingHover
                        }
                        MouseArea {
                            parent: layerList
                            anchors.fill: parent
                            z: 1
                            acceptedButtons: Qt.NoButton
                            cursorShape: clippingHover.hovered && layerList.clippingEnabled &&
                                         clippingInput.modifiers === Qt.AltModifier &&
                                         layerList.clippingTargetAt(clippingHover.point.scenePosition)
                                         ? Qt.PointingHandCursor : undefined
                        }
                        TapHandler {
                            acceptedButtons: Qt.LeftButton
                            acceptedModifiers: Qt.AltModifier
                            enabled: layerList.clippingEnabled
                            onTapped: function(eventPoint) {
                                const target = layerList.clippingTargetAt(eventPoint.scenePosition)
                                if (target)
                                    editor.setLayerClippingMask(target.layerIndex, !target.clippingMask)
                            }
                        }
                        LayerImageDropArea {
                            objectName: "layerImageDropArea"
                            parent: layerList
                            anchors.fill: parent
                            z: 20
                            document: editor
                            listView: layerList
                            onFilesDropped: function(files, insertion) { window.requestPhotoImport(files, "layers", insertion) }
                            enabled: !window.modalOpen && !editor.pixelEditBusy && !editor.rawLoading
                        }
                        delegate: Rectangle {
                            id: layerDelegate
                            objectName: "layerDelegate"
                            required property var modelData
                            readonly property var aiInfo: modelData.parameters._ai || ({})
                            width: layerList.width; height: 50; radius: 3
                            HoverHandler { id: rowHover }
                            color: modelData.layerIndex===editor.activeLayer ? Studio.selected : modelData.selected || rowHover.hovered ? Studio.hover : Studio.panel
                            border.width: modelData.selected ? 1 : 0; border.color: Studio.line
                            Rectangle { anchors.left: parent.left; anchors.top: parent.top; anchors.bottom: parent.bottom; width: 3; radius: 1; color: Studio.accent; visible: modelData.layerIndex===editor.activeLayer }
                            DropArea {
                                id: maskDropArea
                                anchors.fill: parent
                                z: 8
                                keys: ["photocrap-layer-mask"]
                                property bool validDrop: containsDrag && drag.source &&
                                                         drag.source.sourceLayerIndex !== modelData.layerIndex &&
                                                         !modelData.locked
                                onDropped: function(drop) {
                                    if (!validDrop)
                                        return
                                    editor.copyLayerMask(drop.source.sourceLayerIndex,
                                                         modelData.layerIndex)
                                    drop.acceptProposedAction()
                                }
                                Rectangle {
                                    anchors.fill: parent
                                    visible: maskDropArea.validDrop
                                    color: "#235f4438"
                                    border.width: 3
                                    border.color: "#c5f2cf"
                                    radius: 5
                                }
                            }
                            MouseArea {
                                anchors.fill: parent
                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                onClicked: function(mouse) {
                                    if(mouse.button===Qt.RightButton) {
                                        if(!modelData.selected) editor.selectLayer(modelData.layerIndex)
                                        window.openLayerContextMenu()
                                    } else {
                                        const toggle = Boolean(mouse.modifiers & (Qt.ControlModifier | Qt.MetaModifier))
                                        const range = Boolean(mouse.modifiers & Qt.ShiftModifier)
                                        if (toggle || range) editor.selectLayer(modelData.layerIndex, toggle, range)
                                        else window.activateLayerContent(modelData.layerIndex)
                                    }
                                }
                                onDoubleClicked: function(mouse) {
                                    if(mouse.button!==Qt.LeftButton) return
                                    if(modelData.kind==="text") {
                                        editor.editTextLayer(modelData.layerIndex)
                                        return
                                    }
                                    editor.selectLayer(modelData.layerIndex)
                                    if(window.canOpenLayerProperties(modelData)) window.openActiveLayerProperties()
                                    else { layerName.text=modelData.name; renameDialog.open() }
                                }
                            }
                            RowLayout {
                                anchors.fill: parent; anchors.margins: 6
                                anchors.leftMargin: 6 + Math.min(5, modelData.groupDepth || 0) * 18
                                spacing: 7
                                IconButton {
                                    visible: modelData.kind==="group"
                                    Layout.preferredWidth: visible ? 22 : 0
                                    glyph: modelData.groupCollapsed ? "▸" : "▾"
                                    hint: modelData.groupCollapsed ? qsTr("Déplier le groupe") : qsTr("Replier le groupe")
                                    onClicked: editor.toggleGroupCollapsed(modelData.layerIndex)
                                }
                                Item {
                                    Layout.preferredWidth: 24
                                    Layout.fillHeight: true
                                    activeFocusOnTab: true
                                    readonly property bool keyboardCommand: true
                                    Accessible.role: Accessible.CheckBox
                                    Accessible.name: qsTr("Visibilité : %1").arg(modelData.name)
                                    Accessible.checkable: true
                                    Accessible.checked: modelData.visible
                                    Accessible.onPressAction: layerList.toggleEye(modelData, false)
                                    Keys.onSpacePressed: layerList.toggleEye(modelData, false)
                                    Rectangle { anchors.centerIn: parent; width: 23; height: 25; radius: 3; visible: parent.activeFocus; color: "transparent"; border.width: 2; border.color: Studio.accent }
                                    ToolIcon { anchors.centerIn: parent; width: 19; height: 19; toolName: modelData.visible ? "eye" : "eyeOff"; iconColor: visibilityMouse.containsMouse ? Studio.ink : modelData.visible ? Studio.secondary : Studio.disabled }
                                    MouseArea {
                                        id: visibilityMouse
                                        objectName: "layerVisibilityMouse"
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        onClicked: function(mouse) {
                                            layerList.toggleEye(modelData, Boolean(mouse.modifiers & Qt.AltModifier))
                                        }
                                    }
                                    ToolTip.visible: visibilityMouse.containsMouse
                                    ToolTip.text: qsTr("Visibilité du calque — Alt-clic pour isoler")
                                    ToolTip.delay: 500
                                }
                                Label {
                                    visible: modelData.clippingMask
                                    Layout.preferredWidth: visible ? 14 : 0
                                    text: "↳"
                                    color: "#a7d7b5"
                                    font.pixelSize: 17
                                    font.bold: true
                                    horizontalAlignment: Text.AlignHCenter
                                }
                                Rectangle {
                                    Layout.leftMargin: modelData.clippingBase ? 32 : 0
                                    width: 42; height: 36; color: "#182027"; radius: 3; border.color: "#506159"
                                    Image { visible:modelData.kind!=="text"; anchors.fill: parent; anchors.margins: 2; source: "image://layers/"+editor.documentId+"/"+modelData.layerIndex+"/"+editor.thumbnailRevision; sourceSize.width: 80; sourceSize.height: 60; fillMode: Image.PreserveAspectFit; cache: false }
                                    Label {anchors.centerIn:parent;visible:modelData.kind==="text";text:"T";font.family:"serif";font.bold:true;font.pixelSize:27;color:"#dbe6ef"}
                                    MouseArea {
                                        objectName: "layerThumbnailMouse"
                                        onDoubleClicked: function(mouse) {
                                            if (mouse.button === Qt.LeftButton && modelData.kind === "text")
                                                editor.editTextLayer(modelData.layerIndex)
                                        }
                                        anchors.fill: parent
                                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                                        onClicked: function(mouse) {
                                            if(mouse.button === Qt.RightButton) {
                                                if(!modelData.selected) editor.selectLayer(modelData.layerIndex)
                                                window.openLayerContextMenu()
                                            } else window.activateLayerContent(modelData.layerIndex)
                                        }
                                    }
                                }
                                Rectangle {
                                    visible: modelData.hasVectorMask === true
                                    width: visible ? 34 : 0; height: 36; color: "#182027"; radius: 3
                                    border.width: modelData.editingVectorMask ? 2 : 1
                                    border.color: modelData.editingVectorMask ? "#c5f2cf" : "#69757f"
                                    Image { anchors.fill: parent; anchors.margins: 2; source: modelData.hasVectorMask ? "image://layers/"+editor.documentId+"/vectorMask/"+modelData.layerIndex+"/"+editor.thumbnailRevision : ""; sourceSize.width: 64; sourceSize.height: 64; fillMode: Image.PreserveAspectFit; cache: false }
                                    Label { anchors.centerIn: parent; visible: !modelData.vectorMaskEnabled; text: "×"; color: "#ef6b6b"; font.pixelSize: 28 }
                                    MouseArea {
                                        anchors.fill: parent; hoverEnabled: true
                                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                                        onClicked: function(mouse) {
                                            editor.activeLayer = modelData.layerIndex
                                            editor.editVectorMask()
                                            if (mouse.button === Qt.RightButton) vectorMaskMenu.popup()
                                            else if (mouse.modifiers & Qt.ShiftModifier) editor.setVectorMaskEnabled(!modelData.vectorMaskEnabled)
                                        }
                                        onDoubleClicked: window.openActiveLayerProperties()
                                        ToolTip.visible: containsMouse
                                        ToolTip.text: qsTr("Masque vectoriel · clic pour modifier le tracé ; double-clic pour ses propriétés")
                                    }
                                }
                                Rectangle {
                                    id: maskThumbnail
                                    visible: modelData.hasMask
                                    width: visible?34:0; height: 36; color: "#182027"; radius: 3
                                    border.width: modelData.editingMask?2:1; border.color: modelData.editingMask?"#c5f2cf":"#69757f"
                                    Image { anchors.fill: parent; anchors.margins: 2; source: modelData.hasMask?"image://layers/"+editor.documentId+"/mask/"+modelData.layerIndex+"/"+editor.thumbnailRevision:""; sourceSize.width: 64; sourceSize.height: 64; fillMode: Image.PreserveAspectFit; cache: false }
                                    Label { anchors.centerIn: parent; visible: !modelData.maskEnabled; text: qsTr("×"); color: "#ef6b6b"; font.pixelSize: 34; font.bold: true }
                                    MouseArea {
                                        id: maskDrag
                                        objectName: "maskThumbnailMouse"
                                        anchors.fill: parent
                                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                                        drag.target: pressedButtons & Qt.RightButton ? null : maskDragProxy
                                        drag.threshold: 6
                                        onClicked: function(mouse) {
                                            if(mouse.button === Qt.RightButton) {
                                                window.openMaskContextMenu(modelData.layerIndex)
                                                return
                                            }
                                            window.activateMaskThumbnail(modelData.layerIndex,
                                                                         mouse.modifiers)
                                        }
                                        onReleased: function(mouse) {
                                            if(mouse.button !== Qt.LeftButton) return
                                            maskDragProxy.Drag.drop()
                                            maskDragProxy.x = 0
                                            maskDragProxy.y = 0
                                        }
                                    }
                                    Item {
                                        id: maskDragProxy
                                        property int sourceLayerIndex: modelData.layerIndex
                                        x: 0; y: 0; width: maskThumbnail.width; height: maskThumbnail.height
                                        z: 20
                                        visible: Drag.active
                                        Drag.active: maskDrag.drag.active
                                        Drag.keys: ["photocrap-layer-mask"]
                                        Drag.source: maskDragProxy
                                        Drag.hotSpot.x: width / 2
                                        Drag.hotSpot.y: height / 2
                                        Drag.supportedActions: Qt.CopyAction
                                        Drag.proposedAction: Qt.CopyAction
                                        Rectangle {
                                            anchors.fill: parent
                                            color: "#263039"
                                            border.width: 2
                                            border.color: "#c5f2cf"
                                            radius: 3
                                            opacity: .94
                                            Image {
                                                anchors.fill: parent
                                                anchors.margins: 2
                                                source: "image://layers/"+editor.documentId+"/mask/" + modelData.layerIndex +
                                                        "/" + editor.thumbnailRevision
                                                fillMode: Image.PreserveAspectFit
                                                cache: false
                                            }
                                        }
                                    }
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true; spacing: 3
                                    Label {
                                        text: modelData.name; color: modelData.visible ? Studio.ink : Studio.muted; font.weight: modelData.layerIndex===editor.activeLayer ? Font.DemiBold : Font.Normal; elide: Text.ElideRight; Layout.fillWidth: true; font.pixelSize: 11
                                        HoverHandler { id: layerNameHover }
                                        ToolTip {
                                            id: aiLayerTip
                                            objectName: "aiLayerToolTip"
                                            visible: layerNameHover.hovered
                                            delay: 500
                                            width: Math.min(560, window.width - 60)
                                            text: modelData.name + (layerDelegate.aiInfo.provider ? "\n\n" + window.aiLayerDescription(layerDelegate.aiInfo) : "")
                                            contentItem: Text {
                                                text: aiLayerTip.text
                                                textFormat: Text.PlainText
                                                wrapMode: Text.WordWrap
                                                color: "#dbe1e8"
                                                font.pixelSize: 12
                                            }
                                        }
                                    }
                                    Label {
                                        text: (modelData.clippingMask ? qsTr("Écrêté · ") : "") +
                                              (modelData.locked?qsTr("Verrouillé"):modelData.kind==="group"?qsTr("Groupe de calques"):modelData.editingMask?qsTr("Masque actif"):layerDelegate.aiInfo.provider?qsTr("IA · %1 · Variante %2/%3").arg(layerDelegate.aiInfo.provider).arg(layerDelegate.aiInfo.variant || 1).arg(layerDelegate.aiInfo.variantCount || 1):modelData.kind==="adjustment"?qsTr("Calque de réglage"):modelData.kind==="text"?qsTr("Texte éditable"):modelData.kind==="shape"?qsTr("Forme vectorielle"):modelData.kind==="model3d"?qsTr("Modèle 3D"):modelData.kind.indexOf("frequency")===0?qsTr("Séparation dynamique"):qsTr("Calque de pixels"))
                                        color: modelData.clippingMask || modelData.editingMask ? Studio.accent : Studio.muted
                                        font.pixelSize: 10
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                    }
                                }
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true; spacing: 2
                        IconButton { objectName: "createLayerButton"; implicitWidth: 28; implicitHeight: 30; glyph: "+"; hint: qsTr("Nouveau calque ou réglage"); onClicked: createLayerMenu.popup() }
                        IconButton { implicitWidth: 28; implicitHeight: 30; glyph: "⧉"; hint: qsTr("Dupliquer le calque"); enabled: activeInfo.kind!=="group"; onClicked: editor.duplicateLayer() }
                        IconButton { implicitWidth: 28; implicitHeight: 30; glyph: "◐"; hint: activeInfo.hasMask?qsTr("Sélectionner le masque"):qsTr("Ajouter un masque de fusion"); enabled: !activeInfo.locked; onClicked: activeInfo.hasMask?editor.setEditingMask(true):editor.addLayerMask(true) }
                        IconButton { implicitWidth: 28; implicitHeight: 30; objectName: "layerPropertiesButton"; glyph: "ƒ"; hint: qsTr("Propriétés du calque"); enabled: window.canOpenLayerProperties(activeInfo); onClicked: window.openActiveLayerProperties() }
                        IconButton { implicitWidth: 28; implicitHeight: 30; glyph: "↑"; hint: qsTr("Monter le calque"); enabled: activeInfo.kind!=="group" && editor.activeLayer<editor.layers.length-1; onClicked: editor.moveLayer(1) }
                        IconButton { implicitWidth: 28; implicitHeight: 30; glyph: "↓"; hint: qsTr("Descendre le calque"); enabled: activeInfo.kind!=="group" && editor.activeLayer>0; onClicked: editor.moveLayer(-1) }
                        Item { Layout.fillWidth: true }
                        IconButton { implicitWidth: 28; implicitHeight: 30; glyph: "×"; hint: qsTr("Supprimer le calque"); enabled: editor.layers.length>1; onClicked: editor.removeLayer() }
                    }
                        } }
                    }

                    DockablePanel {
                        id: pathsDock
                        objectName: "pathsDockPanel"
                        panelId: "paths"
                        applicationClosing: window.allowClose || !window.visible
                        title: qsTr("Tracés")
                        panelShown: window.dockPanelVisible(panelId)
                        temporarilyHidden: window.panelsTemporarilyHidden
                        dockedHeight: 260
                        minimumContentHeight: 120
                        property int dockColumn: window.dockPanelColumn(panelId)
                        groupTabs: window.dockGroupTabs(panelId)
                        activeGroupPanel: window.activeDockPanel(panelId)
                        dropIndicator: window.dockDropPanelId === panelId ? window.dockDropZone : ""
                        Layout.column: dockColumn
                        Layout.row: window.dockPanelRow(panelId)
                        Layout.fillWidth: true
                        Layout.preferredHeight: implicitHeight
                        onGroupTabSelected: function(id) { window.selectDockPanel(id) }
                        onUngroupRequested: function(id) { window.ungroupDockPanel(id) }
                        onDropRequested: function(gx, gy, dx, dy) { window.handleDockDrop(panelId, gx, gy, dx, dy) }
                        onDragUpdated: function(gx, gy) { window.updateDockDropIndicator(panelId, gx, gy) }
                        onDragFinished: window.clearDockDropIndicator()
                        onFloatingChangedByUser: function(isFloating) { if (isFloating) window.ungroupDockPanel(panelId) }
                        onLayoutChanged: window.scheduleWorkspaceSave()
                        contentComponent: Component { PathsPanel {
                            document: editor
                            onEditingRequested: {
                                window.activateGroupTool("pathSelection","directSelection")
                                window.requestActivate()
                            }
                            keyboardModifiers: (window.shiftPressed ? Qt.ShiftModifier : 0) | (window.stampSourcePicking ? Qt.AltModifier : 0)
                            onEditCommitted: drawingArea.forceActiveFocus()
                            onModalStateChanged: function(open) { window.pathDialogOpen = open }
                        } }
                    }

                    DockablePanel {
                        id: channelsDock
                        objectName: "channelsDockPanel"
                        panelId: "channels"
                        applicationClosing: window.allowClose || !window.visible
                        title: qsTr("Couches")
                        panelShown: window.dockPanelVisible(panelId)
                        temporarilyHidden: window.panelsTemporarilyHidden
                        dockedHeight: 260
                        minimumContentHeight: 120
                        property int dockColumn: window.dockPanelColumn(panelId)
                        groupTabs: window.dockGroupTabs(panelId)
                        activeGroupPanel: window.activeDockPanel(panelId)
                        dropIndicator: window.dockDropPanelId === panelId ? window.dockDropZone : ""
                        Layout.column: dockColumn
                        Layout.row: window.dockPanelRow(panelId)
                        Layout.fillWidth: true
                        Layout.preferredHeight: implicitHeight
                        onGroupTabSelected: function(id) { window.selectDockPanel(id) }
                        onUngroupRequested: function(id) { window.ungroupDockPanel(id) }
                        onDropRequested: function(gx, gy, dx, dy) { window.handleDockDrop(panelId, gx, gy, dx, dy) }
                        onDragUpdated: function(gx, gy) { window.updateDockDropIndicator(panelId, gx, gy) }
                        onDragFinished: window.clearDockDropIndicator()
                        onFloatingChangedByUser: function(isFloating) { if (isFloating) window.ungroupDockPanel(panelId) }
                        onLayoutChanged: window.scheduleWorkspaceSave()
                        contentComponent: Component { ListView {
                            id: channelList
                            objectName: "channelList"
                            anchors.fill: parent
                            anchors.margins: 7
                            clip: true
                            spacing: 5
                            model: [
                                {name:qsTr("RVB"), description:qsTr("Couleur composite"), color:"#d9dde1"},
                                {name:qsTr("Rouge"), description:qsTr("Canal rouge"), color:"#d84b45"},
                                {name:qsTr("Vert"), description:qsTr("Canal vert"), color:"#42ad61"},
                                {name:qsTr("Bleu"), description:qsTr("Canal bleu"), color:"#4879d5"}
                            ]
                            ScrollBar.vertical: ScrollBar {}
                            delegate: Rectangle {
                                required property var modelData
                                required property int index
                                width: channelList.width; height: 54; radius: 5
                                color: editor.displayChannel === index ? "#35443e" : "#292f38"
                                border.width: editor.displayChannel === index ? 2 : 1
                                border.color: editor.displayChannel === index ? "#78a589" : "#3c4650"
                                RowLayout {
                                    anchors.fill: parent; anchors.margins: 7; spacing: 10
                                    Label {
                                        text: editor.displayChannel === index ? "◉" : "○"
                                        color: editor.displayChannel === index ? "#d8f1df" : "#87939e"
                                        font.pixelSize: 18
                                    }
                                    Rectangle {
                                        width: 38; height: 34; radius: 4; color: Studio.canvas
                                        border.width: 1; border.color: "#56616c"
                                        Rectangle {
                                            anchors.centerIn: parent; width: 23; height: 23; radius: index === 0 ? 12 : 4
                                            color: modelData.color
                                            border.width: 1; border.color: "#eef2f5"
                                        }
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true; spacing: 2
                                        Label { text: modelData.name; color: "#d6e0db"; font.pixelSize: 11 }
                                        Label { text: modelData.description; color: "#80928c"; font.pixelSize: 9 }
                                    }
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: editor.displayChannel = index
                                }
                            }
                        } }
                    }

                    DockablePanel {
                        id: informationDock
                        objectName: "informationDockPanel"
                        panelId: "information"
                        applicationClosing: window.allowClose || !window.visible
                        title: qsTr("Informations")
                        panelShown: window.dockPanelVisible(panelId)
                        temporarilyHidden: window.panelsTemporarilyHidden
                        dockedHeight: 300
                        minimumContentHeight: 110
                        property int dockColumn: window.dockPanelColumn(panelId)
                        groupTabs: window.dockGroupTabs(panelId)
                        activeGroupPanel: window.activeDockPanel(panelId)
                        dropIndicator: window.dockDropPanelId === panelId ? window.dockDropZone : ""
                        Layout.column: dockColumn
                        Layout.row: window.dockPanelRow(panelId)
                        Layout.fillWidth: true
                        Layout.preferredHeight: implicitHeight
                        onGroupTabSelected: function(id) { window.selectDockPanel(id) }
                        onUngroupRequested: function(id) { window.ungroupDockPanel(id) }
                        onDropRequested: function(gx, gy, dx, dy) { window.handleDockDrop(panelId, gx, gy, dx, dy) }
                        onDragUpdated: function(gx, gy) { window.updateDockDropIndicator(panelId, gx, gy) }
                        onDragFinished: window.clearDockDropIndicator()
                        onFloatingChangedByUser: function(isFloating) {
                            window.informationFloating = isFloating
                            if (isFloating) window.ungroupDockPanel(panelId)
                            window.scheduleWorkspaceSave()
                        }
                        hideOnClose: true
                        floatingHeight: 370
                        onHideRequested: window.setDockPanelVisible(panelId, false)
                        onLayoutChanged: window.scheduleWorkspaceSave()
                        contentComponent: Component { InformationPanel {
                            pointerPosition: window.informationPosition
                            pointerColor: window.informationColor
                            pointerValid: window.informationPointerValid
                            samples: window.colorSamples
                            rulerStart: window.rulerStart
                            rulerEnd: window.rulerEnd
                            rulerVisible: window.rulerVisible
                            selection: editor.selection
                            selectionVisible: editor.hasSelection
                            documentWidth: editor.width
                            documentHeight: editor.height
                        } }
                    }

                    DockablePanel {
                        id: historyDock
                        objectName: "historyDockPanel"
                        panelId: "history"
                        applicationClosing: window.allowClose || !window.visible
                        title: qsTr("Historique")
                        panelShown: window.dockPanelVisible(panelId)
                        temporarilyHidden: window.panelsTemporarilyHidden
                        dockedHeight: 132
                        minimumContentHeight: 55
                        property int dockColumn: window.dockPanelColumn(panelId)
                        groupTabs: window.dockGroupTabs(panelId)
                        activeGroupPanel: window.activeDockPanel(panelId)
                        dropIndicator: window.dockDropPanelId === panelId ? window.dockDropZone : ""
                        Layout.column: dockColumn
                        Layout.row: window.dockPanelRow(panelId)
                        Layout.fillWidth: true
                        Layout.preferredHeight: implicitHeight
                        onGroupTabSelected: function(id) { window.selectDockPanel(id) }
                        onUngroupRequested: function(id) { window.ungroupDockPanel(id) }
                        onDropRequested: function(gx, gy, dx, dy) { window.handleDockDrop(panelId, gx, gy, dx, dy) }
                        onDragUpdated: function(gx, gy) { window.updateDockDropIndicator(panelId, gx, gy) }
                        onDragFinished: window.clearDockDropIndicator()
                        onFloatingChangedByUser: function(isFloating) { if (isFloating) window.ungroupDockPanel(panelId) }
                        onLayoutChanged: window.scheduleWorkspaceSave()
                        contentComponent: Component { ListView {
                        objectName: "historyStateList"
                        anchors.fill: parent; anchors.margins: 7; clip: true
                        model: editor.history; currentIndex: editor.historyIndex
                        onCurrentIndexChanged: positionViewAtIndex(currentIndex,ListView.Contain)
                        ScrollBar.vertical: ScrollBar {}
                        delegate: Item {
                            required property string modelData
                            required property int index
                            width: ListView.view.width; height: 28
                            RowLayout {
                                anchors.fill: parent; spacing: 5
                                ToolButton {
                                    objectName: "historyBrushSource" + index
                                    implicitWidth: 28; implicitHeight: 28
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Utiliser cet état comme source de la forme d’historique")
                                    onClicked: editor.setHistoryBrushSource(index)
                                    background: Rectangle {
                                        radius: 4
                                        color: editor.historyBrushSourceIndex === index ? Studio.selected : parent.hovered ? Studio.hover : Studio.panel
                                        border.color: editor.historyBrushSourceIndex === index ? Studio.accent : Studio.line
                                    }
                                    contentItem: ToolIcon {
                                        toolName: "historyBrush"
                                        iconColor: editor.historyBrushSourceIndex === index ? Studio.accent : Studio.secondary
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: (index===editor.historyIndex?"●  ":"    ")+modelData
                                    color: index===editor.historyIndex?Studio.ink:index>editor.historyIndex?Studio.disabled:Studio.secondary
                                    font.pixelSize: 11; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
                                }
                            }
                        }
                    } }
                    }
                }
                }
            }
        }
        Rectangle {
            Layout.fillWidth: true; implicitHeight: 32; color: Studio.rail
            RowLayout {
                anchors.fill: parent; anchors.leftMargin: 12; anchors.rightMargin: 10; spacing: 8
                Label { text: window.relightPaintMode ? qsTranslate("Document", "Rééclairage") : window.toolName; color: Studio.ink; font.pixelSize: 11; font.weight: Font.DemiBold; Layout.maximumWidth: 160; elide: Text.ElideRight }
                Rectangle { width: 1; height: 14; color: Studio.line }
                Label { text: editor.denoiseRendering ? qsTr("Calcul du débruitage…") : window.status; color: Studio.muted; font.pixelSize: 11; Layout.fillWidth: true; Layout.minimumWidth: 0; elide: Text.ElideRight }
                ToolButton {
                    objectName: "updateAvailableButton"
                    visible: updates.state === AppUpdates.UpdateAvailable
                    text: qsTr("Version %1 disponible").arg(updates.latestVersion)
                    implicitHeight: 28
                    onClicked: updateDialog.open()
                }
                ToolButton {
                    objectName: "mcpActiveIndicator"
                    visible: mcpHost.enabled
                    text: qsTr("MCP actif")
                    implicitHeight: 28
                    ToolTip.visible: hovered
                    ToolTip.text: mcpHost.lastTool.length
                        ? qsTr("Dernière commande : %1").arg(mcpHost.lastTool)
                        : qsTr("Pilotage local par un assistant activé")
                    onClicked: { window.preferencesPage = 6; window.openPreferences() }
                }
                Label { visible: window.hasDocument; text: editor.width + " × " + editor.height + " px"; color: Studio.secondary; font.pixelSize: 11 }
                Label { visible: window.hasDocument; objectName: "documentDepthLabel"; text: qsTr("RVB") + " / " + editor.channelBits; color: Studio.muted; font.pixelSize: 11 }
                Rectangle { width: 1; height: 14; color: Studio.line }
                IconButton { glyph: "−"; implicitWidth: 28; implicitHeight: 28; hint: qsTr("Zoom arrière"); onClicked: setZoom(zoom/1.25) }
                IconButton { objectName: "actualSizeButton"; text: Math.round(zoom * 100) + " %"; implicitWidth: 54; implicitHeight: 28; hint: qsTr("Taille réelle (100 %)"); onClicked: setZoom(1) }
                IconButton { glyph: "+"; implicitWidth: 28; implicitHeight: 28; hint: qsTr("Zoom avant"); onClicked: setZoom(zoom*1.25) }
                IconButton { text: qsTr("Adapter"); implicitWidth: 60; implicitHeight: 28; hint: qsTr("Adapter à la fenêtre"); onClicked: fitCanvas() }
            }
        }
    }

    component LayerAdjustmentItem: DarkMenuItem {
        required property string adjustmentType
        onTriggered: window.addAdjustmentLayer(adjustmentType)
    }

    DarkMenu {
        id: createLayerMenu
        objectName: "createLayerMenu"
        DarkMenuItem { text: qsTr("Calque de pixels"); onTriggered: editor.addLayer() }
        DarkMenu {
            objectName: "createLayerImportMenu"
            title: qsTr("Importer…")
            DarkMenuItem {
                objectName: "importLayerMenuItem"
                text: qsTr("Image comme calque…")
                enabled: !editor.pixelEditBusy && !editor.rawLoading
                onTriggered: importLayerDialog.open()
            }
            DarkMenuItem { objectName: "importXmpMenuItem"; action: importXmpAction; text: qsTr("Réglages Adobe XMP…") }
            DarkMenuItem { objectName: "referenceLookMenuItem"; action: referenceLookAction; text: qsTr("Photo de référence…") }
        }
        Model3DMenu { objectName: "createLayerModel3DMenu" }
        DarkMenuItem { action: portraitRetouchAction }
        DarkMenuItem { text: qsTr("Séparation de fréquences…"); enabled: !editor.pixelEditBusy; onTriggered: window.createFrequencySeparation() }
        MenuSeparator {}
        LayerAdjustmentItem { adjustmentType: "solidColor"; text: qsTr("Couleur unie…") }
        DarkMenu {
            title: qsTr("Tons et éclairage")
            LayerAdjustmentItem { adjustmentType: "light"; text: qsTr("Lumière") }
            DarkMenuItem { property string adjustmentType: "relight"; action: relightAction }
            LayerAdjustmentItem { adjustmentType: "levels"; text: qsTr("Niveaux") }
            LayerAdjustmentItem { adjustmentType: "curves"; text: qsTr("Courbes") }
            LayerAdjustmentItem { adjustmentType: "exposure"; text: qsTr("Exposition") }
        }
        DarkMenu {
            title: qsTr("Colorimétrie")
            LayerAdjustmentItem { adjustmentType: "color"; text: qsTr("Couleur") }
            LayerAdjustmentItem { adjustmentType: "hueSaturation"; text: qsTr("Teinte / Saturation") }
            LayerAdjustmentItem { adjustmentType: "colorBalance"; text: qsTr("Balance des couleurs") }
            LayerAdjustmentItem { adjustmentType: "splitToning"; text: qsTr("Virage partiel") }
            LayerAdjustmentItem { adjustmentType: "blackWhite"; text: qsTr("Noir et blanc") }
            LayerAdjustmentItem { adjustmentType: "photoFilter"; text: qsTr("Filtre photo") }
            LayerAdjustmentItem { adjustmentType: "channelMixer"; text: qsTr("Mélangeur de couches") }
            LayerAdjustmentItem { adjustmentType: "colorLookup"; text: qsTr("Style colorimétrique (LUT)") }
            LayerAdjustmentItem { adjustmentType: "selectiveColor"; text: qsTr("Correction sélective") }
        }
        DarkMenu {
            objectName: "createLayerDetailMenu"
            title: qsTr("Détails et grain")
            LayerAdjustmentItem { adjustmentType: "texture"; text: qsTr("Texture") }
            LayerAdjustmentItem { adjustmentType: "clarityDehaze"; text: qsTr("Clarté / Correction du voile") }
            LayerAdjustmentItem { adjustmentType: "denoise"; text: qsTr("Réduction du bruit RVB") }
            LayerAdjustmentItem { adjustmentType: "grain"; text: qsTr("Grain") }
        }
        DarkMenu {
            title: qsTr("Effets graphiques")
            LayerAdjustmentItem { adjustmentType: "invert"; text: qsTr("Négatif") }
            LayerAdjustmentItem { adjustmentType: "posterize"; text: qsTr("Isohélie") }
            LayerAdjustmentItem { adjustmentType: "threshold"; text: qsTr("Seuil") }
            LayerAdjustmentItem { adjustmentType: "gradientMap"; text: qsTr("Transfert de dégradé") }
        }
        MenuSeparator {}
        DarkMenu {
            title: qsTr("Filtres")
            LayerAdjustmentItem { adjustmentType: "gaussianBlur"; text: qsTr("Flou gaussien…") }
            LayerAdjustmentItem { adjustmentType: "motionBlur"; text: qsTr("Flou directionnel…") }
            LayerAdjustmentItem { adjustmentType: "boxBlur"; text: qsTr("Flou de boîte…") }
            LayerAdjustmentItem { adjustmentType: "unsharpMask"; text: qsTr("Netteté optimisée…") }
            LayerAdjustmentItem { adjustmentType: "highPass"; text: qsTr("Passe-haut…") }
            LayerAdjustmentItem { adjustmentType: "mosaic"; text: qsTr("Mosaïque…") }
            LayerAdjustmentItem { adjustmentType: "noise"; text: qsTr("Ajout de bruit…") }
        }
        MenuSeparator {}
        DarkMenuItem {
            objectName: "customizeLayerMenuItem"
            text: qsTr("Personnaliser le menu…")
            onTriggered: { window.preferencesPage = 5; window.openPreferences() }
        }
    }

    DarkMenu {
        id:penContextMenu;objectName:"penContextMenu"
        ContextMenuItem {text:qsTr("Terminer le tracé");enabled:editor.penDrawing;onTriggered:editor.finishPenPath()}
        ContextMenuItem {text:qsTr("Fermer le tracé");enabled:editor.activePenPath>=0;onTriggered:editor.closePenPath()}
        MenuSeparator {}
        ContextMenuItem {text:qsTr("Définir une sélection");enabled:editor.activePenPath>=0;onTriggered:editor.penPathToSelection()}
        ContextMenuItem {text:qsTr("Peindre le remplissage dans les pixels…");enabled:editor.activePenPath>=0 && (activeInfo.kind === "pixel" || activeInfo.editingMask);onTriggered:editor.fillPenPath()}
        ContextMenuItem {text:qsTr("Contour du tracé avec le pinceau");enabled:editor.activePenPath>=0 && (activeInfo.kind === "pixel" || activeInfo.editingMask);onTriggered:editor.strokePenPath()}
        MenuSeparator {}
        ContextMenuItem {text:qsTr("Supprimer les points sélectionnés");enabled:editor.activePenPath>=0;onTriggered:editor.deletePenPoints()}
        ContextMenuItem {text:qsTr("Supprimer le tracé");enabled:editor.activePenPath>=0;onTriggered:editor.deletePenPath()}
    }
    LayerContextMenu {
        id: layerContextMenu
        objectName: "layerContextMenu"
        document: editor
        layerInfo: window.activeInfo
        propertiesAvailable: activeInfo.kind !== "group" &&
                             (activeInfo.kind !== "pixel" || window.isPreparedFrequency(activeInfo))
        onPropertiesRequested: {
            editor.setEditingMask(false)
            window.openActiveLayerProperties()
        }
        onRenameRequested: { layerName.text=activeInfo.name; renameDialog.open() }
        onFlattenRequested: window.requestFlatten()
    }
    MaskContextMenu {
        id: maskContextMenu
        objectName: "maskContextMenu"
        document: editor
        layerInfo: window.activeInfo
        onPropertiesRequested: window.openActiveLayerProperties()
    }

    Popup {
        objectName: "frequencyRetouchPopup"
        anchors.centerIn: Overlay.overlay
        width: 330
        padding: 20
        modal: true
        visible: editor.frequencyRetouchBusy
        closePolicy: Popup.NoAutoClose
        contentItem: ColumnLayout {
            BusyIndicator { running: editor.frequencyRetouchBusy; Layout.alignment: Qt.AlignHCenter }
            Label { text: qsTr("Préparation des fréquences…"); Layout.alignment: Qt.AlignHCenter }
            DialogActionButton {
                text: qsTr("Annuler")
                Layout.alignment: Qt.AlignRight
                onClicked: editor.cancelFrequencyRetouch()
            }
        }
    }
    Shortcut { sequence: "Escape"; enabled: editor.frequencyRetouchBusy; onActivated: editor.cancelFrequencyRetouch() }
    Dialog {
        id: welcomeDialog
        objectName: "welcomeDialog"
        onClosed: window.offerNewDocument()
        title: qsTr("Bienvenue dans PhotoCrap")
        anchors.centerIn: parent
        width: Math.min(900, window.width - 80)
        height: Math.min(580, window.height - 80)
        modal: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: "#22272f"; radius: 8; border.color: "#48535f"
            DocumentImageDropArea {
                objectName: "welcomeImageDropArea"
                anchors.fill: parent
                document: editor
                enabled: !window.blockingModalOpen
                documentManager: documents
                        onFilesDropped: function(files) { window.openDroppedDocuments(files) }
            }
        }
        contentItem: ColumnLayout {
            spacing: 14
            Label { text: qsTr("Fichiers récents"); color: "#f5f7f9"; font.pixelSize: 18; font.bold: true }
            Label {
                visible: recentFiles.entries.length === 0
                text: qsTr("Aucun fichier récent. Ouvrez une image ou créez un document.")
                color: "#aab6c4"; wrapMode: Text.WordWrap; Layout.fillWidth: true
            }
            GridView {
                id: welcomeRecentList
                objectName: "welcomeRecentList"
                Layout.fillWidth: true; Layout.fillHeight: true
                clip: true
                readonly property int columns: Math.max(1, Math.floor(width / 166))
                cellWidth: width / columns; cellHeight: 170
                model: recentFiles.entries
                function thumbnailReady(index, name) { const item = itemAtIndex(index); return item && item.modelData.name === name && item.thumbnailStatus === Image.Ready && (item.thumbnailWidth > 1 || item.thumbnailHeight > 1) }
                function thumbnailUnavailable(index, name) { const item = itemAtIndex(index); return item && item.modelData.name === name && item.thumbnailStatus === Image.Ready && item.thumbnailWidth <= 1 && item.thumbnailHeight <= 1 }
                ScrollBar.vertical: ScrollBar { }
                delegate: ItemDelegate {
                    id: recentEntry
                    required property var modelData
                    readonly property int thumbnailStatus: recentThumbnail.status
                    readonly property real thumbnailWidth: recentThumbnail.implicitWidth
                    readonly property real thumbnailHeight: recentThumbnail.implicitHeight
                    objectName: "welcomeRecentEntry"
                    width: welcomeRecentList.cellWidth - 8; height: welcomeRecentList.cellHeight - 8
                    Accessible.name: modelData.name
                    background: Rectangle { radius: 5; color: recentEntry.hovered || recentEntry.activeFocus ? "#39454c" : "#2b323b"; border.color: recentEntry.activeFocus ? "#8ecba7" : "#3a4650" }
                    contentItem: ColumnLayout {
                        spacing: 5
                        Rectangle {
                            Layout.fillWidth: true; Layout.fillHeight: true
                            color: Studio.canvas; radius: 3; clip: true
                            Image {
                                id: recentThumbnail
                                objectName: "welcomeRecentThumbnail"
                                anchors.fill: parent; anchors.margins: 3
                                source: welcomeDialog.opened ? "image://recent/" + Qt.btoa(encodeURIComponent(recentEntry.modelData.url.toString())).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "") : ""
                                asynchronous: true; cache: false
                                sourceSize.width: 320; sourceSize.height: 220
                                fillMode: Image.PreserveAspectFit
                            }
                            Label { anchors.centerIn: parent; visible: recentThumbnail.status !== Image.Ready || (recentThumbnail.implicitWidth <= 1 && recentThumbnail.implicitHeight <= 1); text: recentThumbnail.status === Image.Loading ? qsTr("Chargement…") : qsTr("Aperçu indisponible"); color: "#aab6c4"; font.pixelSize: 10 }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true; spacing: 2
                            Label { text: recentEntry.modelData.name; color: "#f5f7f9"; font.bold: true; elide: Text.ElideMiddle; Layout.fillWidth: true }
                            Label { text: recentEntry.modelData.directory; color: "#aab6c4"; elide: Text.ElideMiddle; Layout.fillWidth: true }
                        }
                    }
                    onClicked: { welcomeDialog.close(); window.guardRecent(modelData.url) }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                DialogActionButton { text: qsTr("Nouveau…"); onClicked: { welcomeDialog.close(); window.guard("new") } }
                DialogActionButton { text: qsTr("Ouvrir…"); onClicked: { welcomeDialog.close(); window.guard("open") } }
                Item { Layout.fillWidth: true }
                DialogActionButton { text: qsTr("Fermer"); onClicked: welcomeDialog.close() }
                Rectangle {
                    objectName: "welcomeResizeHandle"
                    width: 24; height: 24; color: "transparent"
                    Label { anchors.centerIn: parent; text: "◢"; color: "#aab6c4" }
                    MouseArea {
                        anchors.fill: parent; cursorShape: Qt.SizeFDiagCursor
                        property point start
                        property size originalSize
                        onPressed: function(mouse) { start = mapToItem(null, mouse.x, mouse.y); originalSize = Qt.size(welcomeDialog.width, welcomeDialog.height) }
                        onPositionChanged: function(mouse) {
                            if (!pressed) return
                            const p = mapToItem(null, mouse.x, mouse.y)
                            welcomeDialog.width = Math.max(400, Math.min(window.width - 32, originalSize.width + 2 * (p.x - start.x)))
                            welcomeDialog.height = Math.max(300, Math.min(window.height - 32, originalSize.height + 2 * (p.y - start.y)))
                        }
                    }
                }
            }
        }
    }
    FileDialog {
        id: xmpDialog
        objectName: "xmpDialog"
        title: qsTr("Importer des réglages Adobe XMP…")
        nameFilters: [qsTr("Réglages Adobe XMP (*.xmp *.XMP)")]
        onAccepted: editor.importAdobeXmp(selectedFile)
    }
    FileDialog {
        id: referenceDialog
        objectName: "referenceDialog"
        title: qsTr("Choisir la photo de référence")
        nameFilters: [qsTr("Images (%1)").arg("*.png *.jpg *.jpeg *.webp *.bmp *.tif *.tiff *.psd " + editor.rawFilePatterns()),
                      qsTr("Tous les fichiers (*)")]
        onAccepted: editor.matchReferenceImage(selectedFile)
    }
    Dialog {
        id: psdReport
        objectName: "psdImportReport"
        title: qsTr("Bilan de l’import PSD")
        modal: true
        anchors.centerIn: parent
        width: Math.min(560, window.width - 32)
        standardButtons: Dialog.Ok
        property var pending: []
        property var current: ({file: "", imported: 0, details: []})
        function showNext() {
            if (pending.length) {
                current = pending.shift()
                open()
            }
        }
        onClosed: Qt.callLater(showNext)
        ColumnLayout {
            anchors.fill: parent
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                text: qsTr("%1 · %2 calque(s) créé(s)").arg(psdReport.current.file).arg(psdReport.current.imported)
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(reportText.implicitHeight, 340, window.height * 0.5)
                contentWidth: availableWidth
                Label {
                    id: reportText
                    width: parent.width
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    text: psdReport.current.details.join("\n")
                }
            }
        }
    }
    Dialog {
        id: xmpReport
        objectName: "xmpReport"
        title: qsTr("Import des réglages XMP")
        modal: true
        anchors.centerIn: parent
        width: Math.min(460, window.width - 32)
        property int added: 0
        property var skipped: []
        standardButtons: Dialog.Ok
        ColumnLayout {
            anchors.fill: parent
            Label { text: qsTr("Calques créés : %1").arg(xmpReport.added) }
            Label { text: qsTr("Réglages Adobe ignorés") }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(180, skippedLabel.implicitHeight)
                contentWidth: availableWidth
                Label {
                    id: skippedLabel
                    width: parent.width
                    wrapMode: Text.WrapAnywhere
                    text: xmpReport.skipped.join(", ")
                }
            }
        }
    }
    FileDialog {
        id: importModel3DDialog
        objectName: "importModel3DDialog"
        title: qsTr("Importer un modèle 3D")
        fileMode: FileDialog.OpenFile
        nameFilters: [qsTr("Modèles glTF binaires (*.glb)")]
        onAccepted: editor.importModel3D(selectedFile)
    }
    FileDialog {
        id: importLayerDialog
        objectName: "importLayerDialog"
        title: qsTr("Importer des images comme calques")
        fileMode: FileDialog.OpenFiles
        nameFilters: [qsTr("Images (%1)").arg("*.png *.jpg *.jpeg *.bmp *.webp *.tif *.tiff *.psd " + editor.rawFilePatterns()),
                      qsTr("Tous les fichiers (*)")]
        onAccepted: window.requestPhotoImport(selectedFiles, "layers")
    }
    FileDialog {
        id: openDialog; objectName: "openDialog"; title: window.importing ? qsTr("Importer comme calque") : qsTr("Ouvrir une image ou un projet")
        fileMode: window.importing ? FileDialog.OpenFile : FileDialog.OpenFiles
        nameFilters: [window.importing
            ? qsTr("Images (%1)").arg("*.png *.jpg *.jpeg *.bmp *.webp *.tif *.tiff *.psd " + editor.rawFilePatterns())
            : qsTr("Images et projets (%1)").arg("*.pcr *.png *.jpg *.jpeg *.bmp *.webp *.tif *.tiff *.psd " + editor.rawFilePatterns()),
            qsTr("Fichiers RAW (%1)").arg(editor.rawFilePatterns()), qsTr("Tous les fichiers (*)")]
        onAccepted: window.requestPhotoImport(selectedFiles, window.importing ? "layer" : "open")
    }
    Dialog {
        id: rawImportDialog
        objectName: "rawImportDialog"
        title: qsTr("Importer un RAW")
        anchors.centerIn: parent
        width: Math.min(390, window.width - 32)
        modal: true
        focus: true
        property string fileLabel
        property var loadFiles: null
        ColumnLayout {
            anchors.fill: parent
            spacing: 8
            Label {
                text: rawImportDialog.fileLabel
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                color: Studio.secondary
            }
            CheckBox {
                id: rawDenoiseCheck
                objectName: "rawDenoiseCheck"
                text: qsTr("Réduire le bruit à l’import")
            }
            Label {
                visible: rawDenoiseCheck.checked
                text: qsTr("Le premier débruitage RAW télécharge le modèle (58 Mo). Il reste disponible hors ligne.")
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Studio.secondary
            }
        }
        footer: DialogButtonBox {
            DialogActionButton { text: qsTr("Annuler"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole; onClicked: rawImportDialog.reject() }
            DialogActionButton {
                objectName: "rawImportButton"
                text: qsTr("Importer")
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                defaultButton: true
                onClicked: rawImportDialog.accept()
            }
        }
        onAccepted: {
            const load = loadFiles
            loadFiles = null
            workspaceSettings.rawDenoise = rawDenoiseCheck.checked
            if (load) load(rawDenoiseCheck.checked)
        }
        onRejected: loadFiles = null
    }
    Popup {
        objectName: "rawLoadPopup"
        anchors.centerIn: Overlay.overlay
        width: 300
        padding: 20
        modal: true
        focus: true
        visible: editor.rawLoading
        closePolicy: Popup.NoAutoClose
        contentItem: ColumnLayout {
            Shortcut { objectName: "rawCancelShortcut"; sequence: "Escape"; enabled: editor.rawLoading; onActivated: editor.cancelRawLoad() }
            BusyIndicator { running: editor.rawLoading; Layout.alignment: Qt.AlignHCenter }
            Label { text: qsTr("Développement du RAW…"); Layout.alignment: Qt.AlignHCenter }
            DialogActionButton {
                text: qsTr("Annuler")
                Layout.alignment: Qt.AlignRight
                onClicked: editor.cancelRawLoad()
            }
        }
    }
    FileDialog {
        id: saveDialog; objectName: "saveDialog"; title: qsTr("Enregistrer le projet avec ses calques"); fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Projet PhotoCrap (*.pcr)")]; defaultSuffix: "pcr"
        onAccepted: window.startProjectSave(selectedFile)
        onRejected: { window.resumeAfterSave=false; window.quittingDocuments=false; window.quitApprovedIds=[] }
    }
    FileDialog {
        id: exportDialog; objectName: "exportDialog"; title: qsTr("Exporter l’image aplatie"); fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("PNG (*.png)"),qsTr("JPEG (*.jpg *.jpeg)"),qsTr("BMP (*.bmp)"),qsTr("WebP (*.webp)")]
        defaultSuffix: selectedNameFilter.index===1?"jpg":selectedNameFilter.index===2?"bmp":selectedNameFilter.index===3?"webp":"png"
        onAccepted: editor.requestExportImage(selectedFile)
    }
    ColorDialog {
        id: colorDialog
        objectName: "colorDialog"
        title: qsTr("Choisir une couleur")
        onAccepted: {
            if (window.gradientStopToEdit >= 0) {
                editor.setGradientStopColor(window.gradientStopToEdit, selectedColor)
                window.gradientStopToEdit = -1
            } else if (fillingPixelsColor) {
                editor.fillSelectedWithColor(selectedColor)
                fillingPixelsColor = false
            } else if (fillingMaskColor) {
                editor.fillMaskWithColor(selectedColor)
                fillingMaskColor = false
            } else if (changingShapeFill) {
                editor.shapeFillColor = selectedColor
                changingShapeFill = false
            } else if (changingShapeStroke) {
                editor.shapeStrokeColor = selectedColor
                changingShapeStroke = false
            } else if (changingPhotoFilterColor) {
                editor.beginLayerPreview()
                editor.previewLayerParameter("color", selectedColor.toString())
                editor.previewLayerParameter("useCustomColor", true)
                editor.finishLayerPreview(qsTr("Modifier la couleur du filtre photo"))
                changingPhotoFilterColor = false
            } else if (changingBlackWhiteTint) {
                editor.beginLayerPreview()
                editor.previewLayerParameter("tintColor", selectedColor.toString())
                editor.finishLayerPreview(qsTr("Modifier la teinte noir et blanc"))
                changingBlackWhiteTint = false
            } else if (changingSolidColor) {
                editor.beginLayerPreview()
                editor.previewLayerParameter("color", selectedColor.toString())
                editor.finishLayerPreview(qsTr("Modifier la couleur du calque"))
                changingSolidColor = false
            } else if (changingSecondary)
                editor.secondaryColor=selectedColor
            else
                editor.color=selectedColor
        }
        onRejected: {
            window.gradientStopToEdit = -1
            fillingPixelsColor = false
            fillingMaskColor = false
            changingShapeFill = false
            changingShapeStroke = false
            changingSolidColor = false
            changingBlackWhiteTint = false
            changingPhotoFilterColor = false
        }
    }
    AiImageDialog {
        id: aiDialog
        document: editor; settings: aiSettings; controller: aiImages
        onSettingsRequested: { window.aiReturnToGeneration = true; window.preferencesPage = 4; window.openPreferences(); aiPreferences.selectProvider(aiDialog.selectedProvider.id) }
    }
    AiProgressPanel {
        id: aiProgress
        controller: aiImages
        parent: workspace
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top; anchors.topMargin: 20
        width: Math.min(620, parent.width - 32)
        z: 500
    }
    MeshyDialog {
        id: meshyDialog
        controller: window.meshy
        settings: aiSettings
        hasSelection: editor.hasSelection
    }
    MeshyProgress {
        controller: window.meshy
        parent: workspace
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: aiProgress.visible ? aiProgress.bottom : parent.top
        anchors.topMargin: aiProgress.visible ? 8 : 20
        width: Math.min(620, parent.width - 32)
        z: 500
    }
    Connections {
        target: aiImages
        function onRelightPhotoUpdated() {
            if (activeInfo.adjustmentType === "relight") window.openActiveLayerProperties()
        }
        function onLayerAdded() {
            if (activeInfo.adjustmentType === "relight") window.openActiveLayerProperties()
        }
        function onChanged() { if(!aiImages.busy) { window.status = aiImages.error || aiImages.status; statusTimer.restart() } }
    }
    Dialog {
        id: flattenDialog; objectName: "flattenDialog"; title: qsTr("Supprimer les calques masqués ?"); anchors.centerIn: parent; modal: true; width: 430
        Label { width: parent.width; wrapMode: Text.WordWrap; text: qsTr("L’aplatissement conserve le rendu visible, supprime les calques masqués et remplit les zones transparentes en blanc.") }
        footer: DialogButtonBox {
            DialogActionButton { text: qsTr("Annuler"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole; onClicked: flattenDialog.reject() }
            DialogActionButton { text: qsTr("Aplatir"); defaultButton: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole; onClicked: flattenDialog.accept() }
        }
        onAccepted: editor.mergeLayers("flatten")
    }
    Dialog {
        id: newDialog; objectName: "newDialog"; title: qsTr("Nouveau document"); anchors.centerIn: parent; modal: true; width: 410
        ColumnLayout {
            anchors.fill: parent; spacing: 16
            Label { text: qsTr("Une page blanche pour votre prochaine idée."); color: "#a5b2c0" }
            ComboBox {
                objectName: "newDocumentPreset"; Layout.fillWidth: true; model: {
                    const presets = [qsTr("Personnalisé"),qsTr("Écran · 1920 × 1080"),qsTr("Carré · 1080 × 1080"),qsTr("Portrait · 1080 × 1350"),qsTr("A4 · 2480 × 3508")]
                    if (editor.canPaste) presets.push(qsTr("Presse-papiers"))
                    return presets
                }
                onActivated: {
                    if (currentIndex === 5) {
                        const info = editor.clipboardInfo()
                        if (info.width > 0 && info.height > 0) {
                            newWidth.value = info.width; newHeight.value = info.height
                            newDepth.currentIndex = info.bits === 16 ? 1 : 0
                        }
                        return
                    }
                    const sizes=[[1280,800],[1920,1080],[1080,1080],[1080,1350],[2480,3508]]
                    newWidth.value=sizes[currentIndex][0]; newHeight.value=sizes[currentIndex][1]
                }
            }
            RowLayout { ScrubLabel { control: newWidth; text: qsTr("Largeur (px)"); Layout.preferredWidth: 140 } DarkSpinBox { id: newWidth; from: 1; to: 16384; value: 1280; suffix: " px"; Layout.fillWidth: true } }
            RowLayout { ScrubLabel { control: newHeight; text: qsTr("Hauteur (px)"); Layout.preferredWidth: 140 } DarkSpinBox { id: newHeight; from: 1; to: 16384; value: 800; suffix: " px"; Layout.fillWidth: true } }
            CheckBox { id: transparent; text: qsTr("Arrière-plan transparent") }
            RowLayout { Label { text: qsTr("Profondeur"); Layout.preferredWidth: 140 } ComboBox { id: newDepth; model: [qsTr("8 bits par canal"), qsTr("16 bits par canal")]; Layout.fillWidth: true } }
            Label { text: qsTr("RVB · sRGB"); color: "#8794a2" }
        }
        footer: DialogButtonBox {
            DialogActionButton { objectName: "newDialogCancelButton"; text: qsTr("Annuler"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole; onClicked: newDialog.reject() }
            DialogActionButton { objectName: "newDialogOkButton"; text: qsTr("OK"); defaultButton: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole; onClicked: newDialog.accept() }
        }
        onAccepted: documents.newDocument(newWidth.value,newHeight.value,transparent.checked,newDepth.currentIndex === 1 ? 16 : 8)
    }
    Dialog {
        id: resizeDialog; title: qsTr("Dimensions de l’image"); anchors.centerIn: parent; modal: true; width: 370
        ColumnLayout {
            anchors.fill: parent; spacing: 16
            RowLayout { ScrubLabel { control: resizeWidth; text: qsTr("Largeur"); Layout.preferredWidth: 100 } DarkSpinBox { id: resizeWidth; from: 1; to: 16384; suffix: " px" } }
            RowLayout { ScrubLabel { control: resizeHeight; text: qsTr("Hauteur"); Layout.preferredWidth: 100 } DarkSpinBox { id: resizeHeight; from: 1; to: 16384; suffix: " px" } }
            Label { text: qsTr("Tous les calques sont rééchantillonnés.\nLes proportions sont libres."); color: "#9eabb7" }
        }
        footer: DialogButtonBox {
            DialogActionButton { text: qsTr("Annuler"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole; onClicked: resizeDialog.reject() }
            DialogActionButton { text: qsTr("OK"); defaultButton: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole; onClicked: resizeDialog.accept() }
        }
        onAccepted: editor.resizeImage(resizeWidth.value,resizeHeight.value)
    }
    TextTypographyPanel {
        id: textTypography
        objectName: "textTypographyPanel"
        textEditor: canvasTextEditor
        document: editor
        parent: typographyButton
    }
    Connections {target:editor;function onTextEditingChanged(){if(!editor.textEditing)textTypography.close()}}
    Dialog {
        id: renameDialog; title: qsTr("Renommer le calque"); anchors.centerIn: parent; modal: true; width: 350
        TextField { id: layerName; width: parent.width; maximumLength: 256; selectByMouse: true; onAccepted: renameDialog.accept() }
        footer: DialogButtonBox {
            DialogActionButton { text: qsTr("Annuler"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole; onClicked: renameDialog.reject() }
            DialogActionButton { text: qsTr("OK"); defaultButton: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole; onClicked: renameDialog.accept() }
        }
        onOpened: { layerName.forceActiveFocus(); layerName.selectAll() }
        onAccepted: editor.renameLayer(editor.activeLayer,layerName.text)
    }
    Dialog {
        id: adjustmentDialog; title: window.adjustmentTitle; anchors.centerIn: parent; modal: true; width: 390
        ColumnLayout {
            anchors.fill: parent; spacing: 16
            Label { text: qsTr("Appliquer au calque actif"); color: Studio.muted }
            RowLayout {
                Layout.fillWidth: true
                Label { text: window.adjustmentTitle; color: Studio.secondary; Layout.fillWidth: true }
                Label { text: Math.round(adjustmentSlider.value); color: Studio.secondary; Layout.preferredWidth: 42; horizontalAlignment: Text.AlignRight }
            }
            DarkSlider { id: adjustmentSlider; Layout.fillWidth: true; from: window.adjustment==="blur"?1:-100; to: window.adjustment==="blur"?30:100; stepSize: 1 }
            Label { text: qsTr("La sélection limite la zone traitée.\nL’opération peut être annulée."); color: Studio.muted }
        }
        footer: DialogButtonBox {
            DialogActionButton { text: qsTr("Annuler"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole; onClicked: adjustmentDialog.reject() }
            DialogActionButton { text: qsTr("Appliquer"); defaultButton: true; DialogButtonBox.buttonRole: DialogButtonBox.ApplyRole; onClicked: adjustmentDialog.apply() }
        }
        onApplied: { editor.applyFilter(window.adjustment,adjustmentSlider.value); close() }
    }
    Dialog {
        id: brushSettingsDialog
        objectName: "brushSettingsDialog"
        property var initialSettings: ({})
        property bool keepSettings: false
        title: qsTr("Paramètres de pinceau")
        x: Math.max(20,window.width-width-310)
        y: 95
        width: 440
        height: Math.min(650,window.height-130)
        modal: false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        function captureSettings() {
            initialSettings = {
                brushSize: editor.brushSize,
                brushHardness: editor.brushHardness,
                brushOpacity: editor.brushOpacity,
                brushFlow: editor.brushFlow,
                brushSpacing: editor.brushSpacing,
                brushAngle: editor.brushAngle,
                brushRoundness: editor.brushRoundness,
                brushSmoothing: editor.brushSmoothing,
                brushBlend: editor.brushBlend
            }
        }
        function restoreSettings() {
            if (!initialSettings || initialSettings.brushSize === undefined)
                return
            editor.brushSize = initialSettings.brushSize
            editor.brushHardness = initialSettings.brushHardness
            editor.brushOpacity = initialSettings.brushOpacity
            editor.brushFlow = initialSettings.brushFlow
            editor.brushSpacing = initialSettings.brushSpacing
            editor.brushAngle = initialSettings.brushAngle
            editor.brushRoundness = initialSettings.brushRoundness
            editor.brushSmoothing = initialSettings.brushSmoothing
            editor.brushBlend = initialSettings.brushBlend
        }
        onOpened: {
            keepSettings = false
            captureSettings()
            brushPreview.requestPaint()
        }
        onClosed: {
            if (!keepSettings)
                restoreSettings()
        }

        contentItem: ColumnLayout {
            spacing: 10
            Label { text: qsTr("Forme de la pointe"); color: Studio.ink; font.pixelSize: 17; font.bold: true }
            BrushTipPreview {
                id: brushPreview
                objectName: "brushTipPreview"
                Layout.fillWidth: true; Layout.preferredHeight: 105
                brushSize: editor.brushSize
                hardness: editor.tool === "pencil" ? 1 : editor.brushHardness
                brushOpacity: editor.brushOpacity
                flow: editor.brushFlow
                spacing: editor.brushSpacing
                angle: editor.brushAngle
                roundness: editor.brushRoundness
            }
            Label {
                Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Studio.muted
                text: qsTr("L’opacité plafonne un passage. Le débit détermine la quantité déposée par chaque empreinte et s’accumule lorsque les empreintes se chevauchent.")
            }
            Label {
                visible: editor.tool === "pencil"
                Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Studio.muted
                text: qsTr("Le crayon conserve un bord net ; la dureté se règle avec le pinceau.")
            }
            RowLayout {
                visible: editor.tool !== "mixerBrush" && editor.tool !== "healing" && editor.tool !== "spotHealing"
                Layout.fillWidth: true
                Label { text: qsTr("Mode"); color: Studio.secondary }
                ComboBox { Layout.fillWidth: true; model: window.blendModeNames; currentIndex: editor.brushBlend; onActivated: editor.brushBlend=currentIndex }
            }
            ScrollView {
                id: brushSettingsScroll
                Layout.fillWidth: true; Layout.fillHeight: true; clip: true
                contentWidth: availableWidth
                ColumnLayout {
                    width: brushSettingsScroll.availableWidth; spacing: 9
                    Repeater {
                        model: [
                            {key:"brushSize",label:qsTr("Taille"),from:1,to:500,scale:1,suffix:" px"},
                            {key:"brushHardness",label:qsTr("Dureté du contour"),from:0,to:100,scale:100,suffix:" %"},
                            {key:"brushOpacity",label:qsTr("Opacité"),from:1,to:100,scale:100,suffix:" %"},
                            {key:"brushFlow",label:qsTr("Débit"),from:1,to:100,scale:100,suffix:" %"},
                            {key:"brushSpacing",label:qsTr("Espacement"),from:1,to:1000,scale:100,suffix:" %"},
                            {key:"brushAngle",label:qsTr("Angle"),from:-180,to:180,scale:1,suffix:"°"},
                            {key:"brushRoundness",label:qsTr("Arrondi"),from:1,to:100,scale:100,suffix:" %"},
                            {key:"brushSmoothing",label:qsTr("Lissage"),from:0,to:100,scale:100,suffix:" %"}
                        ]
                        delegate: ColumnLayout {
                            required property var modelData
                            objectName: "brushSetting_" + modelData.key
                            visible: (editor.tool !== "mixerBrush" || (modelData.key !== "brushOpacity" && modelData.key !== "brushFlow"))
                                     && (editor.tool !== "pencil" || modelData.key !== "brushHardness")
                            Layout.fillWidth: true; spacing: 2
                            RowLayout {
                                Layout.fillWidth: true
                                Label { text: modelData.label; color: Studio.secondary; Layout.fillWidth: true }
                                Label { text: Math.round(brushSettingSlider.value)+modelData.suffix; color: Studio.muted; Layout.preferredWidth: 64; horizontalAlignment: Text.AlignRight }
                            }
                            DarkSlider {
                                id: brushSettingSlider
                                Layout.fillWidth: true; from: modelData.from; to: modelData.to; stepSize: 1
                                value: Number(editor[modelData.key])*modelData.scale
                                onMoved: editor[modelData.key]=value/modelData.scale
                            }
                        }
                    }
                }
            }
        }
        footer: DialogButtonBox {
            alignment: Qt.AlignRight
            DialogActionButton {
                objectName: "brushSettingsCancelButton"
                text: qsTr("Annuler")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: brushSettingsDialog.reject()
            }
            DialogActionButton {
                objectName: "brushSettingsOkButton"
                text: qsTr("OK")
                defaultButton: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                onClicked: {
                    brushSettingsDialog.keepSettings = true
                    brushSettingsDialog.accept()
                }
            }
        }
    }
    PortraitRetouchPanel {
        id: portraitPanel
        parent: window.contentItem
        document: editor
        sidebarWidth: dockArea.visible ? dockArea.width : 0
        onAboutToShow: {
            if (layerPropertiesDialog.opened) {
                layerPropertiesDialog.keepChanges = true
                layerPropertiesDialog.accept()
            }
            editor.showCompositeView()
        }
    }
    Dialog {
        id: layerPropertiesDialog
        objectName: "layerPropertiesDialog"
        property bool keepChanges: false
        property bool directSession: false
        property point draggedPosition: Qt.point(-1, -1)
        title: qsTr("Propriétés · ") + activeInfo.name
        parent: window.contentItem
        x: Math.max(0, Math.min(parent.width - width, draggedPosition.x >= 0 ? draggedPosition.x
                                : parent.width - (dockArea.visible ? dockArea.width : 0) - width - 8))
        y: Math.max(0, Math.min(parent.height - height, draggedPosition.y >= 0 ? draggedPosition.y : 105))
        width: 430
        height: Math.min(610, window.height-150)
        modal: activeInfo.direct === true && !window.curvePickerMode.length && !window.colorPickerMode.length
        closePolicy: activeInfo.direct || activeInfo.adjustmentType === "relight" ? Popup.CloseOnEscape : Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        header: MovableDialogHeader { dialog: layerPropertiesDialog; handleName: "layerPropertiesDragHandle" }
        onOpened: {
            keepChanges = false
            directPresetBefore = null
            directSession = activeInfo.direct === true
            layerPreview.checked = true
            if (!activeInfo.direct) editor.beginLayerPropertiesSession()
        }
        onClosed: {
            window.curvePickerMode = ""
            window.colorPickerMode = ""
            window.cancelLayerPreviewQueue()
            if (directSession) {
                directSession = false
                directPresetBefore = null
                editor.finishDirectAdjustment(keepChanges)
                return
            }
            editor.cancelLayerPreview()
            if (keepChanges)
                editor.acceptLayerPropertiesSession()
            else
                editor.cancelLayerPropertiesSession()
        }

        contentItem: ColumnLayout {
            spacing: 12
            RowLayout {
                Layout.fillWidth: true
                Label { text: activeInfo.direct ? qsTr("Appliquer directement") : activeInfo.editingVectorMask ? qsTr("Masque vectoriel") : activeInfo.editingMask?qsTr("Masque de fusion"):window.frequencyProperties?qsTr("Séparation de fréquences"):qsTr("Calque de réglage"); color: Studio.ink; font.pixelSize: 17; font.bold: true }
                Item { Layout.fillWidth: true }
                CheckBox { id: layerPreview; objectName: "layerPreviewCheck"; visible: (activeInfo.adjustmentType !== "denoise" && !window.frequencyPrepared) || activeInfo.editingMask; text: qsTr("Aperçu"); checked: true; onToggled: { if (activeInfo.direct) editor.setDirectAdjustmentPreview(checked) } }
                CheckBox {
                    objectName: "denoiseLayerEnabled"
                    visible: activeInfo.adjustmentType === "denoise" && !activeInfo.editingMask
                    text: qsTr("Activer le calque")
                    checked: activeInfo.visible === true
                    onToggled: editor.setLayerVisible(editor.activeLayer, checked)
                }
            }
            Label {
                Layout.fillWidth: true
                text: activeInfo.direct ? (activeInfo.maskTarget ? qsTr("Le réglage modifie le masque sélectionné. Les pixels couleur du calque restent intacts.") : qsTr("Le réglage modifie les pixels du calque actif, dans la sélection éventuelle. Annuler restaure l’état d’ouverture.")) : activeInfo.editingMask ? qsTr("Le blanc révèle, le noir masque et les gris donnent une transparence partielle. Densité réduit l’effet du masque ; Contour progressif adoucit ses bords.") : activeInfo.adjustmentType === "denoise" ? qsTr("À 100 % de zoom, désactivez puis réactivez le calque pour comparer le bruit dans les ombres et les détails fins.") : window.frequencyPrepared ? qsTr("Ces calques de pixels séparent les couleurs et les volumes de la texture. Retouchez-les directement sur l’image.") : activeInfo.kind.indexOf("frequency")===0 ? qsTr("Deux calques liés séparent la couleur et les volumes (basses fréquences) de la texture (hautes fréquences, Lumière linéaire). Le rayon est recalculé sur les deux calques pendant le déplacement.") : qsTr("Les réglages restent modifiables, possèdent automatiquement un masque et s’appliquent à tous les calques visibles situés en dessous.")
                color: Studio.muted; wrapMode: Text.WordWrap
            }
            CheckBox {
                objectName: "directLimitSelectionCheck"
                visible: activeInfo.direct === true && editor.hasSelection
                text: qsTr("Limiter à la sélection")
                checked: activeInfo.parameters._limitSelection !== false
                onToggled: {
                    if (activeInfo.direct) {
                        const limited = checked
                        window.flushLayerPreview()
                        editor.previewLayerParameter("_limitSelection", limited)
                    }
                }
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Décochez pour adoucir le masque des deux côtés du contour de la sélection.")
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: "#3a444d" }
            ScrollView {
                id: layerPropertiesScroll
                Layout.fillWidth: true; Layout.fillHeight: true
                clip: true
                contentWidth: availableWidth
                ColumnLayout {
                    width: layerPropertiesScroll.availableWidth; spacing: 11
                    RelightEditor {
                        id: lightPanel
                        lightToCanvas: activeInfo.lightToCanvas
                        photos: activeInfo.adjustmentType === "relight" ? editor.layers.filter(l =>
                            l.kind === "pixel" && !l.clippingMask &&
                            l.groupId === activeInfo.groupId) : []
                        activeLayerIndex: editor.activeLayer
                        canRefresh: aiImages.localSurfaceAvailable && !aiImages.busy && !aiImages.pendingResult &&
                                    !editor.pixelEditBusy && !activeInfo.locked
                        onRefreshPhoto: photoIndex => {
                            window.cancelLayerPreviewQueue()
                            layerPropertiesDialog.keepChanges = true
                            layerPropertiesDialog.accept()
                            aiImages.refreshRelightPhoto(photoIndex)
                        }
                        onAmbientEdited: (value, finished) => window.previewLayerValue("ambient", value, finished)
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "relight"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters || ({})
                        onEditStarted: editor.beginLayerPreview()
                        onEdited: (lights, finished) => window.previewLayerValue("lights", lights, finished)
                    }
                    CheckBox {
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "hueSaturation" && activeInfo.parameters.colorize !== undefined
                        text: qsTr("Coloriser")
                        checked: Boolean(activeInfo.parameters && activeInfo.parameters.colorize)
                        onClicked: { editor.beginLayerPreview(); window.previewLayerValue("colorize", checked, true) }
                    }
                    Repeater {
                        model: activeInfo.editingMask ? [
                            {key:activeInfo.editingVectorMask?"_vectorDensity":"_maskDensity",label:qsTr("Densité (%)"),from:0,to:100,step:1},
                            {key:activeInfo.editingVectorMask?"_vectorFeather":"_maskFeather",label:qsTr("Contour progressif"),from:0,to:100,step:0.5}
                        ] : activeInfo.kind.indexOf("frequency")===0 ? [] : (activeInfo.adjustmentType==="curves" || activeInfo.adjustmentType==="levels" || activeInfo.adjustmentType==="light" || activeInfo.adjustmentType==="color" || activeInfo.adjustmentType==="colorBalance" || activeInfo.adjustmentType==="blackWhite" || activeInfo.adjustmentType==="photoFilter" || activeInfo.adjustmentType==="channelMixer" || activeInfo.adjustmentType==="colorLookup" || activeInfo.adjustmentType==="selectiveColor" || activeInfo.adjustmentType==="posterize" || activeInfo.adjustmentType==="threshold") ? []
                          : (window.adjustmentDefinitions[activeInfo.adjustmentType] || [])
                        delegate: ColumnLayout {
                            required property var modelData
                            Layout.fillWidth: true; spacing: 3
                            RowLayout {
                                Layout.fillWidth: true
                                Label { text: modelData.label; color: Studio.secondary; Layout.fillWidth: true }
                                Label { text: Number(parameterSlider.value).toFixed(modelData.decimals ?? (modelData.step<1?2:0)); color: Studio.muted; Layout.preferredWidth: 48; horizontalAlignment: Text.AlignRight }
                            }
                            DarkSlider {
                                id: parameterSlider
                                objectName: "parameterSlider"
                                Layout.fillWidth: true
                                onWidthChanged: window.parameterSliderWidth=width
                                from: modelData.from; to: modelData.to; stepSize: modelData.step
                                value: activeInfo.parameters[modelData.key] === undefined ? 0 : Number(activeInfo.parameters[modelData.key])
                                onPressedChanged: {
                                    if(pressed) editor.beginLayerPreview()
                                    else window.previewLayerValue(modelData.key,value,true)
                                }
                                onMoved: window.queueLayerPreview(modelData.key,value)
                            }
                        }
                    }
                    RowLayout {
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "solidColor"
                        Layout.fillWidth: true
                        spacing: 12
                        Rectangle {
                            width: 52; height: 40; radius: 5
                            color: activeInfo.parameters.color || "#000000"
                            border.width: 1; border.color: "#84909a"
                        }
                        Label { text: qsTr("Couleur du remplissage"); color: "#d5dbe0"; Layout.fillWidth: true }
                        DialogActionButton {
                            objectName: "solidColorPickerButton"
                            text: qsTr("Choisir…")
                            onClicked: {
                                changingSolidColor = true
                                colorDialog.selectedColor = activeInfo.parameters.color || "#000000"
                                colorDialog.open()
                            }
                        }
                    }
                    FrequencySeparationEditor {
                        visible: !activeInfo.editingMask && window.frequencyProperties
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        prepared: window.frequencyPrepared
                        busy: editor.frequencyRetouchBusy
                        locked: activeInfo.locked
                        onEditStarted: editor.beginLayerPreview()
                        onRadiusDragStarted: editor.beginFrequencyRadiusPreview()
                        onPreviewed: function(key, value) {
                            if (layerPreview.checked) window.queueLayerPreview(key, value)
                        }
                        onCommitted: function(key, value) { window.previewLayerValue(key, value, true) }
                        onRadiusRestoreRequested: frequencyRadiusDialog.open()
                        onRetouchRequested: {
                            window.flushLayerPreview()
                            window.cancelLayerPreviewQueue()
                            editor.finishLayerPreview(qsTr("Modifier le rayon des fréquences"))
                            if (editor.prepareFrequencyRetouch()) {
                                layerPropertiesDialog.keepChanges = true
                                layerPropertiesDialog.accept()
                            }
                        }
                    }
                    CurvesEditor {
                        id: curvesEditorControl
                        naturalSpline: !!activeInfo.parameters.photoshopAdjustment
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType==="curves"
                        Layout.fillWidth: true
                        histogram: (editor.revision, channel === 0 ? editor.histogram()
                                    : editor.colorHistogram()[["red", "green", "blue"][channel - 1]])
                        sourcePoints: activeInfo.parameters[curvesEditorControl.pointsKey] || [{"x":0,"y":0},{"x":255,"y":255}]
                        pickerMode: window.curvePickerMode
                        onPickerSelected: function(mode) { window.curvePickerMode = mode }
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(points) {
                            if(layerPreview.checked) window.queueLayerPreview(curvesEditorControl.pointsKey,points)
                        }
                        onCommitted: function(points) {
                            window.previewLayerValue(curvesEditorControl.pointsKey,points,true)
                        }
                    }
                    LightEditor {
                        objectName: "lightEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "light"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if (layerPreview.checked)
                                window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                    }
                    ColorEditor {
                        id: colorEditorControl
                        objectName: "colorEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "color"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        pickerMode: window.colorPickerMode
                        onPickerSelected: function(mode) { window.colorPickerMode = mode }
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) { if (layerPreview.checked) window.queueLayerPreview(key,value) }
                        onCommitted: function(key,value) { window.previewLayerValue(key,value,true) }
                    }
                    ColorBalanceEditor {
                        objectName: "colorBalanceEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "colorBalance"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) { if (layerPreview.checked) window.queueLayerPreview(key,value) }
                        onCommitted: function(key,value) { window.previewLayerValue(key,value,true) }
                    }
                    BlackWhiteEditor {
                        objectName: "blackWhiteEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "blackWhite"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) { if (layerPreview.checked) window.queueLayerPreview(key,value) }
                        onCommitted: function(key,value) { window.previewLayerValue(key,value,true) }
                        onPresetPreviewed: function(values) {
                            const keys = ["reds","yellows","greens","cyans","blues","magentas"]
                            const parameters = {}
                            for (let i=0; i<keys.length; ++i) parameters[keys[i]] = values[i]
                            window.previewPresetParameters(parameters)
                        }
                        onPresetPreviewCancelled: window.cancelPresetPreview()
                        onPresetRequested: function(values) {
                            window.directPresetBefore = null
                            window.cancelLayerPreviewQueue()
                            editor.beginLayerPreview()
                            const keys = ["reds","yellows","greens","cyans","blues","magentas"]
                            for (let i=0; i<keys.length; ++i)
                                editor.previewLayerParameter(keys[i], values[i])
                            editor.finishLayerPreview(qsTr("Appliquer un style noir et blanc"))
                        }
                        onAutoRequested: {
                            const values = editor.autoBlackWhiteValues()
                            editor.beginLayerPreview()
                            const keys = ["reds","yellows","greens","cyans","blues","magentas"]
                            for (let i=0; i<keys.length; ++i)
                                editor.previewLayerParameter(keys[i], values[i])
                            editor.finishLayerPreview(qsTr("Réglage automatique noir et blanc"))
                        }
                        onTintToggled: function(enabled) {
                            editor.beginLayerPreview()
                            editor.previewLayerParameter("tintEnabled", enabled)
                            editor.finishLayerPreview(qsTr("Modifier la teinte noir et blanc"))
                        }
                        onTintColorRequested: {
                            changingBlackWhiteTint = true
                            colorDialog.selectedColor = activeInfo.parameters.tintColor || "#d6aa78"
                            colorDialog.open()
                        }
                    }
                    PhotoFilterEditor {
                        objectName: "photoFilterEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "photoFilter"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if (layerPreview.checked)
                                window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                        onPresetPreviewed: function(index,color) {
                            window.previewPresetParameters({preset:index, color:color, useCustomColor:false})
                        }
                        onPresetPreviewCancelled: window.cancelPresetPreview()
                        onPresetRequested: function(index,color) {
                            window.directPresetBefore = null
                            window.cancelLayerPreviewQueue()
                            editor.beginLayerPreview()
                            editor.previewLayerParameter("preset", index)
                            editor.previewLayerParameter("color", color)
                            editor.previewLayerParameter("useCustomColor", false)
                            editor.finishLayerPreview(qsTr("Modifier le filtre photo"))
                        }
                        onColorRequested: {
                            changingPhotoFilterColor = true
                            colorDialog.selectedColor = activeInfo.parameters.color || "#ec8a00"
                            colorDialog.open()
                        }
                    }
                    ChannelMixerEditor {
                        objectName: "channelMixerEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "channelMixer"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if (layerPreview.checked)
                                window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                        onPresetPreviewed: function(values) { window.previewPresetParameters(values) }
                        onPresetPreviewCancelled: window.cancelPresetPreview()
                        onPresetRequested: function(values) {
                            window.directPresetBefore = null
                            window.cancelLayerPreviewQueue()
                            editor.beginLayerPreview()
                            for (const key in values)
                                editor.previewLayerParameter(key, values[key])
                            editor.finishLayerPreview(qsTr("Appliquer un style de mélangeur de couches"))
                        }
                    }
                    ColorLookupEditor {
                        objectName: "colorLookupEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "colorLookup"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if (layerPreview.checked)
                                window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                        onPresetRequested: function(index) {
                            window.cancelLayerPreviewQueue()
                            editor.beginLayerPreview()
                            editor.previewLayerParameter("preset", index)
                            editor.finishLayerPreview(qsTr("Modifier le style colorimétrique"))
                        }
                    }
                    SelectiveColorEditor {
                        objectName: "selectiveColorEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "selectiveColor"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if (layerPreview.checked)
                                window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                    }
                    PosterizeEditor {
                        objectName: "posterizeEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "posterize"
                        Layout.fillWidth: true
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if (layerPreview.checked)
                                window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                    }
                    ThresholdEditor {
                        objectName: "thresholdEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType === "threshold"
                        Layout.fillWidth: true
                        histogram: (editor.revision, editor.histogram())
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if (layerPreview.checked)
                                window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                    }
                    LevelsEditor {
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType==="levels"
                        Layout.fillWidth: true
                        readonly property string inputLayerId: layerPropertiesDialog.visible && visible
                            ? editor.layerIdentity(editor.activeLayer) : ""
                        histogram: inputLayerId.length ? editor.levelsInputHistogram() : []
                        parameters: activeInfo.parameters
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if(layerPreview.checked) window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                    }
                    GradientMapEditor {
                        objectName: "gradientMapEditor"
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType==="gradientMap"
                        Layout.fillWidth: true
                        shadowColor: activeInfo.parameters.shadowColor || "#101828"
                        highlightColor: activeInfo.parameters.highlightColor || "#f5d9a8"
                        onEditStarted: editor.beginLayerPreview()
                        onPreviewed: function(key,value) {
                            if(layerPreview.checked)window.queueLayerPreview(key,value)
                        }
                        onCommitted: function(key,value) {
                            window.previewLayerValue(key,value,true)
                        }
                    }
                    Label {
                        visible: !activeInfo.editingMask && activeInfo.adjustmentType==="invert"
                        Layout.fillWidth: true
                        text: qsTr("Ce calque inverse automatiquement les couleurs. Son intensité se règle avec l’opacité du calque.")
                        color: Studio.muted; wrapMode: Text.WordWrap
                    }
                    RowLayout {
                        visible: activeInfo.editingMask && !activeInfo.editingVectorMask
                        Layout.fillWidth: true
                        Button { text: qsTr("Inverser"); onClicked: editor.invertLayerMask() }
                        Button { text: activeInfo.maskEnabled?qsTr("Désactiver"):qsTr("Activer"); onClicked: editor.setMaskEnabled(!activeInfo.maskEnabled) }
                        Item { Layout.fillWidth: true }
                        Button { text: qsTr("Supprimer"); onClicked: { editor.removeLayerMask(); layerPropertiesDialog.close() } }
                    }
                    RowLayout {
                        visible: activeInfo.editingVectorMask === true
                        Layout.fillWidth: true
                        Button { text: qsTr("Modifier le tracé"); onClicked: { layerPropertiesDialog.keepChanges = true; layerPropertiesDialog.accept(); editor.editVectorMask() } }
                        Button { text: qsTr("Pixelliser…"); onClicked: { layerPropertiesDialog.keepChanges = true; layerPropertiesDialog.accept(); editor.rasterizeVectorMask() } }
                    }
                    Item { Layout.fillHeight: true }
                }
            }
        }
        footer: Item {
            implicitHeight: 48
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 8
                LayerPropertiesActions {
                    objectName: "layerPropertiesActions"
                    visible: !activeInfo.direct && !activeInfo.editingMask && activeInfo.kind === "adjustment"
                    layerVisible: activeInfo.visible
                    clippingMask: activeInfo.clippingMask
                    canClip: activeInfo.clippingMask || editor.activeLayer > 0
                    canDelete: editor.layers.length > 1 && !activeInfo.locked
                    onVisibilityToggled: editor.setLayerVisible(editor.activeLayer,
                                                                 !activeInfo.visible)
                    onClippingToggled: editor.setClippingMask(!activeInfo.clippingMask)
                    onResetRequested: {
                        window.curvePickerMode = ""
                        window.colorPickerMode = ""
                        window.cancelLayerPreviewQueue()
                        editor.cancelLayerPreview()
                        editor.resetAdjustmentLayer()
                    }
                    onDeleteRequested: {
                        layerPropertiesDialog.keepChanges = true
                        editor.removeLayer()
                        layerPropertiesDialog.accept()
                    }
                }
                Item { Layout.fillWidth: true }
                DialogActionButton {
                    objectName: "layerPropertiesCancelButton"
                    text: qsTr("Annuler")
                    onClicked: layerPropertiesDialog.reject()
                }
                DialogActionButton {
                    objectName: "layerPropertiesCloseButton"
                    text: activeInfo.direct ? qsTr("Appliquer") : qsTr("Fermer")
                    defaultButton: !frequencyRadiusDialog.opened
                    onClicked: {
                        window.flushLayerPreview()
                        editor.finishLayerPreview(qsTr("Modifier %1").arg(activeInfo.name))
                        layerPropertiesDialog.keepChanges = true
                        layerPropertiesDialog.accept()
                    }
                }
            }
        }
    }
    Dialog {
        id: frequencyRadiusDialog
        objectName: "frequencyRadiusDialog"
        title: qsTr("Revenir au réglage du rayon ?")
        modal: true
        anchors.centerIn: parent
        width: Math.min(440, window.width - 40)
        closePolicy: Popup.CloseOnEscape
        contentItem: Label {
            text: qsTr("Les retouches des calques Basses fréquences et Hautes fréquences seront abandonnées. Leurs sources d’origine, masques et propriétés seront conservés. Vous pourrez annuler cette opération pour retrouver les retouches.")
            color: "#d5dbe0"
            wrapMode: Text.WordWrap
        }
        footer: DialogButtonBox {
            DialogActionButton {
                objectName: "frequencyRadiusCancelButton"
                text: qsTr("Annuler")
                defaultButton: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            DialogActionButton {
                objectName: "frequencyRadiusConfirmButton"
                text: qsTr("Revenir au rayon")
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
        }
        onAccepted: {
            window.cancelLayerPreviewQueue()
            editor.cancelLayerPreview()
            editor.restoreDynamicFrequency()
        }
    }
    Dialog {
        id: preferencesDialog
        objectName: "preferencesDialog"
        title: qsTr("Réglages","application preferences")
        anchors.centerIn: parent
        modal: true
        width: Math.min(window.preferencesPage===4 ? 1040 : 820, window.width - 60)
        height: Math.min(window.preferencesPage===4 ? 720 : 680, window.height - 60)
        onClosed: { if(window.aiReturnToGeneration) { window.aiReturnToGeneration=false; aiDialog.open() } }
        closePolicy: Popup.CloseOnEscape

        contentItem: RowLayout {
            spacing: 0

            Rectangle {
                Layout.preferredWidth: 190
                Layout.fillHeight: true
                color: "#1d232a"
                border.color: "#343d47"

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 8

                    Label {
                        text: qsTr("RÉGLAGES")
                        color: "#71808e"
                        font.pixelSize: 9
                        font.bold: true
                        font.letterSpacing: 1.6
                        bottomPadding: 6
                    }
                    ItemDelegate {
                        Layout.fillWidth: true
                        highlighted: window.preferencesPage===0
                        text: qsTr("⌨   Raccourcis clavier")
                        Accessible.name: qsTr("Raccourcis clavier")
                        onClicked: window.preferencesPage=0
                    }
                    ItemDelegate {
                        Layout.fillWidth: true
                        highlighted: window.preferencesPage===1
                        text: qsTr("◉   Interface")
                        Accessible.name: qsTr("Interface")
                        onClicked: window.preferencesPage=1
                    }
                    ItemDelegate {
                        Layout.fillWidth: true
                        highlighted: window.preferencesPage===2
                        text: qsTr("▦   Barre d’outils")
                        Accessible.name: qsTr("Barre d’outils")
                        onClicked: window.preferencesPage=2
                    }
                    ItemDelegate {
                        Layout.fillWidth: true
                        highlighted: window.preferencesPage===5
                        text: qsTr("Menu des calques")
                        onClicked: window.preferencesPage=5
                    }
                    ItemDelegate {
                        Layout.fillWidth: true
                        highlighted: window.preferencesPage===3
                        text: qsTr("Cache de travail")
                        Accessible.name: qsTr("Cache de travail")
                        onClicked: window.preferencesPage=3
                    }
                    ItemDelegate {
                        Layout.fillWidth: true; highlighted: window.preferencesPage===4
                        text: qsTr("IA"); Accessible.name: qsTr("Intelligence artificielle")
                        onClicked: window.preferencesPage=4
                    }
                    ItemDelegate {
                        Layout.fillWidth: true
                        highlighted: window.preferencesPage===6
                        text: qsTr("Assistants (MCP)")
                        onClicked: window.preferencesPage=6
                    }
                    Item { Layout.fillHeight: true }
                    Label {
                        Layout.fillWidth: true
                        text: window.preferencesPage===4 ? qsTr("Enregistrez les fournisseurs et prompts avec leur bouton Enregistrer.") : qsTr("Les réglages sont enregistrés automatiquement.")
                        color: "#71808e"
                        font.pixelSize: 10
                        wrapMode: Text.WordWrap
                    }
                }
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.leftMargin: 22
                Layout.rightMargin: 14
                Layout.topMargin: 14
                currentIndex: window.preferencesPage

                ColumnLayout {
                    spacing: 10
                    Label {
                        text: qsTr("Raccourcis clavier")
                        color: "#eef2f5"
                        font.pixelSize: 20
                        font.bold: true
                    }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Cliquez dans un champ puis saisissez une combinaison comme Ctrl+Shift+E. Sur macOS, Ctrl correspond à la touche Commande et Alt à Option. Videz un champ pour désactiver la commande. Les gestes dépendent du contexte ; NYI indique une fonction à venir.")
                        color: "#95a2af"
                        wrapMode: Text.WordWrap
                    }
                    Rectangle { Layout.fillWidth: true; height: 1; color: "#39424c" }

                    RowLayout {
                        Layout.fillWidth: true
                        TextField {
                            id: shortcutSearch
                            objectName: "shortcutSearch"
                            Layout.fillWidth: true
                            placeholderText: qsTr("Rechercher une action, une touche, un contexte…")
                            selectByMouse: true
                        }
                        ComboBox {
                            id: shortcutStatus
                            objectName: "shortcutStatus"
                            model: [qsTr("Tous"), qsTr("Disponibles"), qsTr("NYI"), qsTr("Gestes contextuels")]
                        }
                    }
                    Label {
                        text: qsTr("%1 entrées · NYI : pas encore implémenté · gestes : indication non modifiable").arg(shortcutList.count)
                        color: "#95a2af"
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }
                    ListView {
                        id: shortcutList
                        objectName: "shortcutList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: 3
                        model: (shortcuts.revision, shortcuts.filteredEntries(shortcutSearch.text, shortcutStatus.currentIndex))
                        section.property: "category"
                        section.criteria: ViewSection.FullString
                        ScrollBar.vertical: ScrollBar {}

                    section.delegate: Label {
                        required property string section
                        width: shortcutList.width
                        height: 34
                        text: section.toUpperCase()
                        color: "#7f958a"
                        font.pixelSize: 9
                        font.bold: true
                        font.letterSpacing: 1.4
                        verticalAlignment: Text.AlignBottom
                        bottomPadding: 6
                    }

                    delegate: Rectangle {
                        required property var modelData
                        required property int index
                        width: shortcutList.width
                        height: 60
                        radius: 4
                        color: shortcutField.activeFocus ? "#303b38" : index % 2 ? "#252b33" : "transparent"

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 9
                            anchors.rightMargin: 5
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 3
                                Label {
                                    Layout.fillWidth: true
                                    text: modelData.label + (modelData.implemented ? "" : " (NYI)")
                                    color: modelData.implemented ? "#d3dbe2" : "#95a2af"
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: modelData.context
                                    color: "#87939e"
                                    font.pixelSize: 10
                                    elide: Text.ElideRight
                                }
                            }
                            TextField {
                                id: shortcutField
                                objectName: "shortcut_" + modelData.id
                                Layout.preferredWidth: 175
                                visible: modelData.editable
                                text: modelData.sequence
                                placeholderText: qsTr("Aucun")
                                selectByMouse: true
                                Accessible.name: qsTr("Raccourci pour %1").arg(modelData.label)
                                onEditingFinished: {
                                    if (text !== modelData.sequence && !shortcuts.setSequence(modelData.id, text))
                                        text = modelData.sequence
                                }
                            }
                            Label {
                                visible: !modelData.editable
                                Layout.preferredWidth: 200
                                text: modelData.displaySequence.length ? modelData.displaySequence : qsTr("Aucun par défaut")
                                color: modelData.implemented ? "#acbcb5" : "#87939e"
                                wrapMode: Text.WordWrap
                                font.pixelSize: 11
                            }
                            ToolButton {
                                visible: modelData.editable
                                text: qsTr("×")
                                enabled: modelData.sequence.length > 0
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Désactiver ce raccourci")
                                onClicked: shortcuts.setSequence(modelData.id, "")
                            }
                        }
                    }
                }
                }
                ColumnLayout {
                    spacing: 14
                    Label { text: qsTr("Interface"); color: "#eef2f5"; font.pixelSize: 20; font.bold: true }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Choisissez la langue de l’interface. Le changement est immédiat et sera conservé au prochain démarrage.")
                        color: "#95a2af"; wrapMode: Text.WordWrap
                    }
                    Rectangle { Layout.fillWidth: true; height: 1; color: "#39424c" }
                    RowLayout {
                        Layout.fillWidth: true
                        Label { text: qsTr("Langue"); color: "#d3dbe2"; Layout.preferredWidth: 150 }
                        ComboBox {
                            id: languageCombo
                            objectName: "languageCombo"
                            Layout.fillWidth: true
                            model: languages.availableLanguages
                            textRole: "name"
                            valueRole: "code"
                            currentIndex: languages.language==="en"?1:0
                            onActivated: languages.language=currentValue
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("D’autres langues pourront être ajoutées à partir du même catalogue de traduction.")
                        color: "#71808e"; wrapMode: Text.WordWrap
                    }
                    Rectangle { Layout.fillWidth: true; height: 1; color: Studio.line }
                    CheckBox {
                        objectName: "automaticUpdatesCheck"
                        text: qsTr("Vérifier automatiquement les mises à jour")
                        checked: updates.automaticChecks
                        onToggled: updates.automaticChecks = checked
                    }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("La vérification s’effectue au démarrage, au plus une fois par jour. Le téléchargement reste à votre initiative.")
                        color: Studio.muted; wrapMode: Text.WordWrap
                    }
                    Item { Layout.fillHeight: true }
                }
                ColumnLayout {
                    spacing: 10
                    CheckBox {
                        objectName: "shiftToolCycleCheck"
                        text: qsTr("Utiliser Maj pour parcourir les outils d’un groupe")
                        checked: workspaceSettings.useShiftToCycleTools
                        onToggled: workspaceSettings.useShiftToCycleTools=checked
                    }
                    CheckBox {
                        objectName: "springLoadedToolsCheck"
                        text: qsTr("Revenir à l’outil précédent après un raccourci maintenu")
                        checked: workspaceSettings.springLoadedTools
                        onToggled: workspaceSettings.springLoadedTools=checked
                    }
                    CheckBox {
                        objectName: "autoCreatePaintLayerCheck"
                        text: qsTr("Créer un calque avec Pinceau/Crayon sur une cible non peignable")
                        checked: workspaceSettings.autoCreatePaintLayer
                        onToggled: workspaceSettings.autoCreatePaintLayer = checked
                    }
                    Label { text: qsTr("Barre d’outils"); color: "#eef2f5"; font.pixelSize: 20; font.bold: true }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Choisissez les outils visibles et leur ordre. Les outils d’un même cadre partagent un emplacement et un raccourci ; un clic droit sur cet emplacement ouvre le groupe.")
                        color: "#95a2af"; wrapMode: Text.WordWrap
                    }
                    Rectangle { Layout.fillWidth: true; height: 1; color: "#39424c" }
                    ScrollView {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        Column {
                            id: toolSettingsList
                            objectName: "toolSettingsList"
                            width: parent.width
                            spacing: 8
                            Repeater {
                                model: (window.toolbarRevision, window.toolLayout)
                                delegate: Rectangle {
                                    id: groupCard
                                    required property var modelData
                                    required property int index
                                    property var groupData: modelData
                                    width: toolSettingsList.width
                                    height: groupHeader.height + toolRows.height + 14
                                    radius: 6
                                    color: "#242b33"
                                    border.color: "#39434e"
                                    Column {
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.margins: 7
                                        spacing: 4
                                        RowLayout {
                                            id: groupHeader
                                            width: parent.width
                                            height: 32
                                            Label {
                                                Layout.fillWidth: true
                                                text: window.toolGroupLabel(groupCard.groupData)
                                                color: "#dce3e9"; font.bold: true; elide: Text.ElideRight
                                            }
                                            Label {
                                                text: window.toolGroupShortcut(groupCard.groupData)
                                                color: "#88a394"; font.bold: true
                                            }
                                            ToolButton {
                                                text: "↑"; enabled: groupCard.index > 0
                                                Accessible.name: qsTr("Monter le groupe")
                                                onClicked: window.moveToolGroup(groupCard.index, -1)
                                            }
                                            ToolButton {
                                                text: "↓"; enabled: groupCard.index + 1 < window.toolLayout.length
                                                Accessible.name: qsTr("Descendre le groupe")
                                                onClicked: window.moveToolGroup(groupCard.index, 1)
                                            }
                                        }
                                        Column {
                                            id: toolRows
                                            width: parent.width
                                            Repeater {
                                                model: groupCard.groupData.tools
                                                delegate: RowLayout {
                                                    required property string modelData
                                                    required property int index
                                                    readonly property var itemTool: window.toolData(modelData)
                                                    width: toolRows.width
                                                    height: 34
                                                    CheckBox {
                                                        enabled: itemTool && itemTool.implemented
                                                        checked: enabled && groupCard.groupData.hidden.indexOf(modelData) < 0
                                                        Accessible.name: itemTool ? qsTr("Afficher %1").arg(itemTool.label) : ""
                                                        onToggled: window.setToolVisible(groupCard.groupData.id, modelData, checked)
                                                    }
                                                    ToolIcon {
                                                        Layout.preferredWidth: 25
                                                        Layout.preferredHeight: 25
                                                        toolName: itemTool ? itemTool.name : ""
                                                        fallback: itemTool ? itemTool.icon : "?"
                                                        fallbackPixelSize: 17
                                                        iconColor: itemTool && itemTool.implemented ? "#c9d0d8" : "#66717d"
                                                    }
                                                    Label {
                                                        Layout.fillWidth: true
                                                        text: itemTool ? itemTool.label + (itemTool.implemented ? "" : "  (NYI)") : modelData
                                                        color: itemTool && itemTool.implemented ? "#cbd3da" : "#6f7a85"
                                                    }
                                                    ToolButton {
                                                        text: "↑"; enabled: itemTool && itemTool.implemented && index > 0
                                                        Accessible.name: qsTr("Monter l’outil")
                                                        onClicked: window.moveToolInGroup(groupCard.groupData.id, index, -1)
                                                    }
                                                    ToolButton {
                                                        text: "↓"; enabled: itemTool && itemTool.implemented && index + 1 < groupCard.groupData.tools.length
                                                        Accessible.name: qsTr("Descendre l’outil")
                                                        onClicked: window.moveToolInGroup(groupCard.groupData.id, index, 1)
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                ScratchCachePreferences {
                    document: editor
                    settings: workspaceSettings
                }
                AiPreferences { id: aiPreferences; settings: aiSettings; onProviderSaved: function(id) { aiDialog.chooseProvider(id) } }
                ColumnLayout {
                    Label { text: qsTr("Menu + des calques"); color: Studio.ink; font.pixelSize: 20; font.bold: true }
                    Label { text: qsTr("Choisissez les calques de réglage à afficher dans le menu +."); color: Studio.secondary }
                    ScrollView {
                        id: menuSettingsScroll
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        contentWidth: availableWidth
                        clip: true
                        Column {
                            width: menuSettingsScroll.availableWidth
                            Repeater {
                                model: MenuVisibility.choices(window.layerMenuEntries)
                                delegate: Column {
                                    id: menuSection
                                    required property var modelData
                                    width: menuSettingsScroll.availableWidth
                                    Label {
                                        visible: !!menuSection.modelData.group
                                        topPadding: 10
                                        text: menuSection.modelData.group ? menuSection.modelData.group.title : ""
                                        color: Studio.ink
                                        font.bold: true
                                    }
                                    Repeater {
                                        model: menuSection.modelData.choices
                                        delegate: CheckBox {
                                            required property var modelData
                                            objectName: "menuChoice_" + modelData.type
                                            width: menuSection.width
                                            text: modelData.control.text
                                            checked: workspaceSettings.hiddenLayerAdjustments.indexOf(modelData.type) < 0
                                            onToggled: {
                                                const hidden = workspaceSettings.hiddenLayerAdjustments.filter(key => key !== modelData.type)
                                                if (!checked) hidden.push(modelData.type)
                                                workspaceSettings.hiddenLayerAdjustments = hidden
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                McpPreferences { host: mcpHost }
            }
        }

        footer: Item {
            implicitHeight: 52
            RowLayout {
                anchors.right: parent.right; anchors.bottom: parent.bottom; anchors.margins: 10; spacing: 8
            DialogActionButton {
                objectName: "resetPreferencesPage"
                text: qsTr("Valeurs par défaut")
                visible: window.preferencesPage !== 4 && window.preferencesPage !== 6
                onClicked: {
                    if (window.preferencesPage === 0) shortcuts.resetDefaults()
                    else if (window.preferencesPage === 5) workspaceSettings.hiddenLayerAdjustments = []
                    else if (window.preferencesPage === 2) window.resetToolLayout()
                    else if (window.preferencesPage === 3) {
                        workspaceSettings.scratchDirectory = ""
                        workspaceSettings.scratchDiskGiB = 4
                        workspaceSettings.textureCacheMiB = 64
                        workspaceSettings.planeRamMiB = 256
                    }
                }
            }
            DialogActionButton {
                text: qsTr("Fermer")
                defaultButton: window.preferencesPage !== 4
                onClicked: preferencesDialog.close()
            }
            }
        }
    }
    Dialog {
        id: unsavedDialog; objectName: "unsavedDialog"; title: qsTr("Enregistrer vos modifications ?"); anchors.centerIn: parent; modal: true; width: 450
        closePolicy: Popup.NoAutoClose
        Label {
            width: parent.width
            wrapMode: Text.WordWrap
            text: window.meshy.busy
                  ? qsTr("Une génération Meshy est en cours pour « %1 ». Fermer le document arrête le suivi local. Enregistrer les modifications ?").arg(editor.name)
                  : window.activeAiWork
                    ? qsTr("Le document « %1 » contient une demande IA en cours ou un résultat en attente. Le fermer annulera cette demande. Enregistrer les modifications ?").arg(editor.name)
                    : qsTr("Le document « %1 » contient des modifications non enregistrées.").arg(editor.name)
        }
        footer: DialogButtonBox {
            DialogActionButton { objectName: "unsavedCancelButton"; text: qsTr("Annuler"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole; onClicked: { unsavedDialog.close(); window.quittingDocuments=false; window.quitApprovedIds=[] } }
            DialogActionButton { objectName: "unsavedDiscardButton"; text: qsTr("Abandonner"); DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole; onClicked: { unsavedDialog.close(); window.perform(window.pendingAction) } }
            DialogActionButton { objectName: "unsavedSaveButton"; enabled: !editor.pixelEditBusy; text: qsTr("Enregistrer"); defaultButton: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole; onClicked: { unsavedDialog.close(); window.resumeAfterSave=true; window.save(false) } }
        }
    }
    Dialog {
        id: errorDialog; title: qsTr("Impossible de terminer l’opération"); anchors.centerIn: parent; modal: true; width: 460
        Label { id: errorLabel; width: parent.width; wrapMode: Text.WordWrap }
        footer: DialogButtonBox { DialogActionButton { text: qsTr("OK"); defaultButton: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole; onClicked: errorDialog.accept() } }
    }
    Dialog {
        id: updateDialog
        objectName: "updateDialog"
        title: qsTr("Mises à jour de PhotoCrap")
        anchors.centerIn: parent
        modal: true
        width: 500
        ColumnLayout {
            width: parent.width
            spacing: 12
            Label {
                Layout.fillWidth: true
                text: qsTr("Version installée : %1").arg(Qt.application.version)
                objectName: "installedUpdateVersionLabel"
                color: Studio.secondary
            }
            BusyIndicator {
                Layout.alignment: Qt.AlignHCenter
                running: updates.state === AppUpdates.Checking
                visible: running
            }
            Label {
                objectName: "updateStatusLabel"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
                text: updates.state === AppUpdates.Checking ? qsTr("Recherche de mises à jour…")
                    : updates.state === AppUpdates.UpdateAvailable ? qsTr("PhotoCrap %1 est disponible.").arg(updates.latestVersion)
                    : updates.state === AppUpdates.UpToDate ? qsTr("Votre version de PhotoCrap est à jour.")
                    : updates.state === AppUpdates.Error ? updates.errorString
                    : qsTr("Vérifiez si une nouvelle version de PhotoCrap est disponible.")
            }
        }
        footer: DialogButtonBox {
            DialogActionButton {
                text: qsTr("Réessayer")
                visible: updates.state === AppUpdates.Error || updates.state === AppUpdates.Idle
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: updates.check()
            }
            DialogActionButton {
                text: qsTr("Voir la version")
                visible: updates.state === AppUpdates.UpdateAvailable
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: Qt.openUrlExternally(updates.releaseUrl)
            }
            DialogActionButton {
                objectName: "downloadUpdateButton"
                text: qsTr("Télécharger")
                visible: updates.state === AppUpdates.UpdateAvailable && updates.downloadUrl.toString().length > 0
                defaultButton: visible
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: { Qt.openUrlExternally(updates.downloadUrl); updateDialog.close() }
            }
            DialogActionButton {
                text: qsTr("Fermer")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: updateDialog.close()
            }
        }
    }
    Dialog {
        id: aboutDialog; title: qsTr("PhotoCrap %1").arg(Qt.application.version); anchors.centerIn: parent; modal: true; width: 480
        Label {
            width: parent.width; wrapMode: Text.WordWrap; lineHeight: 1.4
            text: qsTr("PhotoCrap est un éditeur photo pour macOS, Linux et Windows. Développez vos RAW, retouchez vos images en 8 ou 16 bits et conservez vos calques et masques dans un projet .pcr.\n\nLes calques de réglage permettent notamment de rééclairer une photo, d’importer des réglages XMP ou de reproduire le rendu d’une image de référence.\n\nLogiciel indépendant, sans affiliation avec Adobe.")
        }
        footer: DialogButtonBox { DialogActionButton { text: qsTr("OK"); defaultButton: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole; onClicked: aboutDialog.accept() } }
    }
}
