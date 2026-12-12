cmake_minimum_required(VERSION 3.16)
project(NoggitRegressionTests LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
enable_testing()

set(NOGGIT_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../src")
set(NOGGIT_FOREVER_FIXTURE_DIR "" CACHE PATH "Directory containing the original Forever 71037 azeroth_31_28 split tile")
set(NOGGIT_FOREVER_WET_FIXTURE_DIR "" CACHE PATH "Directory containing original Forever 71037 wet Azeroth split tiles")
set(NOGGIT_FOREVER_SEAM_PROJECT_FIXTURE_DIR "" CACHE PATH "Directory containing the optional Azeroth 31,26 and 32,26 project ROOT and LOD fixtures")
set(NOGGIT_FOREVER_LIQUID_REFERENCE_DIR "" CACHE PATH "Directory containing the optional authenticated Forever 71037 liquid reference corpus")
set(NOGGIT_FOREVER_LIQUID_HOLDOUT_DIR "" CACHE PATH "Directory containing the independent authenticated Forever 71037 liquid holdout corpus")
set(NOGGIT_FOREVER_SHORELINE_FIXTURE_DIR "" CACHE PATH "Directory containing the authenticated Forever 71037 native shoreline experiment fixtures")
function(noggit_test name)
  cmake_parse_arguments(TEST "" "" "ARGS" ${ARGN})
  add_executable(${name} ${TEST_UNPARSED_ARGUMENTS})
  target_include_directories(${name} PRIVATE "${NOGGIT_SOURCE}" "${NOGGIT_SOURCE}/external")
  add_test(NAME ${name} COMMAND ${name} ${TEST_ARGS})
endfunction()

foreach(name IN ITEMS
    load_failures uid_repair retail_liquid_lod retail_asset_loading blp_bgra
    retail_skin wmo_group_ids map_preview_quality retail_m2_animation
    retail_world_tables retail_map_texture retail_root_layout
    retail_object_tables retail_object_transfer terrain_holes forever_object_coverage forever_terrain_layout)
  noggit_test(${name} ${name}.cpp)
endforeach()
target_include_directories(retail_asset_loading PRIVATE "${NOGGIT_SOURCE}/external/blizzard-archive-library/include")
noggit_test(uid_geometry uid_geometry.cpp "${NOGGIT_SOURCE}/noggit/formats/adt/UidRepairGeometry.cpp")
noggit_test(terrain_lod_updater terrain_lod_updater.cpp
  "${NOGGIT_SOURCE}/noggit/formats/adt/TerrainLodUpdater.cpp")
add_executable(forever_shoreline_terrain "${CMAKE_CURRENT_LIST_DIR}/../tools/forever_shoreline_experiment/terrain_geometry.cpp")
target_include_directories(forever_shoreline_terrain PRIVATE "${NOGGIT_SOURCE}" "${NOGGIT_SOURCE}/external")
if(NOGGIT_FOREVER_WET_FIXTURE_DIR)
  foreach(tile IN ITEMS 31_26 31_27 31_30 32_26 33_49)
    if(EXISTS "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_${tile}.adt"
        AND EXISTS "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_${tile}_lod.adt")
      list(APPEND forever_wet_tiles "${tile}")
      set(test_suffix "_${tile}")
      if(tile STREQUAL "31_27")
        set(test_suffix "")
      endif()
      add_test(NAME "forever_native_wet_terrain_71037${test_suffix}"
        COMMAND terrain_lod_updater --forever-wet "${NOGGIT_FOREVER_WET_FIXTURE_DIR}" "${tile}")
      if(tile STREQUAL "32_26")
        add_test(NAME forever_windows_stroke_71037
          COMMAND terrain_lod_updater --windows-stroke-fixture
            "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_32_26.adt"
            "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_32_26_lod.adt"
            "${CMAKE_CURRENT_LIST_DIR}/fixtures/azeroth-32-26-windows-stroke.txt")
        add_test(NAME forever_windows_skirt_stroke_71037
          COMMAND terrain_lod_updater --windows-skirt-stroke-fixture
            "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_32_26.adt"
            "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_32_26_lod.adt"
            "${CMAKE_CURRENT_LIST_DIR}/fixtures/azeroth-32-26-windows-skirt-stroke.txt")
      endif()
    endif()
  endforeach()
  if(NOT forever_wet_tiles)
    message(WARNING "No matching stock Forever wet Azeroth ROOT and terrain LOD files found.")
  endif()
  if("31_26" IN_LIST forever_wet_tiles AND "32_26" IN_LIST forever_wet_tiles)
    add_test(NAME forever_native_shared_border_71037
      COMMAND terrain_lod_updater --paired-seam-fixture "${NOGGIT_FOREVER_WET_FIXTURE_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}/fixtures/azeroth-31-26-seam-pending.txt")
  endif()
endif()
if(NOGGIT_FOREVER_SEAM_PROJECT_FIXTURE_DIR)
  add_test(NAME forever_native_shared_border_project_71037
    COMMAND terrain_lod_updater --paired-seam-fixture "${NOGGIT_FOREVER_SEAM_PROJECT_FIXTURE_DIR}"
      "${CMAKE_CURRENT_LIST_DIR}/fixtures/azeroth-31-26-seam-pending.txt")
endif()

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME compare_azeroth_31_28
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/test_compare_azeroth_31_28.py")
  if(Python3_VERSION VERSION_GREATER_EQUAL "3.10")
    add_test(NAME forever_liquid_reference
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/test_forever_liquid_reference.py")
    add_test(NAME forever_shoreline_publication
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/test_forever_shoreline_publication.py")
    if(NOGGIT_FOREVER_LIQUID_REFERENCE_DIR)
      add_test(NAME forever_liquid_reference_71037
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/test_forever_liquid_reference.py"
          --corpus "${NOGGIT_FOREVER_LIQUID_REFERENCE_DIR}")
    endif()
    if(NOGGIT_FOREVER_LIQUID_HOLDOUT_DIR)
      add_test(NAME forever_liquid_holdout_71037
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/test_forever_liquid_reference.py"
          --holdout "${NOGGIT_FOREVER_LIQUID_HOLDOUT_DIR}")
    endif()
    if(NOGGIT_FOREVER_SHORELINE_FIXTURE_DIR)
      add_test(NAME forever_shoreline_experiment_71037
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/test_forever_shoreline_experiment.py"
          --assets "${NOGGIT_FOREVER_SHORELINE_FIXTURE_DIR}" --terrain-tool "$<TARGET_FILE:forever_shoreline_terrain>")
    endif()
  elseif(NOGGIT_FOREVER_LIQUID_REFERENCE_DIR OR NOGGIT_FOREVER_LIQUID_HOLDOUT_DIR OR NOGGIT_FOREVER_SHORELINE_FIXTURE_DIR)
    message(STATUS "The Forever liquid reference and shoreline tests require Python 3.10 or newer.")
  endif()
  set(forever_save_source "${CMAKE_CURRENT_BINARY_DIR}/forever-save-regression.cpp")
  set(forever_save_generator "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-forever-save-regression.py")
  add_custom_command(OUTPUT "${forever_save_source}"
    COMMAND "${Python3_EXECUTABLE}" -B "${forever_save_generator}" --output "${forever_save_source}"
    DEPENDS "${forever_save_generator}" "${CMAKE_CURRENT_LIST_DIR}/forever-save-regression.inc"
      "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.cpp"
    VERBATIM)
  noggit_test(forever_native_save "${forever_save_source}"
    "${NOGGIT_SOURCE}/noggit/formats/adt/TerrainLodUpdater.cpp")
  target_include_directories(forever_native_save PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
  if(NOGGIT_FOREVER_FIXTURE_DIR)
    add_test(NAME forever_native_save_71037 COMMAND forever_native_save "${NOGGIT_FOREVER_FIXTURE_DIR}")
  endif()
  foreach(tile IN LISTS forever_wet_tiles)
    if(EXISTS "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_${tile}_tex0.adt"
        AND EXISTS "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_${tile}_obj0.adt"
        AND EXISTS "${NOGGIT_FOREVER_WET_FIXTURE_DIR}/azeroth_${tile}_obj1.adt")
      list(APPEND forever_wet_save_tiles "${tile}")
      set(test_suffix "_${tile}")
      if(tile STREQUAL "31_27")
        set(test_suffix "")
      endif()
      add_test(NAME "forever_native_wet_save_71037${test_suffix}"
        COMMAND forever_native_save --forever-wet "${NOGGIT_FOREVER_WET_FIXTURE_DIR}" "${tile}")
      if(tile STREQUAL "32_26")
        add_test(NAME forever_windows_stroke_save_71037
          COMMAND forever_native_save --forever-wet "${NOGGIT_FOREVER_WET_FIXTURE_DIR}" "${tile}"
            "${CMAKE_CURRENT_LIST_DIR}/fixtures/azeroth-32-26-windows-stroke.txt")
      endif()
    else()
      message(STATUS "Full wet export regression also needs azeroth_${tile} TEX0, OBJ0, and OBJ1 assets.")
    endif()
  endforeach()
  if("31_26" IN_LIST forever_wet_save_tiles AND "32_26" IN_LIST forever_wet_save_tiles)
    add_test(NAME forever_native_shared_vertex_save_71037
      COMMAND forever_native_save --paired-seam "${NOGGIT_FOREVER_WET_FIXTURE_DIR}")
    add_test(NAME forever_native_coordinated_skirt_save_71037
      COMMAND forever_native_save --coordinated-skirt "${NOGGIT_FOREVER_WET_FIXTURE_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}/fixtures/azeroth-32-26-windows-skirt-stroke.txt")
  endif()
  set(save_modes_source "${CMAKE_CURRENT_BINARY_DIR}/forever-save-modes-regression.cpp")
  set(save_modes_tool "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-forever-save-modes-regression.py")
  add_custom_command(OUTPUT "${save_modes_source}"
    COMMAND "${Python3_EXECUTABLE}" -B "${save_modes_tool}" --output "${save_modes_source}"
    DEPENDS "${save_modes_tool}" "${NOGGIT_SOURCE}/noggit/map_index.cpp"
      "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.cpp"
      "${NOGGIT_SOURCE}/noggit/Action.cpp" "${NOGGIT_SOURCE}/noggit/Alphamap.cpp"
      "${NOGGIT_SOURCE}/noggit/MapChunk.cpp" "${NOGGIT_SOURCE}/noggit/MapChunk.h"
      "${NOGGIT_SOURCE}/noggit/MapTile.cpp" "${NOGGIT_SOURCE}/noggit/MapTileModern.cpp"
      "${NOGGIT_SOURCE}/noggit/Misc.cpp"
      "${NOGGIT_SOURCE}/noggit/World.cpp" "${NOGGIT_SOURCE}/noggit/World.inl"
      "${NOGGIT_SOURCE}/noggit/ui/TerrainTool.cpp"
      "${NOGGIT_SOURCE}/noggit/rendering/TileRender.cpp" "${NOGGIT_SOURCE}/noggit/texture_set.cpp"
      "${CMAKE_CURRENT_LIST_DIR}/forever-save-modes-regression.inc"
    VERBATIM)
  noggit_test(forever_save_modes "${save_modes_source}")
  target_include_directories(forever_save_modes PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
endif()

find_package(Qt5 QUIET COMPONENTS Core Widgets)
if(TARGET Qt5::Core)
  foreach(name IN ITEMS forever_native_save forever_save_modes)
    if(TARGET ${name})
      target_compile_definitions(${name} PRIVATE NOGGIT_TEST_QT_KEYWORDS)
      target_link_libraries(${name} PRIVATE Qt5::Core)
    endif()
  endforeach()
endif()
if(Qt5_FOUND)
  # Compile the real source with the editor's Qt headers and keyword macros.
  add_library(forever_native_export_qt_compile OBJECT
    "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.cpp")
  target_include_directories(forever_native_export_qt_compile PRIVATE
    "${NOGGIT_SOURCE}" "${NOGGIT_SOURCE}/external"
    "${NOGGIT_SOURCE}/external/blizzard-archive-library/include")
  target_link_libraries(forever_native_export_qt_compile PRIVATE Qt5::Widgets)
  if(MSVC)
    # Exercise the Windows editor headers and complete tile types as well.
    target_sources(forever_native_export_qt_compile PRIVATE
      "${NOGGIT_SOURCE}/noggit/Action.cpp" "${NOGGIT_SOURCE}/noggit/MapTile.cpp"
      "${NOGGIT_SOURCE}/noggit/map_horizon.cpp")
    target_include_directories(forever_native_export_qt_compile PRIVATE
      "${CMAKE_CURRENT_LIST_DIR}/../include")
    target_compile_definitions(forever_native_export_qt_compile PRIVATE NOMINMAX)
    find_package(Qt5Sql QUIET)
    if(TARGET Qt5::Sql)
      target_sources(forever_native_export_qt_compile PRIVATE "${NOGGIT_SOURCE}/noggit/map_index.cpp")
      target_link_libraries(forever_native_export_qt_compile PRIVATE Qt5::Sql)
    endif()
  endif()

  function(noggit_gl_test name)
    noggit_test(${name} ${name}.cpp ${ARGN})
    target_link_libraries(${name} PRIVATE Qt5::Widgets)
    if(WIN32)
      target_link_libraries(${name} PRIVATE opengl32)
    endif()
    set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77)
  endfunction()
  noggit_gl_test(m2_alpha_key ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  noggit_gl_test(wmo_retail_material
    "${NOGGIT_SOURCE}/opengl/context.cpp" "${NOGGIT_SOURCE}/noggit/Log.cpp"
    ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl/wmo_frag.glsl")
  noggit_gl_test(shader_vao_state
    "${NOGGIT_SOURCE}/opengl/shader.cpp" "${NOGGIT_SOURCE}/opengl/context.cpp"
    "${NOGGIT_SOURCE}/opengl/texture.cpp" "${NOGGIT_SOURCE}/noggit/Log.cpp"
    "${NOGGIT_SOURCE}/noggit/Misc.cpp" "${NOGGIT_SOURCE}/math/bounding_box.cpp")
  noggit_gl_test(texture_upload_binding)
  noggit_gl_test(modern_terrain_shader ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  file(GLOB_RECURSE png_blp_sources CONFIGURE_DEPENDS "${NOGGIT_SOURCE}/external/PNG2BLP/*.c" "${NOGGIT_SOURCE}/external/PNG2BLP/*.cpp")
  noggit_test(map_texture_encoding map_texture_encoding.cpp ${png_blp_sources})
  target_include_directories(map_texture_encoding PRIVATE
    "${NOGGIT_SOURCE}/external/PNG2BLP/libimagequant"
    "${NOGGIT_SOURCE}/external/PNG2BLP/libpng"
    "${NOGGIT_SOURCE}/external/PNG2BLP/libtxc_dxtn"
    "${NOGGIT_SOURCE}/external/PNG2BLP/pngpp"
    "${NOGGIT_SOURCE}/external/PNG2BLP/zlib")
  target_link_libraries(map_texture_encoding PRIVATE Qt5::Widgets)
  noggit_gl_test(model_buffer_state
    "${NOGGIT_SOURCE}/opengl/context.cpp" "${NOGGIT_SOURCE}/noggit/Log.cpp")
  noggit_test(log_archive log_archive.cpp "${NOGGIT_SOURCE}/noggit/Log.cpp")
  target_link_libraries(log_archive PRIVATE Qt5::Core)
  noggit_test(uid_repair_review uid_repair_review.cpp)
  target_link_libraries(uid_repair_review PRIVATE Qt5::Widgets)
  set_tests_properties(uid_repair_review PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  noggit_test(derived_map_state derived_map_state.cpp
    "${NOGGIT_SOURCE}/noggit/DerivedMapState.cpp" "${NOGGIT_SOURCE}/noggit/TileIndex.cpp")
  target_link_libraries(derived_map_state PRIVATE Qt5::Core)
else()
  message(STATUS "Qt5 Core/Widgets SDK not found: Qt and OpenGL regressions are unavailable.")
endif()

# These fixtures execute selected production methods with lightweight test doubles.
# Keep their generated sources in the build directory, never in the checkout.
if(WIN32)
  function(noggit_method_test name fixture)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${fixture}-regression.cpp")
    set(script "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-${fixture}-regression.ps1")
    add_custom_command(OUTPUT "${output}"
      COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass -File "${script}" -OutputPath "${output}"
      DEPENDS "${script}" "${CMAKE_CURRENT_LIST_DIR}/${fixture}-regression.inc" ${ARGN}
      VERBATIM)
    noggit_test(${name} "${output}")
  endfunction()
  noggit_method_test(m2_texture_lifecycle m2-lifecycle
    "${NOGGIT_SOURCE}/noggit/rendering/ModelRender.cpp" "${NOGGIT_SOURCE}/noggit/Model.cpp")
  noggit_method_test(wmo_render_lifecycle wmo-render
    "${NOGGIT_SOURCE}/noggit/WMO.cpp"
    "${NOGGIT_SOURCE}/noggit/rendering/WMOGroupRender.cpp"
    "${NOGGIT_SOURCE}/noggit/rendering/WMOGroupRender.hpp"
    "${NOGGIT_SOURCE}/noggit/rendering/TileRender.cpp"
    "${NOGGIT_SOURCE}/noggit/rendering/TileRender.hpp"
    "${NOGGIT_SOURCE}/noggit/TextureManager.cpp"
    "${NOGGIT_SOURCE}/noggit/TextureManager.h"
    "${NOGGIT_SOURCE}/noggit/texture_set.cpp"
    "${NOGGIT_SOURCE}/opengl/types.hpp"
    "${NOGGIT_SOURCE}/opengl/ScopedTextureArrayBinding.hpp")
  noggit_method_test(object_clipboard object-clipboard "${NOGGIT_SOURCE}/noggit/ui/ObjectEditor.cpp")
  noggit_method_test(texture_paint texture-paint "${NOGGIT_SOURCE}/noggit/texture_set.cpp")
  noggit_method_test(async_completion async-completion "${NOGGIT_SOURCE}/noggit/AsyncObject.cpp")
  noggit_method_test(tile_removal tile-removal
    "${NOGGIT_SOURCE}/noggit/world_tile_update_queue.cpp" "${NOGGIT_SOURCE}/noggit/world_model_instances_storage.cpp")
  if(Qt5_FOUND)
    noggit_method_test(terrain_export_lifecycle terrain-export
      "${NOGGIT_SOURCE}/noggit/tools/MinimapTool.cpp" "${NOGGIT_SOURCE}/noggit/MapView.cpp")
    target_link_libraries(terrain_export_lifecycle PRIVATE Qt5::Widgets)
    set_tests_properties(terrain_export_lifecycle PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    noggit_method_test(terrain_lod_reference lod-reference
      "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.cpp"
      "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.hpp"
      "${CMAKE_CURRENT_LIST_DIR}/terrain_lod_updater.cpp")
    target_sources(terrain_lod_reference PRIVATE "${NOGGIT_SOURCE}/noggit/formats/adt/TerrainLodUpdater.cpp")
    target_include_directories(terrain_lod_reference PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
    target_link_libraries(terrain_lod_reference PRIVATE Qt5::Core)
  endif()
  # The existing OBJ1 fixture uses a separate main include.
  set(output "${CMAKE_CURRENT_BINARY_DIR}/obj1-regression.cpp")
  add_custom_command(OUTPUT "${output}"
    COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass -File
      "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-obj1-regression.ps1" -OutputPath "${output}"
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-obj1-regression.ps1"
      "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.cpp"
      "${CMAKE_CURRENT_LIST_DIR}/obj1-regression-main.inc"
    VERBATIM)
  noggit_test(retail_obj1_writer "${output}")
endif()

if(NOGGIT_FOREVER_FIXTURE_DIR)
  set(forever_wdl_fixtures
    "${NOGGIT_FOREVER_FIXTURE_DIR}/azeroth.wdt"
    "${NOGGIT_FOREVER_FIXTURE_DIR}/azeroth.wdl"
    "${NOGGIT_FOREVER_FIXTURE_DIR}/azeroth_31_28.adt")
  if(EXISTS "${NOGGIT_FOREVER_FIXTURE_DIR}/azeroth_occ.wdt")
    list(APPEND forever_wdl_fixtures - "${NOGGIT_FOREVER_FIXTURE_DIR}/azeroth_occ.wdt")
  endif()
  add_test(NAME forever_world_tables_exact COMMAND retail_world_tables ${forever_wdl_fixtures})
  add_test(NAME forever_terrain_layout_exact COMMAND forever_terrain_layout "${NOGGIT_FOREVER_FIXTURE_DIR}")
  if(TARGET retail_obj1_writer)
    add_test(NAME forever_object_writer_exact COMMAND retail_obj1_writer --forever
      "${NOGGIT_FOREVER_FIXTURE_DIR}/azeroth_31_28.adt"
      "${NOGGIT_FOREVER_FIXTURE_DIR}/azeroth_31_28_obj0.adt"
      "${NOGGIT_FOREVER_FIXTURE_DIR}/azeroth_31_28_obj1.adt")
  endif()
endif()
