#include "sentinel/container.h"
#include "sentinel/namespace_manager.h"

#include <cstdio>
#include <csignal>
#include <cstring>      // strsignal
#include <sys/wait.h>
#include <unistd.h>

namespace sentinel {

Container::Container(ContainerConfig cfg)
    : cfg_(std::move(cfg)),
      cgroup_(cfg_.id) {}   // cfg_ ya está inicializado; cfg_.id es válido

Container::~Container() {
    if (state_ == ContainerState::RUNNING)
        stop();
}

int Container::run() {
    // ── Paso 1: lanzar el proceso hijo aislado ────────────────────────────
    NamespaceManager ns(NamespaceFlags{});

    host_pid_ = ns.launch(cfg_.rootfs_path, cfg_.hostname,
                          cfg_.command, cfg_.args);
    if (host_pid_.load() < 0)
        return 1;

    // ── Paso 2: asignar el hijo al cgroup antes de que haga trabajo pesado ─
    // Si falla (sin root, kernel sin soporte), matamos el hijo limpiamente.
    if (cgroup_.setup(host_pid_.load()) < 0) {
        std::fprintf(stderr,
            "[container] fallo al configurar cgroup; abortando contenedor\n");
        kill(host_pid_.load(), SIGKILL);
        waitpid(host_pid_.load(), nullptr, 0);
        return 1;
    }

    // ── Paso 3: aplicar límites de recursos ───────────────────────────────
    // Los límites son opcionales; 0 / valor por defecto = sin restricción.
    if (cfg_.memory_limit_bytes > 0)
        cgroup_.set_memory_limit(static_cast<size_t>(cfg_.memory_limit_bytes));

    // cpu_shares en rango [1, 100] se interpreta como porcentaje de CPU.
    if (cfg_.cpu_shares >= 1 && cfg_.cpu_shares <= 100)
        cgroup_.set_cpu_limit(cfg_.cpu_shares);

    state_ = ContainerState::RUNNING;

    // ── Paso 4: esperar a que el proceso principal del contenedor termine ──
    int wstatus = 0;
    if (waitpid(host_pid_.load(), &wstatus, 0) < 0) {
        perror("[container] waitpid");
        state_ = ContainerState::STOPPED;
        cgroup_.cleanup();
        return 1;
    }

    state_    = ContainerState::STOPPED;
    host_pid_.store(-1);

    // El proceso hijo ya murió: ahora sí podemos eliminar el cgroup (rmdir).
    cgroup_.cleanup();

    if (WIFEXITED(wstatus))
        return WEXITSTATUS(wstatus);

    if (WIFSIGNALED(wstatus)) {
        std::fprintf(stderr, "[container] terminado por señal %d (%s)\n",
                     WTERMSIG(wstatus), strsignal(WTERMSIG(wstatus)));
        return 128 + WTERMSIG(wstatus);
    }

    return 1;
}

int Container::stop() {
    if (state_ == ContainerState::RUNNING && host_pid_.load() > 0) {
        // TODO: Paso 4 – SIGTERM + grace period + SIGKILL + waitpid
        kill(host_pid_.load(), SIGTERM);
        state_ = ContainerState::STOPPED;
    }
    return 0;
}

ContainerState     Container::state()    const { return state_;         }
pid_t              Container::host_pid() const { return host_pid_.load(); }
const std::string& Container::id()       const { return cfg_.id;         }
CgroupManager&     Container::cgroup()         { return cgroup_;         }

} // namespace sentinel
