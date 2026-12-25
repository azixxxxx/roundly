add_library(roundly_tap_core STATIC
    selector_engine.h
    selector_engine.cpp
    rgn_calculator.h
    rgn_calculator.cpp
    squircle_geometry.h
    squircle_geometry.cpp
    property_rollback.h
    property_rollback.cpp
    composition_tree.h
    composition_tree.cpp
    compact_dock_solver.h
    compact_dock_solver.cpp
    compact_dock_controller.h
    compact_dock_controller.cpp
)

target_include_directories(roundly_tap_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(roundly_tap_core PUBLIC
    roundly_shared
    windowsapp.lib
    d2d1.lib
    gdi32.lib
    user32.lib
    ole32.lib
    uuid.lib
)

add_library(RoundlyTAP SHARED
    tap_clsid.h
    tap_site_internal.h
    tap_site.cpp
    tap_site_layout_measure.cpp
    tap_site_surface_sync.cpp
    tap_site_motion_plan.cpp
    tap_site_chrome_fit.cpp
    tap_site_ipc.cpp
    RoundlyTAP.def
)

target_link_libraries(RoundlyTAP PRIVATE
    roundly_tap_core
    roundly_shared
    windowsapp.lib
    ole32.lib
    oleaut32.lib
    uuid.lib
    user32.lib
    gdi32.lib
    shell32.lib
    comctl32.lib
    advapi32.lib
    d2d1.lib
)
