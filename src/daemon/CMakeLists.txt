add_library(roundly_daemon_core STATIC
    state_engine.h
    state_engine.cpp
    profile_loader.h
    profile_loader.cpp
    watchdog.h
    watchdog.cpp
    config_store.h
    config_store.cpp
    ipc_server.h
    ipc_server.cpp
    popup_anchor.h
    popup_anchor.cpp
    resource.h
    tray_icon.h
    tray_icon.cpp
)

target_include_directories(roundly_daemon_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(roundly_daemon_core PUBLIC
    roundly_shared
    roundly_log
    advapi32
    shell32
    user32
    ole32
    shlwapi
    psapi
    dwmapi
)

add_executable(roundlyd WIN32
    main.cpp
    roundlyd.rc
)

target_link_libraries(roundlyd PRIVATE
    roundly_daemon_core
    advapi32
    shell32
    user32
    ole32
    shlwapi
    psapi
    dwmapi
)
