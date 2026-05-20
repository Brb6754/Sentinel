cmake_minimum_required(VERSION 3.16)
project(sentinel VERSION 0.1.0 LANGUAGES CXX)

# ── estándar ──────────────────────────────────────────────────────────────────
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # útil para clangd/LSP

# ── dependencias del sistema ──────────────────────────────────────────────────
find_package(Threads REQUIRED)          # para std::thread en telemetría
find_package(PkgConfig REQUIRED)

# ── opción GUI ────────────────────────────────────────────────────────────────
# Para activar: cmake -DSENTINEL_GUI=ON ..
# Requiere: sudo apt install libgtk-4-dev
option(SENTINEL_GUI "Compilar el dashboard GTK4 (requiere libgtk-4-dev)" OFF)

if(SENTINEL_GUI)
    pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
    message(STATUS "GTK4 encontrado: ${GTK4_VERSION} — dashboard habilitado")
else()
    message(STATUS "Dashboard GTK4 deshabilitado (usa -DSENTINEL_GUI=ON para activarlo)")
endif()

# ── fuentes por módulo ────────────────────────────────────────────────────────
set(CORE_SOURCES
    src/core/container.cpp
    src/core/namespace_manager.cpp
    src/core/cgroup_manager.cpp
)

set(TELEMETRY_SOURCES
    src/telemetry/monitor.cpp
)

# GUI stub — vacío hasta el Paso 5 (evita errores de linkeo con GTK aún ausente)
set(GUI_SOURCES
    src/gui/dashboard.cpp
)

# ── ejecutable principal ──────────────────────────────────────────────────────
add_executable(sentinel
    src/main.cpp
    ${CORE_SOURCES}
    ${TELEMETRY_SOURCES}
    ${GUI_SOURCES}
)

target_include_directories(sentinel PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(sentinel PRIVATE
    Threads::Threads
)

if(SENTINEL_GUI)
    target_link_libraries(sentinel PRIVATE PkgConfig::GTK4)
    target_compile_definitions(sentinel PRIVATE SENTINEL_GUI_ENABLED)
endif()

target_compile_options(sentinel PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter   # los stubs tienen parámetros sin usar intencionalmente
)

# ── mensajes de ayuda post-build ──────────────────────────────────────────────
add_custom_command(TARGET sentinel POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E echo
    "── Build OK ── Ejecuta: sudo ./sentinel --help"
)

# ── instalación (opcional) ────────────────────────────────────────────────────
install(TARGETS sentinel DESTINATION bin)
