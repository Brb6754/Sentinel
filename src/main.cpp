#include "sentinel/container.h"
#include "sentinel/telemetry.h"
#ifdef SENTINEL_GUI_ENABLED
#  include "sentinel/gui/dashboard.h"
#endif
#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <cstring>
#include <unistd.h>

static constexpr const char* VERSION = "0.1.0";

// ── helpers ──────────────────────────────────────────────────────────────────

static void print_usage(const char* prog) {
    std::cout <<
        "Sentinel Container v" << VERSION << "\n\n"
        "Uso:\n"
        "  " << prog << " run   <rootfs> <comando> [args...]  Lanza un contenedor\n"
        "  " << prog << " list                                Lista contenedores activos\n"
        "  " << prog << " stop  <id>                          Detiene un contenedor\n\n"
        "Opciones:\n"
        "  --memory <bytes>   Límite de RAM (ej: 268435456 = 256 MB)\n"
        "  --cpu    <pct>     Cuota de CPU en % (1-100; 0 = sin límite)\n"
        "  --name   <nombre>  Nombre del contenedor\n"
#ifdef SENTINEL_GUI_ENABLED
        "  --gui              Abre el dashboard GTK4 de monitoreo\n"
#endif
        "  --help, -h         Muestra esta ayuda\n"
        "  --version, -v      Muestra la versión\n\n"
        "Ejemplo:\n"
        "  sudo " << prog << " run /srv/rootfs/debian /bin/bash\n"
        "  sudo " << prog << " run --memory 134217728 --cpu 50"
#ifdef SENTINEL_GUI_ENABLED
        " --gui"
#endif
        " /srv/rootfs/debian /bin/bash\n";
}

// ── GUI runner ────────────────────────────────────────────────────────────────

#ifdef SENTINEL_GUI_ENABLED
static int cmd_run_gui(sentinel::ContainerConfig cfg) {
    sentinel::Container container(std::move(cfg));
    std::atomic<bool>   alive{true};
    sentinel::TelemetryMonitor monitor;

    // Container lifecycle runs in a background thread; GTK owns the main thread.
    std::thread container_thread([&]() {
        container.run();
        monitor.stop();
        alive.store(false);
    });

    // Spin-wait (max 2 s) for ns.launch() to assign the child PID.
    for (int i = 0; i < 200 && container.host_pid() < 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    const pid_t pid = container.host_pid();
    if (pid > 0)
        monitor.start(pid, container.id(), 500);
    else
        std::cerr << "[sentinel] advertencia: PID del contenedor no disponible; "
                     "telemetría deshabilitada\n";

    // GTK main loop — blocks until the window is closed.
    char  prog_name[] = "sentinel";
    char* fake_argv[] = { prog_name };
    int   fake_argc   = 1;
    sentinel::gui::Dashboard dash(container.cgroup(), monitor,
                                  container.id(), alive);
    const int ret = dash.run(fake_argc, fake_argv);

    // If the user closed the GUI before the container exited, stop it gracefully.
    if (alive.load())
        container.stop();
    alive.store(false);
    monitor.stop();
    container_thread.join();
    return ret;
}
#endif  // SENTINEL_GUI_ENABLED

// ── subcomandos ───────────────────────────────────────────────────────────────

static int cmd_run(int argc, char* argv[]) {
    sentinel::ContainerConfig cfg;
    cfg.cpu_shares = 0;
#ifdef SENTINEL_GUI_ENABLED
    bool use_gui = false;
#endif

    // Parsear opciones opcionales antes del rootfs
    int i = 0;
    while (i < argc && argv[i][0] == '-') {
        std::string opt = argv[i];
        if ((opt == "--memory") && i + 1 < argc) {
            cfg.memory_limit_bytes = std::stol(argv[++i]);
        } else if ((opt == "--cpu") && i + 1 < argc) {
            cfg.cpu_shares = std::stoi(argv[++i]);
        } else if ((opt == "--name") && i + 1 < argc) {
            cfg.id = argv[++i];
        } else if (opt == "--gui") {
#ifdef SENTINEL_GUI_ENABLED
            use_gui = true;
#else
            std::cerr << "[sentinel] --gui requiere compilar con -DSENTINEL_GUI=ON\n"
                         "           Instala las dependencias: sudo apt install libgtk-4-dev\n"
                         "           Luego: cmake -DSENTINEL_GUI=ON .. && make\n";
            return 1;
#endif
        } else {
            std::cerr << "[sentinel] opción desconocida: " << opt << "\n";
            return 1;
        }
        ++i;
    }

    // Argumentos posicionales: <rootfs> <comando> [args...]
    if (argc - i < 2) {
        std::cerr << "[sentinel] 'run' requiere <rootfs_path> y <comando>\n"
                  << "  Uso: sentinel run [opciones] <rootfs> <comando> [args...]\n";
        return 1;
    }

    cfg.rootfs_path = argv[i++];
    cfg.command     = argv[i++];
    while (i < argc)
        cfg.args.push_back(argv[i++]);

    // Generar ID si no se indicó nombre
    if (cfg.id.empty()) {
        cfg.id = "sentinel-" + std::to_string(getpid());
    }
    if (cfg.hostname.empty()) {
        cfg.hostname = cfg.id;
    }

    // Validación mínima antes de invocar lógica del kernel
    if (geteuid() != 0) {
        std::cerr << "[sentinel] Se requieren privilegios de root (ejecuta con sudo)\n";
        return 1;
    }

    std::cout << "[sentinel] Iniciando contenedor\n"
              << "  id      : " << cfg.id              << "\n"
              << "  rootfs  : " << cfg.rootfs_path     << "\n"
              << "  comando : " << cfg.command;
    for (const auto& a : cfg.args) std::cout << " " << a;
    std::cout << "\n"
              << "  memoria : " << (cfg.memory_limit_bytes
                                    ? std::to_string(cfg.memory_limit_bytes) + " bytes"
                                    : "sin límite") << "\n"
              << "  cpu     : " << (cfg.cpu_shares ? std::to_string(cfg.cpu_shares) + "%" : "sin límite") << "\n";

#ifdef SENTINEL_GUI_ENABLED
    if (use_gui)
        return cmd_run_gui(std::move(cfg));
#endif

    sentinel::Container container(std::move(cfg));
    return container.run();
}

static int cmd_list() {
    // TODO: Paso 4 – escanear /sys/fs/cgroup/sentinel/ y listar contenedores vivos
    std::cout << "[sentinel] No hay contenedores en ejecución.\n";
    return 0;
}

static int cmd_stop(const char* id) {
    if (!id || std::strlen(id) == 0) {
        std::cerr << "[sentinel] 'stop' requiere un <id>\n";
        return 1;
    }
    // TODO: Paso 4 – enviar SIGTERM al proceso registrado en el cgroup
    std::cout << "[sentinel] Deteniendo contenedor: " << id << "\n";
    return 0;
}

// ── punto de entrada ──────────────────────────────────────────────────────────

int main(int argc, char* argv[]) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    const std::string cmd = argv[1];

    if (cmd == "--version" || cmd == "-v") {
        std::cout << "sentinel " << VERSION << "\n";
        return 0;
    }
    if (cmd == "--help" || cmd == "-h") {
        print_usage(argv[0]);
        return 0;
    }
    if (cmd == "run") {
        return cmd_run(argc - 2, argv + 2);
    }
    if (cmd == "list") {
        return cmd_list();
    }
    if (cmd == "stop") {
        return cmd_stop(argc >= 3 ? argv[2] : nullptr);
    }

    std::cerr << "[sentinel] Comando desconocido: '" << cmd << "'\n";
    print_usage(argv[0]);
    return 1;
}
