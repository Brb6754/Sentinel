#pragma once
#include "sentinel/cgroup_manager.h"
#include "sentinel/telemetry.h"
#include <atomic>
#include <string>

// Este header es intencionalmente libre de cualquier tipo GTK.
// Todos los widgets y callbacks viven en el Dashboard::State opaco de dashboard.cpp.
// Incluir este header no requiere compilar con -I gtk4.

namespace sentinel::gui {

class Dashboard {
public:
    Dashboard(CgroupManager&      cgroup,
              TelemetryMonitor&   monitor,
              const std::string&  container_id,
              std::atomic<bool>&  container_alive);
    ~Dashboard();

    // Lanza g_application_run(). Bloqueante hasta que la ventana se cierre.
    // argc/argv se reducen al nombre del programa antes de pasarlos a GTK
    // para que no procese los argumentos propios de sentinel.
    int run(int argc, char** argv);

    // ── Tipos opacos (definidos solo en dashboard.cpp) ────────────────────
    struct State;

private:
    State* s_;   // heap-allocated; propiedad de este objeto
};

} // namespace sentinel::gui
