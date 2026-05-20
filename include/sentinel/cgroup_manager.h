#pragma once
#include <string>
#include <sys/types.h>   // pid_t

namespace sentinel {

class CgroupManager {
public:
    explicit CgroupManager(const std::string& container_id);
    ~CgroupManager();

    // ── Ciclo de vida ─────────────────────────────────────────────────────────

    // Crea /sys/fs/cgroup/sentinel/<id>/, habilita los controladores cpu y
    // memory en la cadena de subtree_control ancestral, y migra child_pid
    // al cgroup. Devuelve 0 si OK, -1 con diagnóstico a stderr si falla.
    int setup(pid_t child_pid);

    // ── Control de recursos (actualizables en caliente) ───────────────────────

    // Escribe memory.max. bytes == 0 → "max" (sin límite).
    int set_memory_limit(size_t bytes);

    // Escribe cpu.max con formato "<quota> <periodo>" (µs).
    // percentage == 0   → "max 100000" (sin límite)
    // percentage 1-100  → quota = percentage × 1000 µs, periodo = 100 000 µs
    int set_cpu_limit(int percentage);

    // Aplica memoria y CPU en una sola llamada (conveniencia).
    int apply(size_t memory_bytes, int cpu_percentage);

    // ── Limpieza ──────────────────────────────────────────────────────────────

    // Elimina el subdirectorio del cgroup. Linux solo permite rmdir cuando
    // el cgroup ya no tiene procesos: llamar DESPUÉS de waitpid().
    void cleanup();

    // ── Telemetría (Paso 4) ───────────────────────────────────────────────────
    long  read_memory_usage() const;   // lee memory.current  → bytes
    float read_cpu_usage()    const;   // TODO: dos muestras de cpu.stat

    const std::string& cgroup_path() const;

private:
    std::string container_id_;
    std::string cgroup_path_;
    bool        setup_done_ = false;

    // Período base del scheduler del kernel (100 ms = estándar Linux).
    static constexpr int kCpuPeriodUs = 100'000;

    static constexpr const char* kCgroupRoot    = "/sys/fs/cgroup";
    static constexpr const char* kSentinelGroup = "/sys/fs/cgroup/sentinel";
};

} // namespace sentinel
