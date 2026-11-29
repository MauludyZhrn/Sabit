add_library(sabit_mount STATIC
    imount.h
    simulator_mount.h
    simulator_mount.cpp
    ascom_mount.h
    ascom_mount.cpp
)

target_include_directories(sabit_mount PUBLIC
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(sabit_mount PUBLIC
    sabit_core
    sabit_astro
)

if(WIN32)
    target_link_libraries(sabit_mount PUBLIC
        ole32
        oleaut32
        uuid
        advapi32
    )
endif()

target_compile_features(sabit_mount PUBLIC cxx_std_20)
