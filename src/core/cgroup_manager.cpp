#include "sentinel/cgroup_manager.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include <sys/stat.h>    // mkdir, stat
#include <sys/types.h>
#include <unistd.h>      // rmdir

namespace sentinel {

// ─────────────────────────────────────────────────────────────────────────────
// Helpers de bajo nivel
// ─────────────────────────────────────────────────────────────────────────────

// Escribe 'value' en un pseudo-archivo del cgroupfs.
//
// Por qué std::ofstream y no write(2):
//   El kernel cgroups v2 espera que cada parámetro se escriba en una sola
//   operación de write(). ofstream::operator<< + flush() garantiza eso.
//   Se verifican is_open() y fail() por separado para distinguir entre
//   "no tengo permisos para abrir el archivo" y "el kernel rechazó el valor".
static int write_cgroup_file(const std::string& path, const std::string& value) {
    std::ofstream f(path);
    if (!f.is_open()) {
        std::fprintf(stderr, "[cgroup] no se puede abrir '%s': %s\n",
                     path.c_str(), std::strerror(errno));
        return -1;
    }

    f << value;
    f.flush();

    if (f.fail()) {
        // errno captura el error del kernel (ej. EINVAL para valor inválido,
        // EBUSY si el cgroup tiene procesos y estamos intentando habilitarlo).
        std::fprintf(stderr,
            "[cgroup] escritura fallida en '%s' (valor='%s'): %s\n",
            path.c_str(), value.c_str(), std::strerror(errno));
        return -1;
    }
    return 0;
}

// Crea el directorio 'path' si no existe. Tolera EEXIST (idempotente).
static int ensure_dir(const std::string& path) {
    if (mkdir(path.c_str(), 0755) < 0 && errno != EEXIST) {
        std::fprintf(stderr, "[cgroup] mkdir '%s': %s\n",
                     path.c_str(), std::strerror(errno));
        return -1;
    }
    return 0;
}

// Lee la primera línea de un archivo del cgroupfs.
// Devuelve cadena vacía si el archivo no existe o no se puede leer.
static std::string read_cgroup_file(const std::string& path) {
    std::ifstream f(path);
    std::string line;
    std::getline(f, line);
    return line;
}

// Comprueba si 'ctrl' aparece como token (delimitado por espacios) en 'content'.
// Necesario para no confundir "cpu" con "cpuset" o "cpuacct".
static bool has_controller(const std::string& content,
                            const std::string& ctrl) {
    std::istringstream iss(content);
    std::string token;
    while (iss >> token) {
        if (token == ctrl) return true;
    }
    return false;
}

// Habilita los controladores cpu y memory en subtree_control_path.
//
// Regla crítica de cgroups v2: un controlador debe estar habilitado en
// cgroup.subtree_control de TODOS los ancestros antes de que el cgroup
// hoja pueda usarlo. Por eso se llama en la raíz Y en sentinel/.
//
// Se leen los controladores ya activos antes de escribir para evitar el
// error EBUSY que algunos kernels emiten con escrituras redundantes.
static int enable_controllers(const std::string& subtree_path) {
    const std::string current = read_cgroup_file(subtree_path);

    std::string to_add;
    if (!has_controller(current, "cpu"))    to_add += "+cpu ";
    if (!has_controller(current, "memory")) to_add += "+memory ";

    if (to_add.empty()) return 0;

    // Quitar espacio final
    if (to_add.back() == ' ') to_add.pop_back();

    if (write_cgroup_file(subtree_path, to_add) < 0) {
        std::fprintf(stderr,
            "[cgroup] no se pudo habilitar '%s' en '%s'\n"
            "         Verifique privilegios de root y kernel >= 5.2\n",
            to_add.c_str(), subtree_path.c_str());
        return -1;
    }
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// CgroupManager
// ─────────────────────────────────────────────────────────────────────────────

CgroupManager::CgroupManager(const std::string& container_id)
    : container_id_(container_id),
      cgroup_path_(std::string(kSentinelGroup) + "/" + container_id) {}

CgroupManager::~CgroupManager() {
    if (setup_done_) cleanup();
}

// Crea la jerarquía de cgroups para este contenedor y asigna su PID.
//
// Orden obligatorio impuesto por el kernel (la "no-internal-process rule"):
//   1. Crear sentinel/           (cgroup padre; sin procesos directos)
//   2. Habilitar controladores en /sys/fs/cgroup/cgroup.subtree_control
//   3. Habilitar controladores en sentinel/cgroup.subtree_control
//      ↑ Los pasos 2 y 3 deben ocurrir ANTES de crear el cgroup hijo.
//   4. Crear sentinel/<id>/      (cgroup hoja; recibirá el proceso)
//   5. Escribir child_pid en cgroup.procs → migración efectiva al cgroup
int CgroupManager::setup(pid_t child_pid) {
    // ── Verificar que cgroups v2 está montado ─────────────────────────────
    struct stat st{};
    if (stat(kCgroupRoot, &st) < 0) {
        std::fprintf(stderr,
            "[cgroup] '%s' no existe — ¿cgroupv2 montado?\n", kCgroupRoot);
        return -1;
    }

    // ── Paso 1: crear el grupo padre sentinel/ ────────────────────────────
    if (ensure_dir(kSentinelGroup) < 0) return -1;

    // ── Paso 2: habilitar cpu+memory en la raíz ───────────────────────────
    const std::string root_subtree =
        std::string(kCgroupRoot) + "/cgroup.subtree_control";
    if (enable_controllers(root_subtree) < 0) return -1;

    // ── Paso 3: habilitar cpu+memory en sentinel/ ─────────────────────────
    const std::string sentinel_subtree =
        std::string(kSentinelGroup) + "/cgroup.subtree_control";
    if (enable_controllers(sentinel_subtree) < 0) return -1;

    // ── Paso 4: crear el cgroup hoja exclusivo de este contenedor ─────────
    if (ensure_dir(cgroup_path_) < 0) return -1;

    // ── Paso 5: asignar el PID del contenedor al cgroup ───────────────────
    // Escribir en cgroup.procs migra el proceso (y sus futuros hijos) al cgroup.
    // El kernel rechaza el PID si el proceso ya no existe (ESRCH).
    const std::string procs_path = cgroup_path_ + "/cgroup.procs";
    if (write_cgroup_file(procs_path, std::to_string(child_pid)) < 0) {
        std::fprintf(stderr,
            "[cgroup] no se pudo asignar PID %d al cgroup '%s'\n",
            child_pid, procs_path.c_str());
        rmdir(cgroup_path_.c_str());
        return -1;
    }

    std::printf("[cgroup] '%s' asignado → %s  (PID %d)\n",
                container_id_.c_str(), cgroup_path_.c_str(), child_pid);
    setup_done_ = true;
    return 0;
}

// Escribe en memory.max el límite de RAM del contenedor.
// El kernel aplica el límite de forma inmediata (OOM-killer activo).
// bytes == 0 → cadena "max" → sin límite (comportamiento por defecto).
int CgroupManager::set_memory_limit(size_t bytes) {
    const std::string path  = cgroup_path_ + "/memory.max";
    const std::string value = (bytes == 0) ? "max" : std::to_string(bytes);

    if (write_cgroup_file(path, value) < 0) return -1;

    if (bytes == 0) {
        std::printf("[cgroup] memoria: sin límite\n");
    } else {
        std::printf("[cgroup] memoria: %zu bytes (%.1f MiB)\n",
                    bytes, bytes / (1024.0 * 1024.0));
    }
    return 0;
}

// Escribe en cpu.max el límite de CPU del contenedor.
//
// Formato cgroups v2: "<quota_µs> <periodo_µs>"
//   Periodo estándar Linux: 100 000 µs (100 ms).
//   Ejemplo: "50000 100000" → 50% de un CPU lógico.
//
// El límite actúa como hard-cap (throttling via CFS bandwidth control).
// Para límites >100% (más de 1 CPU) hay que pasar 101-N; fuera de scope aquí.
int CgroupManager::set_cpu_limit(int percentage) {
    if (percentage < 0 || percentage > 100) {
        std::fprintf(stderr,
            "[cgroup] porcentaje de CPU inválido: %d (rango válido: 0-100)\n",
            percentage);
        return -1;
    }

    const std::string path = cgroup_path_ + "/cpu.max";
    std::string value;

    if (percentage == 0) {
        value = "max 100000";
    } else {
        // quota = (percentage / 100) * kCpuPeriodUs
        // Se evita la división de enteros antes de la multiplicación.
        const int quota_us = (kCpuPeriodUs / 100) * percentage;
        value = std::to_string(quota_us) + " " + std::to_string(kCpuPeriodUs);
    }

    if (write_cgroup_file(path, value) < 0) return -1;

    if (percentage == 0) {
        std::printf("[cgroup] CPU: sin límite\n");
    } else {
        std::printf("[cgroup] CPU: %d%%  (quota=%d µs / %d µs)\n",
                    percentage, (kCpuPeriodUs / 100) * percentage, kCpuPeriodUs);
    }
    return 0;
}

// Aplica ambos límites en una sola llamada.
// Permite configurar el contenedor con una línea desde Container::run().
int CgroupManager::apply(size_t memory_bytes, int cpu_percentage) {
    if (set_memory_limit(memory_bytes) < 0) return -1;
    if (set_cpu_limit(cpu_percentage)  < 0) return -1;
    return 0;
}

// Elimina el subdirectorio del cgroup.
// Requisito del kernel: el directorio debe estar vacío (sin cgroup.procs activos).
// Si el proceso hijo ya murió (waitpid retornó), el kernel lo habrá retirado
// automáticamente del cgroup y rmdir() podrá proceder.
void CgroupManager::cleanup() {
    if (cgroup_path_.empty()) return;

    if (rmdir(cgroup_path_.c_str()) < 0 && errno != ENOENT) {
        // EBUSY: el proceso hijo aún no ha muerto. Se reporta pero no falla.
        std::fprintf(stderr, "[cgroup] rmdir '%s': %s\n",
                     cgroup_path_.c_str(), std::strerror(errno));
    }
    setup_done_ = false;
}

// ── Telemetría ────────────────────────────────────────────────────────────────

// Lee memory.current: consumo real de RAM del contenedor en bytes.
// Este archivo es actualizado por el kernel en cada alloc/free.
long CgroupManager::read_memory_usage() const {
    const std::string line =
        read_cgroup_file(cgroup_path_ + "/memory.current");
    if (line.empty()) return 0;
    try {
        return std::stol(line);
    } catch (const std::exception&) {
        return 0;
    }
}

// TODO: Paso 4 – calcular %CPU real requiere leer cpu.stat en t0 y t1,
// y computar delta(usage_usec) / delta(tiempo_real). Pendiente.
float CgroupManager::read_cpu_usage() const { return 0.0f; }

const std::string& CgroupManager::cgroup_path() const { return cgroup_path_; }

} // namespace sentinel
