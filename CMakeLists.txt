cmake_minimum_required(VERSION 3.24)
project(PhotoCrap VERSION 0.31.3 LANGUAGES CXX)
if(APPLE)
    enable_language(OBJCXX)
endif()

option(PHOTOCRAP_ENABLE_ACCELERATE "Use Apple Accelerate when available" ON)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(CTest)
include(cmake/RawDependencies.cmake)
include(cmake/ProjectPng.cmake)
include(cmake/ProjectZstd.cmake)
include(cmake/JpegExport.cmake)
include(cmake/WebpExport.cmake)
include(cmake/MeshOptimizer.cmake)

set(PHOTOCRAP_CXX_SOURCES
    src/RawImageReader.cpp
    src/filters/DenoiseModels.cpp
    src/filters/PhotoDenoise.cpp
    src/ToolInput.cpp
    src/CanvasItem.cpp
    src/CanvasRendering.cpp
    src/CropShadeItem.cpp
    src/DashedGuideItem.cpp
    src/render/DashedGuideNode.cpp
    src/text/TextEditorController.cpp
    src/controls/ValueScrubber.cpp
    src/render/CropShade.cpp
    src/render/HistogramGeometry.cpp
    src/render/CurvesGeometry.cpp
    src/render/PenBandGeometry.cpp
    src/render/CropShadeNode.cpp
    src/render/ToneMappingNode.cpp
    src/render/DisplayPyramidPass.cpp src/render/DisplayPyramidPass.h
    src/render/LayerStackNode.cpp
    src/render/SpatialFilterPass.cpp
    src/render/SelectionOutlineNode.cpp
    src/render/RegionOverlayNode.cpp
    src/render/PatchPreviewNode.cpp
    src/render/PatchMesh.cpp
    src/render/ClippedOverlayNode.cpp
    src/render/RegionMesh.cpp
    src/render/SelectionMesh.cpp
    src/render/DisplayLevel.cpp
    src/render/TileSnapshot.cpp
    src/render/GraphicsBudget.cpp src/render/GraphicsBudget.h
    src/render/TileCache.cpp
    src/ImageHistogram.cpp
    src/ImageAlpha.cpp
    src/Document.cpp
    src/DocumentManager.cpp src/DocumentManager.h
    src/DocumentDirectAdjustments.cpp
    src/DocumentVectorMasks.cpp
    src/masks/VectorMask.cpp
    src/DocumentPortrait.cpp
    src/filters/portrait/PortraitDetector.cpp src/filters/portrait/PortraitRetouch.cpp
    src/DocumentPhotoLook.cpp
    src/DocumentAdjustments.cpp
    src/DocumentCompositor.cpp
    src/DocumentEditing.cpp
    src/DocumentClipboard.cpp
    src/editing/ImageClipboard.cpp src/editing/ImageClipboard.h
    src/DocumentOperations.cpp
    src/DocumentFilters.cpp
    src/DocumentFrequency.cpp
    src/DocumentIO.cpp
    src/storage/PsdReader.cpp
    src/storage/PsdReader.h
    src/DocumentLayerImport.cpp
    src/DocumentModel3D.cpp
    src/model3d/GlbImport.cpp
    src/model3d/ModelRender.cpp
    src/model3d/ModelPaint.cpp
    src/DocumentProjectPreview.cpp
    src/storage/ProjectPreview.cpp src/storage/ProjectPreview.h
    src/storage/ProjectPreviewScan.h
    src/storage/BinaryProject.cpp src/storage/BinaryProject.h src/storage/ProjectBinaryHeader.h
    src/storage/ProjectWriteDevice.cpp
    src/storage/ProjectWriteDevice.h
    src/storage/ProjectReadIndex.h
    src/storage/ProjectPayloadDevice.h
    src/storage/ProjectPng.cpp src/storage/ProjectPng.h
    src/storage/StreamingImageWriter.cpp
    src/storage/StreamingImageWriter.h
    src/DocumentLayers.cpp
    src/DocumentLayerMerge.cpp
    src/DocumentAi.cpp
    src/ai/AiImageTypes.cpp src/ai/AiImageTypes.h
    src/ai/AiSettings.cpp src/ai/AiSettings.h
    src/ai/AiCredentialStore.cpp src/ai/AiCredentialStore.h
    src/ai/AiImageJob.cpp src/ai/AiImageJob.h src/ai/AiGradioJob.cpp
    src/ai/AiImageController.cpp src/ai/AiImageController.h
    src/ai/SurfaceGeometry.cpp src/ai/SurfaceGeometry.h
    src/ai/LocalSurfaceModel.cpp src/ai/LocalSurfaceModel.h
    src/ai/SurfaceObjectModel.cpp src/ai/SurfaceObjectModel.h
    src/ai/MeshyController.cpp src/ai/MeshyController.h
    src/DocumentPreview.cpp
    src/DocumentGpuPreview.cpp
    src/storage/ScratchImageCache.cpp
    src/storage/TiledImage.cpp
    src/tools/BrushTool.cpp
    src/tools/MarqueeTool.cpp
    src/selection/MarqueeCoverage.cpp
    src/shapes/ShapeLayer.cpp
    src/tools/PenShapeTool.cpp
    src/tools/PenTool.cpp
    src/tools/PenPath.cpp
    src/tools/FillTool.cpp
    src/tools/FloodFill.cpp
    src/tools/ColorFlood.cpp
    src/tools/ColorFlood.h
    src/tools/FloodFill.h
    src/tools/SelectionMove.cpp
    src/tools/SelectionMove.h
    src/tools/MagicEraserTool.cpp
    src/tools/ShapeTools.cpp
    src/tools/GradientTool.cpp
    src/tools/ToolLayerCreation.cpp
    src/tools/TextTool.cpp
    src/text/TextLayer.cpp
    src/tools/RetouchTools.cpp
    src/tools/SelectionTools.cpp
    src/selection/SelectionCommands.cpp
    src/selection/SelectionGeometry.cpp
    src/selection/SelectionCoverage.cpp
    src/selection/ColorSelection.cpp
    src/tools/SmartSelectionTools.cpp
    src/tools/StampTools.cpp
    src/tools/SmudgeTool.cpp
    src/tools/ColorReplacementTool.cpp
    src/tools/MixerBrushTool.cpp
    src/tools/RedEyeTool.cpp
    src/tools/HealingBrushTool.cpp
    src/tools/SpotHealingTool.cpp
    src/tools/PatchTool.cpp
    src/tools/RegionHealing.cpp
    src/tools/ContentAwareMoveTool.cpp
    src/tools/ContentFill.cpp
    src/tools/RemoveTool.cpp
    src/tools/HistoryBrushTool.cpp
    src/tools/ArtHistoryBrushTool.cpp
    src/tools/ToolInteraction.cpp
    src/tools/ToolController.cpp
    src/tools/ToolSettings.cpp
    src/tools/EyedropperTools.cpp
    src/tools/CropTools.cpp
    src/tools/LayerTransform.cpp
    src/tools/TransformTool.cpp
    src/tools/SliceTools.cpp
    src/tools/SliceDescriptionCache.cpp
    src/filters/BlackWhiteFilter.cpp
    src/filters/BrightnessContrastFilter.cpp
    src/filters/ChannelMixerFilter.cpp
    src/filters/ColorFilter.cpp
    src/filters/ColorBalanceFilter.cpp
    src/filters/ColorLookupFilter.cpp
    src/filters/AdjustmentRecipe.h
    src/filters/AdobeXmp.cpp
    src/filters/ReferenceLook.cpp
    src/filters/RelightFilter.cpp
    src/filters/CurvesFilter.cpp
    src/filters/HueSaturationFilter.cpp
    src/filters/InvertFilter.cpp
    src/filters/ExposureFilter.cpp
    src/filters/VibranceFilter.cpp
    src/filters/GradientMapFilter.cpp
    src/filters/LightFilter.cpp
    src/filters/PhotoshopColor.cpp
    src/filters/PhotoshopLight.cpp
    src/filters/LevelsFilter.cpp
    src/filters/ToneMappingTable.cpp
    src/filters/PhotoFilterFilter.cpp
    src/filters/PosterizeFilter.cpp
    src/filters/SelectiveColorFilter.cpp
    src/filters/ThresholdFilter.cpp
    src/LanguageManager.cpp
    src/RecentFilesManager.cpp
    src/ShortcutManager.cpp
    src/ShortcutCatalog.h
    src/WorkspaceSettings.cpp
    src/UpdateChecker.cpp
    src/mcp/McpProtocol.cpp
    src/mcp/McpHost.cpp
    src/mcp/main.cpp
    src/mcp/McpStdio.cpp
    src/main.cpp
)
set(PHOTOCRAP_FORMAT_SOURCES
    src/storage/ScratchImageCache.h
    src/storage/TiledImage.h
    src/storage/PixelPlane.h
    tests/ScratchImageCacheTest.cpp
    tests/TiledImageTest.cpp
    src/ImagePixels.h
    src/DocumentStorage.h
    src/RawImageReader.h
    src/ToolInput.h
    src/MacToolCursor.h
    src/MacToolCursor.mm
    ${PHOTOCRAP_CXX_SOURCES}
    src/CanvasItem.h
    src/CropShadeItem.h
    src/DashedGuideItem.h
    src/render/DashedGuideNode.h
    src/text/TextEditorController.h
    src/controls/ValueScrubber.h
    src/render/CropShade.h
    src/render/HistogramGeometry.h
    src/render/CurvesGeometry.h
    src/render/PenBandGeometry.h
    src/render/CanvasFonts.h
    src/render/CropShadeNode.h
    src/render/ToneMappingNode.h
    src/render/LayerStackNode.h
    src/render/LayerStack.h
    src/render/SpatialFilterPass.h
    src/render/SpatialFilterSettings.h
    src/render/SelectionOutlineNode.h
    src/render/RegionOverlayNode.h
    src/render/PatchPreviewNode.h
    src/render/PatchMesh.h
    src/render/ClippedOverlayNode.h
    src/render/RegionMesh.h
    src/render/SelectionMesh.h
    src/render/DisplayLevel.h
    src/render/TileSnapshot.h
    src/render/TileCache.h
    src/Layer.h
    src/render/LayerVisibility.h
    src/Document.h
    src/ImageUtils.h
    src/ImageSampling.h
    src/ImageHistogram.h
    src/ImageAlpha.h
    src/tools/RegionHealing.h src/tools/HealingPixels.h
    src/tools/ContentFill.h
    src/tools/PenPath.h
    src/tools/SliceDescriptionCache.h
    src/selection/SelectionGeometry.h
    src/selection/SelectionCoverage.h
    src/filters/BlackWhiteFilter.h
    src/filters/BlendMath.h
    src/filters/BrightnessContrastFilter.h
    src/filters/ChannelMixerFilter.h
    src/filters/ColorFilter.h
    src/filters/ColorBalanceFilter.h
    src/filters/ColorLookupFilter.h
    src/filters/CurvesFilter.h
    src/filters/HueSaturationFilter.h
    src/filters/InvertFilter.h
    src/filters/ExposureFilter.h
    src/filters/VibranceFilter.h
    src/filters/GradientMapFilter.h
    src/filters/LightFilter.h
    src/filters/LevelsFilter.h
    src/filters/ToneMappingTable.h
    src/filters/PhotoFilterFilter.h
    src/filters/PosterizeFilter.h
    src/filters/SelectiveColorFilter.h
    src/filters/ThresholdFilter.h
    src/LanguageManager.h
    tests/MacApplicationMenuTest.h
    tests/MacApplicationMenuTest.mm
    src/RecentFilesManager.h
    src/ShortcutManager.h
    src/WorkspaceSettings.h
    src/UpdateChecker.h
    src/mcp/McpProtocol.h
    src/mcp/McpHost.h
    src/text/TextLayer.h
    tests/DocumentTest.cpp
    tests/TextToolTest.cpp
    tests/ProjectWriteTest.cpp
    tests/RawTestImage.h
    tests/UiSmoke.h
    tests/ToolLayerSmoke.h
    tests/FontMenuSmoke.h
    tests/CanvasRenderSmoke.h
    tests/MeasurementOverlaySmoke.h
    tests/OverlayReference.h
    tests/BrushCursorSmoke.h
    tests/BrushSettingsSmoke.h
    tests/PenOverlaySmoke.h
    tests/PenUiSmoke.h
    tests/PenPanelSmoke.h
    tests/PenStrokeSmoke.h
    tests/MarqueeTest.cpp
    tests/MixerBrushTest.cpp
    tests/MixerUiSmoke.h
    tests/MarqueeUiSmoke.h
    tests/LassoGuideSmoke.h
    tests/SliceOverlaySmoke.h
    tests/HistogramRenderSmoke.h
    tests/ViewportRulerSmoke.h
    tests/ThresholdGraphSmoke.h
    tests/LevelsGraphSmoke.h
    tests/CurvesGraphSmoke.h
    tests/ColorWheelSmoke.h
    tests/BrushTipPreviewSmoke.h
    tests/SliceDescriptionCacheTest.cpp
    tests/CropShadeTest.cpp
    tests/CropOverlaySmoke.h
    tests/ImageHistogramTest.cpp
    tests/DisplayLevelTest.cpp
    tests/TileSnapshotTest.cpp
    tests/TileCacheTest.cpp
    tests/SelectionMeshTest.cpp
    tests/RegionMeshTest.cpp
    tests/PatchMeshTest.cpp
    tests/ToneRenderSmoke.h
    tests/LayerStackSmoke.h
    tests/LayerImportSmoke.h
    tests/DocumentDropSmoke.h
    tests/LayerImportTest.cpp
    tests/PreviewRenderWait.h
    tests/SpatialRenderSmoke.h
    tests/PresetPreviewSmoke.h
    tests/GpuTonePreviewTest.cpp
    tests/GpuDissolvePreviewTest.cpp
    tests/GpuConditionalBlendPreviewTest.cpp
    tests/SelectionTest.cpp
    tests/SelectionUiSmoke.h
    tests/FileDialogSmoke.h
)

find_program(CLANG_FORMAT_EXECUTABLE NAMES clang-format)
if(CLANG_FORMAT_EXECUTABLE)
    add_custom_target(clang-format
        COMMAND ${CLANG_FORMAT_EXECUTABLE} -i ${PHOTOCRAP_FORMAT_SOURCES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Formatting C++ sources"
        VERBATIM
    )
    add_custom_target(clang-format-check
        COMMAND ${CLANG_FORMAT_EXECUTABLE} --dry-run --Werror ${PHOTOCRAP_FORMAT_SOURCES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Checking C++ source formatting"
        VERBATIM
    )
else()
    message(STATUS "clang-format not found; formatting targets are disabled")
endif()

find_program(CLANG_TIDY_EXECUTABLE NAMES clang-tidy)
if(CLANG_TIDY_EXECUTABLE AND CMAKE_GENERATOR MATCHES "Ninja|Makefiles")
    set(PHOTOCRAP_TIDY_SOURCES ${PHOTOCRAP_CXX_SOURCES})
    set(PHOTOCRAP_TIDY_ARGUMENTS
        -p=${CMAKE_CURRENT_BINARY_DIR}
        --config-file=${CMAKE_CURRENT_SOURCE_DIR}/.clang-tidy
    )
    if(APPLE)
        execute_process(
            COMMAND xcrun --show-sdk-path
            OUTPUT_VARIABLE PHOTOCRAP_MACOS_SDK
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        if(EXISTS "${PHOTOCRAP_MACOS_SDK}/usr/include/c++/v1")
            list(APPEND PHOTOCRAP_TIDY_ARGUMENTS
                --extra-arg-before=-isystem
                --extra-arg-before=${PHOTOCRAP_MACOS_SDK}/usr/include/c++/v1
                --extra-arg-before=-isysroot
                --extra-arg-before=${PHOTOCRAP_MACOS_SDK}
            )
        endif()
    endif()
    if(BUILD_TESTING)
        list(APPEND PHOTOCRAP_TIDY_SOURCES tests/DocumentTest.cpp)
    endif()
    add_custom_target(clang-tidy
        COMMAND ${CLANG_TIDY_EXECUTABLE}
            ${PHOTOCRAP_TIDY_ARGUMENTS}
            ${PHOTOCRAP_TIDY_SOURCES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Running clang-tidy"
        VERBATIM
    )
    add_custom_target(clang-tidy-fix
        COMMAND ${CLANG_TIDY_EXECUTABLE}
            ${PHOTOCRAP_TIDY_ARGUMENTS}
            --fix
            ${PHOTOCRAP_TIDY_SOURCES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Applying safe clang-tidy fixes"
        VERBATIM
    )
elseif(CLANG_TIDY_EXECUTABLE)
    message(STATUS "clang-tidy target requires a Ninja or Makefiles generator")
else()
    message(STATUS "clang-tidy not found; lint target is disabled")
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Concurrent LinguistTools ShaderTools)
include(cmake/AiCredentials.cmake)
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.6)
    find_package(Qt6 QUIET COMPONENTS GuiPrivate)
endif()
qt_standard_project_setup(REQUIRES 6.5)
if(QT_KNOWN_POLICY_QTP0004)
    qt_policy(SET QTP0004 NEW)
endif()

qt_add_library(photocrap_core STATIC
    src/render/PatchMesh.cpp src/render/PatchMesh.h
    src/render/RegionMesh.cpp src/render/RegionMesh.h
    src/render/SelectionMesh.cpp src/render/SelectionMesh.h
    src/render/DisplayLevel.cpp src/render/DisplayLevel.h
    src/render/TileSnapshot.cpp src/render/TileSnapshot.h
    src/render/GraphicsBudget.cpp src/render/GraphicsBudget.h
    src/render/TileCache.cpp src/render/TileCache.h
    src/storage/ScratchImageCache.cpp src/storage/ScratchImageCache.h
    src/storage/TiledImage.cpp src/storage/TiledImage.h
    src/storage/PixelPlane.h
    src/shapes/ShapeLayer.cpp
    src/tools/PenShapeTool.cpp
    src/tools/MarqueeTool.cpp
    src/selection/MarqueeCoverage.cpp src/selection/MarqueeCoverage.h
    src/tools/PenTool.cpp
    src/tools/PenPath.cpp src/tools/PenPath.h
    src/ImageHistogram.cpp
    src/ImageAlpha.cpp
    src/Document.cpp
    src/DocumentManager.cpp src/DocumentManager.h
    src/Layer.h
    src/render/LayerVisibility.h
    src/Document.h
    src/DocumentDirectAdjustments.cpp
    src/DocumentVectorMasks.cpp
    src/masks/VectorMask.cpp
    src/DocumentPortrait.cpp
    src/filters/portrait/PortraitDetector.cpp src/filters/portrait/PortraitRetouch.cpp
    src/DocumentPhotoLook.cpp
    src/DocumentAdjustments.cpp
    src/DocumentCompositor.cpp
    src/DocumentEditing.cpp
    src/DocumentClipboard.cpp
    src/editing/ImageClipboard.cpp src/editing/ImageClipboard.h
    src/DocumentOperations.cpp
    src/DocumentFilters.cpp
    src/DocumentFrequency.cpp
    src/DocumentIO.cpp
    src/storage/PsdReader.cpp
    src/storage/PsdReader.h
    src/DocumentLayerImport.cpp
    src/DocumentModel3D.cpp
    src/model3d/GlbImport.cpp
    src/model3d/ModelRender.cpp
    src/model3d/ModelPaint.cpp
    src/DocumentProjectPreview.cpp
    src/storage/ProjectPreview.cpp src/storage/ProjectPreview.h
    src/storage/ProjectPreviewScan.h
    src/storage/BinaryProject.cpp src/storage/BinaryProject.h src/storage/ProjectBinaryHeader.h
    src/storage/ProjectWriteDevice.cpp
    src/storage/ProjectWriteDevice.h
    src/storage/ProjectReadIndex.h
    src/storage/ProjectPayloadDevice.h
    src/storage/ProjectPng.cpp src/storage/ProjectPng.h
    src/storage/StreamingImageWriter.cpp
    src/storage/StreamingImageWriter.h
    src/storage/WebpExport.cpp src/storage/WebpExport.h
    src/RawImageReader.cpp
    src/filters/DenoiseModels.cpp
    src/filters/PhotoDenoise.cpp
    src/RawImageReader.h
    src/DocumentLayers.cpp
    src/DocumentLayerMerge.cpp
    src/DocumentAi.cpp
    src/ai/AiImageTypes.cpp src/ai/AiImageTypes.h
    src/ai/AiSettings.cpp src/ai/AiSettings.h
    src/ai/AiCredentialStore.cpp src/ai/AiCredentialStore.h
    src/ai/AiImageJob.cpp src/ai/AiImageJob.h src/ai/AiGradioJob.cpp
    src/ai/AiImageController.cpp src/ai/AiImageController.h
    src/ai/SurfaceGeometry.cpp src/ai/SurfaceGeometry.h
    src/ai/LocalSurfaceModel.cpp src/ai/LocalSurfaceModel.h
    src/ai/SurfaceObjectModel.cpp src/ai/SurfaceObjectModel.h
    src/ai/MeshyController.cpp src/ai/MeshyController.h
    src/DocumentPreview.cpp
    src/DocumentGpuPreview.cpp
    src/tools/BrushTool.cpp
    src/tools/FillTool.cpp
    src/tools/FloodFill.cpp
    src/tools/ColorFlood.cpp
    src/tools/ColorFlood.h
    src/tools/FloodFill.h
    src/tools/SelectionMove.cpp
    src/tools/SelectionMove.h
    src/tools/MagicEraserTool.cpp
    src/tools/ShapeTools.cpp
    src/tools/GradientTool.cpp
    src/tools/ToolLayerCreation.cpp
    src/tools/TextTool.cpp
    src/text/TextLayer.cpp
    src/tools/RetouchTools.cpp
    src/tools/SelectionTools.cpp
    src/selection/SelectionCommands.cpp
    src/selection/SelectionGeometry.cpp
    src/selection/SelectionCoverage.cpp
    src/selection/ColorSelection.cpp
    src/tools/SmartSelectionTools.cpp
    src/tools/StampTools.cpp
    src/tools/SmudgeTool.cpp
    src/tools/ColorReplacementTool.cpp
    src/tools/MixerBrushTool.cpp
    src/tools/RedEyeTool.cpp
    src/tools/HealingBrushTool.cpp
    src/tools/SpotHealingTool.cpp
    src/tools/PatchTool.cpp
    src/tools/RegionHealing.cpp
    src/tools/ContentAwareMoveTool.cpp
    src/tools/ContentFill.cpp
    src/tools/RemoveTool.cpp
    src/tools/HistoryBrushTool.cpp
    src/tools/ArtHistoryBrushTool.cpp
    src/tools/ToolInteraction.cpp
    src/tools/ToolController.cpp
    src/tools/ToolSettings.cpp
    src/tools/EyedropperTools.cpp
    src/tools/CropTools.cpp
    src/tools/LayerTransform.cpp
    src/tools/TransformTool.cpp
    src/tools/SliceTools.cpp
    src/tools/SliceDescriptionCache.cpp
    src/tools/SliceDescriptionCache.h
    src/ImageUtils.h
    src/ImageSampling.h
    src/ImageHistogram.h
    src/ImageAlpha.h
    src/filters/BlackWhiteFilter.cpp
    src/filters/BlackWhiteFilter.h
    src/filters/BlendMath.h
    src/filters/BrightnessContrastFilter.cpp
    src/filters/BrightnessContrastFilter.h
    src/filters/ChannelMixerFilter.cpp
    src/filters/ChannelMixerFilter.h
    src/filters/ColorFilter.cpp
    src/filters/ColorBalanceFilter.cpp
    src/filters/ColorFilter.h
    src/filters/ColorBalanceFilter.h
    src/filters/ColorLookupFilter.cpp
    src/filters/ColorLookupFilter.h
    src/filters/AdjustmentRecipe.h
    src/filters/AdobeXmp.cpp
    src/filters/ReferenceLook.cpp
    src/filters/RelightFilter.cpp
    src/filters/CurvesFilter.cpp
    src/filters/HueSaturationFilter.cpp
    src/filters/InvertFilter.cpp
    src/filters/ExposureFilter.cpp
    src/filters/VibranceFilter.cpp
    src/filters/CurvesFilter.h
    src/filters/HueSaturationFilter.h
    src/filters/InvertFilter.h
    src/filters/ExposureFilter.h
    src/filters/VibranceFilter.h
    src/filters/GradientMapFilter.cpp
    src/filters/GradientMapFilter.h
    src/filters/LightFilter.cpp
    src/filters/PhotoshopColor.cpp
    src/filters/PhotoshopLight.cpp
    src/filters/LightFilter.h
    src/filters/LevelsFilter.cpp
    src/filters/ToneMappingTable.cpp
    src/filters/LevelsFilter.h
    src/filters/ToneMappingTable.h
    src/filters/PhotoFilterFilter.cpp
    src/filters/PhotoFilterFilter.h
    src/filters/PosterizeFilter.cpp
    src/filters/PosterizeFilter.h
    src/filters/SelectiveColorFilter.cpp
    src/filters/SelectiveColorFilter.h
    src/filters/ThresholdFilter.cpp
    src/filters/ThresholdFilter.h
)
qt_add_resources(photocrap_core portrait_model PREFIX "/portrait" BASE src/filters/portrait
    FILES src/filters/portrait/yunet.onnx src/filters/portrait/LICENSE)
qt_add_resources(photocrap_core photoshop_calibration PREFIX "/psd" BASE src/filters/calibration
    FILES src/filters/calibration/color-controls.png src/filters/calibration/color-balance.png)
target_link_libraries(photocrap_core PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Concurrent)
target_link_libraries(photocrap_core PRIVATE qt6keychain photocrap_libraw photocrap_raw_zlib photocrap_png_codec photocrap_zstd
    photocrap_jpeg_codec webp meshoptimizer)
target_include_directories(photocrap_core PUBLIC src)
include(cmake/SurfaceOnnxRuntime.cmake)
if(APPLE)
    target_sources(photocrap_core PRIVATE src/model3d/ModelPreviewMetal.mm)
    set_source_files_properties(src/model3d/ModelPreviewMetal.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(photocrap_core PRIVATE "-framework Metal")
endif()
if(APPLE AND PHOTOCRAP_ENABLE_ACCELERATE)
    target_compile_definitions(photocrap_core PRIVATE PHOTOCRAP_USE_ACCELERATE)
    target_link_libraries(photocrap_core PRIVATE "-framework Accelerate")
endif()

add_library(photocrap_mcp_protocol STATIC src/mcp/McpProtocol.cpp src/mcp/McpProtocol.h src/mcp/McpStdio.cpp)
target_link_libraries(photocrap_mcp_protocol PUBLIC Qt6::Core Qt6::Network)
target_include_directories(photocrap_mcp_protocol PUBLIC src)
qt_add_executable(photocrap_mcp src/mcp/main.cpp)
set_target_properties(photocrap_mcp PROPERTIES OUTPUT_NAME photocrap-mcp
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mcp")
target_link_libraries(photocrap_mcp PRIVATE photocrap_mcp_protocol)
target_compile_definitions(photocrap_mcp PRIVATE PHOTOCRAP_VERSION="${PROJECT_VERSION}")
if(APPLE)
    set_target_properties(photocrap_mcp PROPERTIES INSTALL_RPATH "@executable_path/../Frameworks")
elseif(UNIX)
    set_target_properties(photocrap_mcp PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
endif()

qt_add_executable(PhotoCrap
    src/Application.h
    src/main.cpp
    src/ToolInput.cpp src/ToolInput.h
    src/CanvasItem.cpp src/CanvasItem.h src/CanvasRendering.cpp
    src/CropShadeItem.cpp src/CropShadeItem.h
    src/DashedGuideItem.cpp src/DashedGuideItem.h
    src/render/DashedGuideNode.cpp src/render/DashedGuideNode.h
    src/text/TextEditorController.cpp src/text/TextEditorController.h
    src/controls/ValueScrubber.cpp src/controls/ValueScrubber.h
    src/render/CropShade.cpp src/render/CropShade.h
    src/render/HistogramGeometry.cpp src/render/HistogramGeometry.h
    src/render/CurvesGeometry.cpp src/render/CurvesGeometry.h
    src/render/PenBandGeometry.cpp src/render/PenBandGeometry.h
    src/render/CanvasFonts.h
    src/render/CropShadeNode.cpp src/render/CropShadeNode.h
    src/render/ToneMappingNode.cpp src/render/ToneMappingNode.h
    src/render/DisplayPyramidPass.cpp src/render/DisplayPyramidPass.h
    src/render/LayerStackNode.cpp src/render/LayerStackNode.h src/render/LayerStack.h
    src/render/SpatialFilterPass.cpp src/render/SpatialFilterPass.h src/render/SpatialFilterSettings.h
    src/render/SelectionOutlineNode.cpp src/render/SelectionOutlineNode.h
    src/render/RegionOverlayNode.cpp src/render/RegionOverlayNode.h
    src/render/PatchPreviewNode.cpp src/render/PatchPreviewNode.h
    src/render/ClippedOverlayNode.cpp src/render/ClippedOverlayNode.h
    src/ShortcutManager.cpp src/ShortcutManager.h
    src/LanguageManager.cpp src/LanguageManager.h
    src/RecentFilesManager.cpp src/RecentFilesManager.h
    src/WorkspaceSettings.cpp src/WorkspaceSettings.h
    src/UpdateChecker.cpp src/UpdateChecker.h
    src/mcp/McpHost.cpp src/mcp/McpHost.h
)
add_dependencies(PhotoCrap photocrap_mcp)
target_link_libraries(PhotoCrap PRIVATE photocrap_mcp_protocol)
add_custom_command(TARGET PhotoCrap POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:photocrap_mcp>" "$<TARGET_FILE_DIR:PhotoCrap>/$<TARGET_FILE_NAME:photocrap_mcp>"
    VERBATIM)
if(APPLE)
    # Intel linkers can leave the helper unsigned. Seal the copy before the
    # outer bundle is signed in MacQuickLook.cmake, including incremental builds.
    set_property(TARGET PhotoCrap APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:photocrap_mcp>")
    add_custom_command(TARGET PhotoCrap POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - "$<TARGET_FILE_DIR:PhotoCrap>/$<TARGET_FILE_NAME:photocrap_mcp>"
        VERBATIM)
endif()
qt_add_shaders(PhotoCrap canvas_tone_shaders
    BATCHABLE
    PREFIX "/PhotoCrap"
    FILES src/render/shaders/tone.vert src/render/shaders/tone.frag
        src/render/shaders/selection.vert src/render/shaders/selection.frag
        src/render/shaders/dashedguide.vert src/render/shaders/dashedguide.frag
        src/render/shaders/crop.vert src/render/shaders/crop.frag
        src/render/shaders/samplingring.vert src/render/shaders/samplingring.frag
        src/render/shaders/colorwheelshade.vert src/render/shaders/colorwheelshade.frag
        src/render/shaders/brushtippreview.vert src/render/shaders/brushtippreview.frag
        src/render/shaders/brushcursor.vert src/render/shaders/brushcursor.frag
)
qt_add_shaders(PhotoCrap stack_shaders
    PREFIX "/PhotoCrap"
    GLSL "330,300es"
    FILES src/render/shaders/stack.vert src/render/shaders/stack_tonal.vert src/render/shaders/stack.frag src/render/shaders/spatial.frag
        src/render/shaders/pyramid.vert src/render/shaders/pyramid.frag
)
qt_add_shaders(PhotoCrap stack_color_only_shader
    PREFIX "/PhotoCrap"
    GLSL "330,300es"
    DEFINES "STACK_COLOR_ONLY=1"
    FILES src/render/shaders/stack.frag
    OUTPUTS src/render/shaders/stack_color_only.frag.qsb
)
if(TARGET Qt6::GuiPrivate AND Qt6_VERSION VERSION_GREATER_EQUAL 6.6)
    target_link_libraries(PhotoCrap PRIVATE Qt6::GuiPrivate)
    target_compile_definitions(PhotoCrap PRIVATE PHOTOCRAP_RHI_STACK)
endif()
if(APPLE)
    target_sources(PhotoCrap PRIVATE
        src/MacToolCursor.h src/MacToolCursor.mm
        packaging/macos/PhotoCrap.icns
    )
    target_link_libraries(PhotoCrap PRIVATE "-framework AppKit")
    set_source_files_properties(packaging/macos/PhotoCrap.icns PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources"
    )
elseif(WIN32)
    target_sources(PhotoCrap PRIVATE packaging/windows/PhotoCrap.rc)
    qt_add_resources(PhotoCrap windows_icon PREFIX "/icons" BASE packaging/windows
                     FILES packaging/windows/PhotoCrap.ico)
    add_library(PhotoCrapThumbnail MODULE src/windows/ProjectThumbnail.cpp
                packaging/windows/ProjectThumbnail.def)
    set_target_properties(PhotoCrapThumbnail PROPERTIES PREFIX "" AUTOMOC OFF AUTOUIC OFF)
    # Explorer's isolated host cannot search the application's DLL directory.
    set_property(TARGET PhotoCrapThumbnail PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    if(MINGW)
        target_link_options(PhotoCrapThumbnail PRIVATE -static)
    endif()
    target_link_libraries(PhotoCrapThumbnail PRIVATE ole32 shlwapi windowscodecs gdi32 uuid)
endif()
# Homebrew exposes QML plugins through relative symlinks. Scan the real module
# directory so Qt's deploy step copies binaries, not links into the Cellar.
set(photocrap_qml_import_paths "")
if(APPLE)
    file(REAL_PATH "${Qt6Qml_DIR}/Qt6QmlConfig.cmake" photocrap_qml_config)
    get_filename_component(photocrap_qml_config_dir "${photocrap_qml_config}" DIRECTORY)
    get_filename_component(photocrap_qml_prefix "${photocrap_qml_config_dir}/../../.." ABSOLUTE)
    if(EXISTS "${photocrap_qml_prefix}/share/qt/qml/QtQuick/qmldir")
        list(APPEND photocrap_qml_import_paths "${photocrap_qml_prefix}/share/qt/qml")
    endif()
endif()
target_compile_definitions(PhotoCrap PRIVATE PHOTOCRAP_VERSION="${PROJECT_VERSION}")

qt_add_qml_module(PhotoCrap
    URI PhotoCrap VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/qml/PhotoCrap"
    IMPORT_PATH ${photocrap_qml_import_paths}
    QML_FILES
        qml/Main.qml
        qml/Studio.js
        qml/Model3DPanel.qml
        qml/TransformMenu.qml
        qml/TransformOptions.qml
        qml/TransformOverlay.qml
        qml/ScrubLabel.qml
        qml/ScratchCachePreferences.qml
        qml/AiTextField.qml
        qml/AiActionButton.qml
        qml/AiProviderList.qml
        qml/QwenParameters.qml
        qml/AiPreferences.qml
        qml/McpPreferences.qml
        qml/AiImageDialog.qml
        qml/AiProgressPanel.qml
        qml/MeshyDialog.qml
        qml/MeshyProgress.qml
        qml/DialogActionButton.qml
        qml/DockablePanel.qml
        qml/IconButton.qml
        qml/ToolIcon.qml
        qml/MixerBrushOptions.qml
        qml/RedEyeOptions.qml
        qml/HealingBrushOptions.qml
        qml/SpotHealingOptions.qml
        qml/PatchOptions.qml
        qml/PathsPanel.qml
        qml/PathThumbnail.qml
        qml/PenOptions.qml
        qml/SelectionOptions.qml
        qml/GradientOptions.qml
        qml/FillOptions.qml
        qml/GradientGuide.qml
        qml/ColorSelectionPreview.qml
        qml/ColorSelectionDialog.qml
        qml/SelectionMenu.qml
        qml/SelectionModifyDialog.qml
        qml/PenOverlay.qml
        qml/PenCurve.qml
        qml/PenRubberBand.qml
        qml/PenRubberGuide.qml
        qml/PenHandles.qml
        qml/PenHandleGuides.qml
        qml/LassoGuide.qml
        qml/LassoSolidGuide.qml
        qml/ContentAwareMoveOptions.qml
        qml/RemoveOptions.qml
        qml/HistoryBrushOptions.qml
        qml/ArtHistoryBrushOptions.qml
        qml/EyedropperOptions.qml
        qml/EyedropperButton.qml
        qml/RulerOptions.qml
        qml/RulerOverlay.qml
        qml/SamplingRing.qml
        qml/BrushCursor.qml
        qml/CropOptions.qml
        qml/TextTypographyPanel.qml
        qml/TextLayerEditor.qml
        qml/CropOverlay.qml
        qml/CropGuides.qml
        qml/GpuGuideShape.qml
        qml/ScreenOverlayBounds.qml
        qml/RulerGuides.qml
        qml/ScreenOverlayCanvas.qml
        qml/SliceOptions.qml
        qml/SliceOverlay.qml
        qml/SliceGuides.qml
        qml/SliceDraft.qml
        qml/HistogramChart.qml
        qml/HistogramGraph.qml
        qml/ViewportRuler.qml
        qml/InformationPanel.qml
        qml/PanelTitle.qml
        qml/TrashIcon.qml
        qml/ContextMenuItem.qml
        qml/LayerContextMenu.qml
        qml/LayerImageDropArea.qml
        qml/DocumentImageDropArea.qml
        qml/MaskContextMenu.qml
        qml/MenuVisibility.js
        qml/DarkMenu.qml
        qml/DarkMenuItem.qml
        qml/PortraitRetouchPanel.qml
        qml/MovableDialogHeader.qml
        qml/DarkSlider.qml
        qml/DarkSpinBox.qml
        qml/CurveInterpolation.js
        qml/CurvesChart.qml
        qml/CurvesGraph.qml
        qml/CurvesEditor.qml
        qml/ColorEditor.qml
        qml/ColorLookupEditor.qml
        qml/ColorBalanceEditor.qml
        qml/BlackWhiteEditor.qml
        qml/PresetComboBox.qml
        qml/ChannelMixerEditor.qml
        qml/ColorWheelShade.qml
        qml/BrushTipPreview.qml
        qml/GradientMapEditor.qml
        qml/FrequencySeparationEditor.qml
        qml/LightEditor.qml
        qml/RelightEditor.qml
        qml/RelightHandles.qml
        qml/LayerPropertiesActions.qml
        qml/LevelsChart.qml
        qml/LevelsGraph.qml
        qml/LevelsEditor.qml
        qml/PhotoFilterEditor.qml
        qml/PosterizeEditor.qml
        qml/SelectiveColorEditor.qml
        qml/ThresholdGraph.qml
        qml/ThresholdHistogram.qml
        qml/ThresholdEditor.qml
)
qt_add_translations(PhotoCrap
    TS_FILES translations/PhotoCrap_en.ts
    RESOURCE_PREFIX "/i18n"
)
target_link_libraries(PhotoCrap PRIVATE photocrap_core Qt6::Quick Qt6::Qml Qt6::QuickControls2)
set_target_properties(PhotoCrap PROPERTIES
    MACOSX_BUNDLE TRUE WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE_GUI_IDENTIFIER org.photocrap.editor
    MACOSX_BUNDLE_BUNDLE_NAME "PhotoCrap"
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE_ICON_FILE "PhotoCrap.icns"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in"
)
if(MSVC)
    target_compile_options(photocrap_core PRIVATE /W4 /utf-8)
    target_compile_options(PhotoCrap PRIVATE /utf-8)
else()
    target_compile_options(photocrap_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    target_sources(PhotoCrap PRIVATE tests/UiSmoke.h)
    if(APPLE)
        target_sources(PhotoCrap PRIVATE tests/MacApplicationMenuTest.h tests/MacApplicationMenuTest.mm
            tests/MacToolCursorTest.h tests/MacToolCursorTest.mm)
        add_test(NAME macos_tool_cursors COMMAND PhotoCrap --smoke-test --native-cursor-test)
        add_test(NAME macos_pen_input COMMAND PhotoCrap --smoke-test --native-pen-test)
        set_tests_properties(macos_pen_input PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=cocoa;QT_QUICK_BACKEND=software"
            TIMEOUT 30
        )
        set_tests_properties(macos_tool_cursors PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=cocoa;QT_QUICK_BACKEND=software"
            TIMEOUT 30
        )
        add_test(NAME macos_preferences COMMAND PhotoCrap --smoke-test --native-menu-test)
        set_tests_properties(macos_preferences PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=cocoa;QT_QUICK_BACKEND=software"
            TIMEOUT 30
        )
    endif()
    target_compile_definitions(PhotoCrap PRIVATE PHOTOCRAP_TESTING)
    target_link_libraries(PhotoCrap PRIVATE Qt6::Test)
    qt_add_executable(photocrap_mcp_tests tests/McpTest.cpp src/mcp/McpHost.cpp src/mcp/McpHost.h)
    target_link_libraries(photocrap_mcp_tests PRIVATE photocrap_core photocrap_mcp_protocol Qt6::Test)
    target_compile_definitions(photocrap_mcp_tests PRIVATE PHOTOCRAP_MCP_HELPER="$<TARGET_FILE:photocrap_mcp>")
    target_compile_definitions(photocrap_mcp_tests PRIVATE
        PHOTOCRAP_MCP_SDK_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_client_smoke.py")
    add_dependencies(photocrap_mcp_tests photocrap_mcp)
    add_test(NAME mcp COMMAND photocrap_mcp_tests)
    set_tests_properties(mcp PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    add_test(NAME mcp_ui COMMAND PhotoCrap --smoke-test --mcp-ui-test)
    set_tests_properties(mcp_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    qt_add_executable(photocrap_update_tests tests/UpdateCheckerTest.cpp
        src/UpdateChecker.cpp src/UpdateChecker.h)
    target_include_directories(photocrap_update_tests PRIVATE src)
    target_link_libraries(photocrap_update_tests PRIVATE Qt6::Core Qt6::Network Qt6::Test)
    add_test(NAME update_checker COMMAND photocrap_update_tests)
    set_tests_properties(update_checker PROPERTIES TIMEOUT 30)
    add_test(NAME update_ui COMMAND PhotoCrap --smoke-test --update-ui-test)
    set_tests_properties(update_ui PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    qt_add_executable(photocrap_tests
        tests/DocumentTest.cpp
        src/ShortcutManager.cpp src/ShortcutManager.h
        src/RecentFilesManager.cpp src/RecentFilesManager.h
        src/WorkspaceSettings.cpp src/WorkspaceSettings.h
    )
    target_link_libraries(photocrap_tests PRIVATE photocrap_core Qt6::Test)
    if(APPLE AND PHOTOCRAP_ENABLE_ACCELERATE)
        target_compile_definitions(photocrap_tests PRIVATE PHOTOCRAP_TEST_ACCELERATE)
    endif()
    add_test(NAME document COMMAND photocrap_tests)
    qt_add_executable(photocrap_project_write_tests tests/ProjectWriteTest.cpp)
    target_link_libraries(photocrap_project_write_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME project_writer COMMAND photocrap_project_write_tests)
    set_tests_properties(project_writer PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_text_tests tests/TextToolTest.cpp)
    target_link_libraries(photocrap_text_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME text_tools COMMAND photocrap_text_tests -o -,txt -o text-tools.txt,txt)
    set_tests_properties(text_tools PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

    qt_add_executable(photocrap_slice_cache_tests tests/SliceDescriptionCacheTest.cpp)
    target_link_libraries(photocrap_slice_cache_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME slice_cache COMMAND photocrap_slice_cache_tests)
    set_tests_properties(slice_cache PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    qt_add_executable(photocrap_crop_shade_tests tests/CropShadeTest.cpp src/render/CropShade.cpp)
    target_include_directories(photocrap_crop_shade_tests PRIVATE src)
    target_link_libraries(photocrap_crop_shade_tests PRIVATE Qt6::Gui Qt6::Test)
    add_test(NAME crop_shade COMMAND photocrap_crop_shade_tests)
    set_tests_properties(crop_shade PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_native_healing_tests tests/NativeHealingTest.cpp)
    target_link_libraries(photocrap_native_healing_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME native_healing COMMAND photocrap_native_healing_tests)
    set_tests_properties(native_healing PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(photocrap_content_move_tests tests/ContentMoveFinalizationTest.cpp)
    target_link_libraries(photocrap_content_move_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME content_move COMMAND photocrap_content_move_tests)
    set_tests_properties(content_move PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(photocrap_removal_tests tests/RemovalFinalizationTest.cpp)
    target_link_libraries(photocrap_removal_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME removal COMMAND photocrap_removal_tests)
    set_tests_properties(removal PROPERTIES TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(photocrap_magic_coverage_tests tests/MagicEraserCoverageTest.cpp)
    target_link_libraries(photocrap_magic_coverage_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME magic_eraser_coverage COMMAND photocrap_magic_coverage_tests)
    set_tests_properties(magic_eraser_coverage PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(photocrap_gpu_tone_tests tests/GpuTonePreviewTest.cpp)
    target_link_libraries(photocrap_gpu_tone_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME gpu_tone_preview COMMAND photocrap_gpu_tone_tests)
    # These data-driven suites cover hundreds of async preview combinations.
    # Keep their per-assertion deadlines and allow headroom on hosted runners.
    set_tests_properties(gpu_tone_preview PROPERTIES TIMEOUT 90)
    qt_add_executable(photocrap_gpu_conditional_tests tests/GpuConditionalBlendPreviewTest.cpp)
    target_link_libraries(photocrap_gpu_conditional_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME gpu_conditional_blend_preview COMMAND photocrap_gpu_conditional_tests)
    set_tests_properties(gpu_conditional_blend_preview PROPERTIES TIMEOUT 90)
    qt_add_executable(photocrap_gpu_dissolve_tests tests/GpuDissolvePreviewTest.cpp)
    target_link_libraries(photocrap_gpu_dissolve_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME gpu_dissolve_preview COMMAND photocrap_gpu_dissolve_tests)
    set_tests_properties(gpu_dissolve_preview PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_histogram_tests tests/ImageHistogramTest.cpp)
    target_link_libraries(photocrap_histogram_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME image_histogram COMMAND photocrap_histogram_tests)
    set_tests_properties(image_histogram PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 45)
    qt_add_executable(photocrap_display_level_tests tests/DisplayLevelTest.cpp)
    target_link_libraries(photocrap_display_level_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME display_level COMMAND photocrap_display_level_tests)
    set_tests_properties(display_level PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_tile_snapshot_tests tests/TileSnapshotTest.cpp)
    target_link_libraries(photocrap_tile_snapshot_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME tile_snapshot COMMAND photocrap_tile_snapshot_tests)
    set_tests_properties(tile_snapshot PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_graphics_budget_tests tests/GraphicsBudgetTest.cpp)
    target_link_libraries(photocrap_graphics_budget_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME graphics_budget COMMAND photocrap_graphics_budget_tests)
    qt_add_executable(photocrap_tile_cache_tests tests/TileCacheTest.cpp)
    target_link_libraries(photocrap_tile_cache_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME tile_cache COMMAND photocrap_tile_cache_tests)
    set_tests_properties(tile_cache PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_selection_mesh_tests tests/SelectionMeshTest.cpp)
    target_link_libraries(photocrap_selection_mesh_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME selection_mesh COMMAND photocrap_selection_mesh_tests)
    set_tests_properties(selection_mesh PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_region_mesh_tests tests/RegionMeshTest.cpp)
    target_link_libraries(photocrap_region_mesh_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME region_mesh COMMAND photocrap_region_mesh_tests)
    set_tests_properties(region_mesh PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_patch_mesh_tests tests/PatchMeshTest.cpp)
    target_link_libraries(photocrap_patch_mesh_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME patch_mesh COMMAND photocrap_patch_mesh_tests)
    set_tests_properties(patch_mesh PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_scratch_tests tests/ScratchImageCacheTest.cpp)
    target_link_libraries(photocrap_scratch_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME scratch_cache COMMAND photocrap_scratch_tests)
    set_tests_properties(scratch_cache PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_operation_tests tests/DocumentOperationsTest.cpp)
    target_link_libraries(photocrap_operation_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME display_pyramid COMMAND PhotoCrap --smoke-test --display-pyramid-test)
    set_tests_properties(display_pyramid PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 45)
    add_test(NAME operation_progress COMMAND PhotoCrap --smoke-test --operation-test)
    set_tests_properties(operation_progress PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 90)
    add_test(NAME document_operations COMMAND photocrap_operation_tests)
    set_tests_properties(document_operations PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    qt_add_executable(photocrap_tiled_tests tests/TiledImageTest.cpp)
    target_link_libraries(photocrap_tiled_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME tiled_image COMMAND photocrap_tiled_tests)
    set_tests_properties(tiled_image PROPERTIES TIMEOUT 30)
    qt_add_executable(photocrap_mask_adjustments_tests tests/MaskAdjustmentsTest.cpp)
    target_link_libraries(photocrap_mask_adjustments_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME mask_adjustments COMMAND photocrap_mask_adjustments_tests)
    set_tests_properties(mask_adjustments PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 180)
    qt_add_executable(photocrap_pen_shape_tests tests/PenShapeTest.cpp)
    target_link_libraries(photocrap_pen_shape_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME pen_shape COMMAND photocrap_pen_shape_tests)
    set_tests_properties(pen_shape PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    qt_add_executable(photocrap_pen_tests tests/PenToolTest.cpp)
    target_link_libraries(photocrap_pen_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME pen_tool COMMAND photocrap_pen_tests)
    set_tests_properties(pen_tool PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    qt_add_executable(photocrap_mixer_tests tests/MixerBrushTest.cpp)
    target_link_libraries(photocrap_mixer_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME mixer_brush COMMAND photocrap_mixer_tests)
    set_tests_properties(mixer_brush PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    qt_add_executable(photocrap_marquee_tests tests/MarqueeTest.cpp)
    target_link_libraries(photocrap_marquee_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME marquee COMMAND photocrap_marquee_tests)
    set_tests_properties(marquee PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    qt_add_executable(photocrap_file_open_tests tests/ApplicationFileOpenTest.cpp)
    target_include_directories(photocrap_file_open_tests PRIVATE src)
    target_link_libraries(photocrap_file_open_tests PRIVATE Qt6::Gui Qt6::Test)
    add_test(NAME application_file_open COMMAND photocrap_file_open_tests)
    set_tests_properties(application_file_open PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 15)
    if(WIN32)
        # Run after NSIS installation so the test exercises the real shell registrations.
        qt_add_executable(photocrap_explorer_tests tests/WindowsExplorerTest.cpp)
        target_link_libraries(photocrap_explorer_tests PRIVATE photocrap_core Qt6::Test
                              shell32 ole32 gdi32)
    endif()
    qt_add_executable(photocrap_project_preview_tests tests/ProjectPreviewTest.cpp)
    target_link_libraries(photocrap_project_preview_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME project_preview COMMAND photocrap_project_preview_tests)
    set_tests_properties(project_preview PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    qt_add_executable(photocrap_binary_project_tests tests/BinaryProjectTest.cpp)
    target_link_libraries(photocrap_binary_project_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME binary_project COMMAND photocrap_binary_project_tests)
    set_tests_properties(binary_project PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    qt_add_executable(photocrap_documents_tests tests/DocumentManagerTest.cpp)
    target_link_libraries(photocrap_documents_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME documents COMMAND photocrap_documents_tests)
    set_tests_properties(documents PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME documents_ui COMMAND PhotoCrap --smoke-test --documents-test)
    set_tests_properties(documents_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    qt_add_executable(photocrap_gradio_tests tests/AiGradioTest.cpp)
    target_link_libraries(photocrap_gradio_tests PRIVATE photocrap_core Qt6::Test Qt6::Network)
    add_test(NAME ai_gradio COMMAND photocrap_gradio_tests)
    set_tests_properties(ai_gradio PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    qt_add_executable(photocrap_ai_tests tests/AiImageTest.cpp)
    target_link_libraries(photocrap_ai_tests PRIVATE photocrap_core Qt6::Test Qt6::Network)
    add_test(NAME ai_images COMMAND photocrap_ai_tests)
    set_tests_properties(ai_images PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 180)
    qt_add_executable(photocrap_layer_import_tests tests/LayerImportTest.cpp)
    target_link_libraries(photocrap_layer_import_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME layer_import COMMAND photocrap_layer_import_tests)
    add_test(NAME layer_import_ui COMMAND PhotoCrap --smoke-test --layer-import-test)
    add_test(NAME document_drop_ui COMMAND PhotoCrap --smoke-test --document-drop-test)
    set_tests_properties(document_drop_ui PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 40)
    set_tests_properties(layer_import layer_import_ui PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 40)
    qt_add_executable(photocrap_layer_merge_tests tests/LayerMergeTest.cpp)
    target_link_libraries(photocrap_layer_merge_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME layer_merge COMMAND photocrap_layer_merge_tests)
    set_tests_properties(layer_merge PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 45)
    qt_add_executable(photocrap_clipboard_tests tests/ClipboardTest.cpp)
    target_link_libraries(photocrap_clipboard_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME clipboard COMMAND photocrap_clipboard_tests)
    set_tests_properties(clipboard PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 45)
    qt_add_executable(photocrap_selection_tests tests/SelectionTest.cpp)
    target_link_libraries(photocrap_selection_tests PRIVATE photocrap_core Qt6::Test)
    add_test(NAME selection COMMAND photocrap_selection_tests)
    set_tests_properties(selection PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 45)
    add_test(NAME file_dialog_fallback COMMAND PhotoCrap --smoke-test --file-dialog-test)
    set_tests_properties(file_dialog_fallback PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 25)
    add_test(NAME tone_render COMMAND PhotoCrap --smoke-test --tone-render-test)
    set_tests_properties(tone_render PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME preset_preview COMMAND PhotoCrap --smoke-test --preset-preview-test)
    set_tests_properties(preset_preview PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME canvas_render COMMAND PhotoCrap --smoke-test --canvas-render-test)
    add_test(NAME stack_render COMMAND PhotoCrap --smoke-test --stack-render-test)
    add_test(NAME spatial_render COMMAND PhotoCrap --smoke-test --spatial-render-test)
    set_tests_properties(spatial_render PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 60)
    set_tests_properties(stack_render PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 90)
    set_tests_properties(canvas_render PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 90)
    add_test(NAME measurement_overlay COMMAND PhotoCrap --smoke-test --measurement-overlay-test)
    set_tests_properties(measurement_overlay PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 20)
    add_test(NAME brush_cursor COMMAND PhotoCrap --smoke-test --brush-cursor-test)
    set_tests_properties(brush_cursor PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 20)
    add_test(NAME pen_overlay COMMAND PhotoCrap --smoke-test --pen-overlay-test)
    set_tests_properties(pen_overlay PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 25)
    add_test(NAME lasso_guide COMMAND PhotoCrap --smoke-test --lasso-guide-test)
    set_tests_properties(lasso_guide PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME slice_overlay COMMAND PhotoCrap --smoke-test --slice-overlay-test)
    set_tests_properties(slice_overlay PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME crop_overlay COMMAND PhotoCrap --smoke-test --crop-overlay-test)
    set_tests_properties(crop_overlay PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME tool_layers COMMAND PhotoCrap --smoke-test --tool-layer-test)
    set_tests_properties(tool_layers PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME histogram_render COMMAND PhotoCrap --smoke-test --histogram-render-test)
    set_tests_properties(histogram_render PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 25)
    add_test(NAME viewport_ruler COMMAND PhotoCrap --smoke-test --viewport-ruler-test)
    set_tests_properties(viewport_ruler PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 25)
    add_test(NAME threshold_graph COMMAND PhotoCrap --smoke-test --threshold-graph-test)
    set_tests_properties(threshold_graph PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 25)
    add_test(NAME levels_graph COMMAND PhotoCrap --smoke-test --levels-graph-test)
    set_tests_properties(levels_graph PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 25)
    add_test(NAME curves_graph COMMAND PhotoCrap --smoke-test --curves-graph-test)
    set_tests_properties(curves_graph PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME color_wheel COMMAND PhotoCrap --smoke-test --color-wheel-test)
    set_tests_properties(color_wheel PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME brush_tip_preview COMMAND PhotoCrap --smoke-test --brush-tip-preview-test)
    set_tests_properties(brush_tip_preview PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME marquee_ui COMMAND PhotoCrap --smoke-test --marquee-test)
    set_tests_properties(marquee_ui PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME brush_settings COMMAND PhotoCrap --smoke-test --brush-settings-test)
    set_tests_properties(brush_settings PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME mixer_ui COMMAND PhotoCrap --smoke-test --mixer-test)
    set_tests_properties(mixer_ui PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME ai_ui COMMAND PhotoCrap --smoke-test --ai-image-test)
    set_tests_properties(ai_ui PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 30)
    add_test(NAME qml_smoke COMMAND PhotoCrap --smoke-test)
    add_test(NAME pen_stroke COMMAND PhotoCrap --smoke-test --pen-stroke-test)
    set_tests_properties(pen_stroke PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_SCALE_FACTOR=1"
        TIMEOUT 30)
    add_test(NAME shutdown_discard COMMAND PhotoCrap --smoke-test --shutdown-test)
    add_test(NAME shutdown_save COMMAND PhotoCrap --smoke-test --shutdown-test --shutdown-save)
    add_test(NAME shutdown_clean COMMAND PhotoCrap --smoke-test --shutdown-test --shutdown-clean)
    set_tests_properties(document qml_smoke shutdown_discard shutdown_save shutdown_clean PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software"
    )
    # The engine suite includes multiple independent full-resolution async
    # deadlines; its aggregate timeout must be greater than their sum.
    set_tests_properties(document PROPERTIES TIMEOUT 180)
    # This combines many UI scenarios in one process. Native Intel runners
    # already need about a minute for the full suite, before load variation.
    set_tests_properties(qml_smoke PROPERTIES TIMEOUT 120)
    set_tests_properties(shutdown_discard shutdown_save shutdown_clean PROPERTIES TIMEOUT 15)
    if(WIN32 AND "$ENV{QT_QPA_FONTDIR}" STREQUAL "")
        # Qt offscreen uses FreeType rather than the native Windows font database.
        # Without a font directory it compares placeholder boxes instead of text.
        file(TO_CMAKE_PATH "$ENV{WINDIR}/Fonts" photocrap_test_font_dir)
        if(IS_DIRECTORY "${photocrap_test_font_dir}")
            get_property(photocrap_tests DIRECTORY PROPERTY TESTS)
            foreach(photocrap_test IN LISTS photocrap_tests)
                set_property(TEST ${photocrap_test} APPEND PROPERTY ENVIRONMENT
                    "QT_QPA_FONTDIR=${photocrap_test_font_dir}")
            endforeach()
        endif()
    endif()
endif()

include(GNUInstallDirs)
if(TARGET photocrap_onnx_runtime)
    include(cmake/DenoiseModels.cmake)
    photocrap_install_onnx_runtime()
endif()
include(cmake/MacQuickLook.cmake)
if(WIN32)
    install(TARGETS PhotoCrapThumbnail LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(TARGETS PhotoCrap BUNDLE DESTINATION . RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(APPLE)
    install(TARGETS photocrap_mcp RUNTIME DESTINATION PhotoCrap.app/Contents/MacOS)
    set(photocrap_mcp_deploy_options DEPLOY_TOOL_OPTIONS "-executable=PhotoCrap.app/Contents/MacOS/photocrap-mcp")
else()
    install(TARGETS photocrap_mcp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
qt_generate_deploy_qml_app_script(TARGET PhotoCrap OUTPUT_SCRIPT deploy_script NO_UNSUPPORTED_PLATFORM_ERROR
    ${photocrap_mcp_deploy_options})
install(SCRIPT ${deploy_script})
if(APPLE)
    install(SCRIPT cmake/MacBundleArchitecture.cmake)
endif()
photocrap_install_raw_sources()
photocrap_install_png_license()
photocrap_install_jpeg_license()
photocrap_install_webp_license()
photocrap_install_keychain_license()
if(APPLE)
    set(cgltf_license_dir "PhotoCrap.app/Contents/Resources/third-party/cgltf")
elseif(WIN32)
    set(cgltf_license_dir "third-party/cgltf")
else()
    set(cgltf_license_dir "${CMAKE_INSTALL_DATADIR}/PhotoCrap/third-party/cgltf")
endif()
install(FILES src/model3d/LICENSE.cgltf DESTINATION "${cgltf_license_dir}" RENAME LICENSE)
get_filename_component(model_license_dir "${cgltf_license_dir}" DIRECTORY)
install(FILES packaging/licenses/RawNIND.txt packaging/licenses/NAFNet.txt
    DESTINATION "${model_license_dir}/denoise")
install(FILES "${photocrap_meshoptimizer_SOURCE_DIR}/LICENSE.md"
    DESTINATION "${model_license_dir}/meshoptimizer")
if(APPLE)
    # Qt's deployment step adds frameworks, plugins and QML resources after
    # the executable has received its linker signature. Seal the completed
    # bundle so macOS does not terminate it with CODESIGNING/Invalid Page.
    install(CODE [=[
        set(photocrap_app "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/PhotoCrap.app")
        execute_process(
            COMMAND /usr/bin/codesign --force --deep --preserve-metadata=entitlements --sign - "${photocrap_app}"
            RESULT_VARIABLE photocrap_codesign_result
            ERROR_VARIABLE photocrap_codesign_error
        )
        if(NOT photocrap_codesign_result EQUAL 0)
            message(FATAL_ERROR
                "Failed to seal ${photocrap_app}: ${photocrap_codesign_error}")
        endif()
    ]=])
endif()
set(CPACK_PACKAGE_NAME "PhotoCrap")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_VENDOR "PhotoCrap")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Cross-platform Qt 6 image editor")
set(photocrap_package_processor "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    list(LENGTH CMAKE_OSX_ARCHITECTURES photocrap_package_arch_count)
    if(photocrap_package_arch_count EQUAL 1)
        set(photocrap_package_processor "${CMAKE_OSX_ARCHITECTURES}")
    else()
        set(photocrap_package_processor "universal2")
    endif()
endif()
set(CPACK_PACKAGE_FILE_NAME
    "PhotoCrap-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${photocrap_package_processor}")
set(CPACK_PACKAGE_CHECKSUM SHA256)
if(APPLE)
    # Produces a drag-and-drop DMG containing the fully deployed .app bundle.
    set(CPACK_GENERATOR "DragNDrop")
elseif(WIN32)
    # Publish both a conventional NSIS installer and a portable ZIP. Both
    # contain PhotoCrap.exe, Qt DLLs, plugins and QML imports.
    set(CPACK_GENERATOR "NSIS;ZIP")
    set(CPACK_NSIS_DISPLAY_NAME "PhotoCrap")
    set(CPACK_NSIS_PACKAGE_NAME "PhotoCrap")
    set(CPACK_NSIS_MUI_ICON "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/PhotoCrap.ico")
    set(CPACK_NSIS_MUI_UNIICON "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/PhotoCrap.ico")
    set(CPACK_NSIS_INSTALL_ROOT "$PROGRAMFILES64")
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
    set(CPACK_NSIS_MODIFY_PATH OFF)
    set(CPACK_PROJECT_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/Installer.cmake")
    set(CPACK_PACKAGE_EXECUTABLES "PhotoCrap" "PhotoCrap")
    set(CPACK_CREATE_DESKTOP_LINKS "PhotoCrap")
else()
    # Portable Linux tree with Qt libraries and plugins beside the executable.
    set(CPACK_GENERATOR "TGZ")
endif()
include(CPack)
