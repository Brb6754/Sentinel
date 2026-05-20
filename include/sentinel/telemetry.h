#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <sys/types.h>   // pid_t

namespace sentinel {

// ─────────────────────────────────────────────────────────────────────────────
// Instantaneous snapshot de métricas del contenedor.
// Los valores de "tasa" (cpu_percent, disk_*) reflejan el ÚLTIMO intervalo
// de muestreo, no un acumulado histórico.
// ─────────────────────────────────────────────────────────────────────────────
struct Metrics {
    // CPU: porcentaje de 1 núcleo lógico (0-100 típico; puede superar 100
    //      en procesos multi-hilo que ocupan varios núcleos).
    float cpu_percent    = 0.0f;

    // RAM: bytes actuales (memory.current) y límite hard (memory.max).
    // mem_limit == 0 indica "max" / sin límite configurado.
    long  mem_bytes      = 0;
    long  mem_limit      = 0;

    // I/O: tasa de lectura / escritura real hacia el dispositivo de bloque
    // (excluye operaciones satisfechas por el page cache).
    float disk_read_kbs  = 0.0f;
    float disk_write_kbs = 0.0f;

    // Identificación de PIDs:
    //   host_pid      → PID real visto desde el namespace del host.
    //   container_pid → siempre 1 por efecto de CLONE_NEWPID: el primer
    //                   proceso de un namespace PID propio es PID 1.
    pid_t host_pid       = -1;
    pid_t container_pid  = 1;

    // Tiempo transcurrido desde start() en segundos (steady_clock).
    long  uptime_secs    = 0;
};

// ─────────────────────────────────────────────────────────────────────────────
// TelemetryMonitor
//
// Lanza un hilo secundario que lee métricas periódicamente de /proc y del
// cgroupfs. El hilo publica las métricas en una estructura protegida por
// mutex que el hilo principal (o la GUI) puede leer de forma segura con
// snapshot().
//
// Ciclo de vida típico:
//   monitor.start(host_pid, cgroup_id, 500);
//   // … contenedor corriendo …
//   auto m = monitor.snapshot();
//   monitor.stop();   // o se llama automáticamente en el destructor
// ─────────────────────────────────────────────────────────────────────────────
class TelemetryMonitor {
public:
    TelemetryMonitor() = default;
    ~TelemetryMonitor();

    // Lanza el hilo de polling. Idempotente: llamadas sucesivas ignoradas.
    // cgroup_id: el mismo container_id usado en CgroupManager (ej. "sentinel-1234").
    void start(pid_t host_pid,
               const std::string& cgroup_id,
               int interval_ms = 500);

    // Señaliza al hilo que se detenga y espera su finalización (join).
    // Seguro llamar aunque start() nunca se haya invocado.
    void stop();

    // Devuelve una copia de las últimas métricas.
    // Thread-safe: puede llamarse desde cualquier hilo simultáneamente.
    Metrics snapshot() const;

private:
    // Cuerpo del hilo. cgroup_id se pasa por VALOR para que el hilo
    // tenga su propia copia independiente del ciclo de vida del llamador.
    void poll_loop(pid_t host_pid, std::string cgroup_id, int interval_ms);

    std::atomic<bool>  running_{false};
    std::thread        worker_;

    // Protege metrics_ de lecturas/escrituras concurrentes.
    // El lock se mantiene el menor tiempo posible (solo durante la copia).
    mutable std::mutex metrics_mutex_;
    Metrics            metrics_;
};

} // namespace sentinel
