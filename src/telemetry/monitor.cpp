#include "sentinel/telemetry.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>


namespace sentinel {

// ─────────────────────────────────────────────────────────────────────────────
// Constantes de módulo
// ─────────────────────────────────────────────────────────────────────────────

static constexpr const char* kCgroupBase = "/sys/fs/cgroup/sentinel/";

// Máximo de lecturas fallidas consecutivas de cpu.stat antes de que el hilo
// se detenga a sí mismo. Evita un bucle infinito si el contenedor muere
// mientras el monitor sigue activo.
static constexpr int kMaxMisses = 3;

// ─────────────────────────────────────────────────────────────────────────────
// Estado previo para el cálculo de tasas entre muestras
//
// Se mantienen en poll_loop como variables locales (no miembros de clase)
// porque solo el hilo de trabajo los necesita.
// ─────────────────────────────────────────────────────────────────────────────

struct CpuSample {
    unsigned long long usage_usec = 0;
    std::chrono::steady_clock::time_point ts;
};

struct IoSample {
    unsigned long long read_bytes  = 0;
    unsigned long long write_bytes = 0;
    std::chrono::steady_clock::time_point ts;
};

// ─────────────────────────────────────────────────────────────────────────────
// Helpers de parseo
//
// Diseñados para el hot-path (llamados cada interval_ms):
//   • Usan std::string_view para operar sobre el buffer ya leído sin
//     crear cadenas adicionales en el heap.
//   • sv_to_ull() convierte dígitos ASCII sin depender de strtoul/std::stol,
//     evitando la configuración regional y las excepciones.
// ─────────────────────────────────────────────────────────────────────────────

// Convierte una vista de dígitos ASCII a unsigned long long.
// Se detiene en el primer carácter no numérico (espacio, '\n', etc.).
static unsigned long long sv_to_ull(std::string_view sv) noexcept {
    unsigned long long v = 0;
    for (unsigned char c : sv) {
        if (c < '0' || c > '9') break;
        v = v * 10u + static_cast<unsigned long long>(c - '0');
    }
    return v;
}

// ── /sys/fs/cgroup/sentinel/<cgroup_id>/cpu.stat ─────────────────────────────
//
// Formato (cgroups v2, una entrada "clave valor" por línea):
//   usage_usec N        ← tiempo total de CPU del cgroup en microsegundos
//   user_usec  N
//   system_usec N
//   ...
//
// Se lee usage_usec porque acumula el tiempo de CPU de TODOS los procesos del
// cgroup (proceso raíz + hijos + nietos), a diferencia de /proc/<pid>/stat
// que solo ve el proceso hijo directo y pierde los nietos (ej. 'stress').
//
// Devuelve true si se encontró la línea usage_usec.
static bool parse_cgroup_cpu(const std::string& cpu_stat_path,
                              unsigned long long& out_usage_usec) noexcept {
    std::ifstream f(cpu_stat_path);
    if (!f.is_open()) return false;

    std::string line;
    while (std::getline(f, line)) {
        const std::string_view sv(line);
        // "usage_usec " = 11 caracteres; el valor empieza en el índice 11.
        if (sv.size() > 11 && sv.substr(0, 11) == "usage_usec ") {
            out_usage_usec = sv_to_ull(sv.substr(11));
            return true;
        }
    }
    return false;
}

// ── /proc/<pid>/io ───────────────────────────────────────────────────────────
//
// Formato (una entrada "clave: valor" por línea):
//   rchar: N              ← bytes leídos por read() (incluye page cache)
//   wchar: N              ← bytes escritos por write()
//   syscr: N              ← llamadas a read()
//   syscw: N              ← llamadas a write()
//   read_bytes:  N        ← E/S real al dispositivo de bloque  ← usamos este
//   write_bytes: N        ← E/S real al dispositivo de bloque  ← usamos este
//   cancelled_write_bytes: N
//
// Se prefieren read_bytes/write_bytes sobre rchar/wchar porque excluyen
// lecturas satisfechas por el page cache, reflejando la presión real de E/S.
//
// Requiere CAP_SYS_PTRACE o ser el mismo UID/root para leer el fichero de
// otro proceso; como sentinel corre con sudo, siempre tenemos acceso.
//
// Offsets exactos (verificados en tiempo de compilación del comentario):
//   "read_bytes:"  = 11 caracteres → valor empieza en índice 12
//   "write_bytes:" = 12 caracteres → valor empieza en índice 13
static bool parse_proc_io(pid_t pid,
                           unsigned long long& out_read,
                           unsigned long long& out_write) noexcept {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/io", static_cast<int>(pid));

    std::ifstream f(path);
    if (!f.is_open()) return false;

    out_read = out_write = 0;
    bool got_r = false, got_w = false;

    std::string line;
    while (std::getline(f, line)) {
        // Crear una string_view sobre el buffer ya leído: coste O(1).
        const std::string_view sv(line);

        // Comparación de prefijo con string_view literal: O(longitud_prefijo),
        // sin allocar una subcadena nueva.
        if (!got_r && sv.size() > 12 && sv.substr(0, 11) == "read_bytes:") {
            out_read = sv_to_ull(sv.substr(12));
            got_r = true;
        } else if (!got_w && sv.size() > 13 && sv.substr(0, 12) == "write_bytes:") {
            out_write = sv_to_ull(sv.substr(13));
            got_w = true;
        }

        if (got_r && got_w) break;   // no hay nada más que nos interese
    }
    return got_r && got_w;
}

// ── Lector de archivos cgroup numéricos ──────────────────────────────────────
//
// Lee la primera línea de un pseudo-archivo cgroup v2 y la convierte a long.
// Devuelve 'fallback' (por defecto 0) si:
//   • El archivo no existe (contenedor aún no configurado o ya eliminado).
//   • El contenido es la cadena "max" (sin límite establecido).
//   • La conversión falla.
static long read_cgroup_long(const std::string& path, long fallback = 0) noexcept {
    std::ifstream f(path);
    if (!f.is_open()) return fallback;

    std::string line;
    if (!std::getline(f, line) || line.empty() || line == "max")
        return fallback;

    // std::stol puede lanzar; capturamos para no propagar al hilo.
    try {
        return std::stol(line);
    } catch (...) {
        return fallback;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// TelemetryMonitor
// ─────────────────────────────────────────────────────────────────────────────

TelemetryMonitor::~TelemetryMonitor() { stop(); }

void TelemetryMonitor::start(pid_t host_pid,
                              const std::string& cgroup_id,
                              int interval_ms) {
    // exchange(true) devuelve el valor anterior: si era true, ya estaba
    // corriendo y salimos sin lanzar un segundo hilo.
    if (running_.exchange(true)) return;

    // cgroup_id se pasa POR VALOR al hilo: el hilo tiene su propia copia y
    // no depende del lifetime del string del llamador.
    worker_ = std::thread(&TelemetryMonitor::poll_loop,
                          this, host_pid, cgroup_id, interval_ms);
}

void TelemetryMonitor::stop() {
    running_ = false;            // señal atómica al hilo
    if (worker_.joinable())
        worker_.join();          // esperar a que el hilo termine limpiamente
}

// Devuelve una copia de las métricas más recientes.
// El lock_guard se libera al salir de la función: el llamador no necesita
// ninguna sincronización adicional.
Metrics TelemetryMonitor::snapshot() const {
    std::lock_guard<std::mutex> lock(metrics_mutex_);
    return metrics_;
}

// ─────────────────────────────────────────────────────────────────────────────
// poll_loop — cuerpo del hilo de telemetría
// ─────────────────────────────────────────────────────────────────────────────
void TelemetryMonitor::poll_loop(pid_t        host_pid,
                                  std::string  cgroup_id,
                                  int          interval_ms) {
    const auto start_time = std::chrono::steady_clock::now();

    // Rutas de cgroup construidas una sola vez (fuera del bucle).
    const std::string cgroup_dir  = std::string(kCgroupBase) + cgroup_id + "/";
    const std::string cpu_stat    = cgroup_dir + "cpu.stat";
    const std::string mem_cur     = cgroup_dir + "memory.current";
    const std::string mem_max     = cgroup_dir + "memory.max";

    // ── Muestras iniciales ────────────────────────────────────────────────────
    // Leer antes del primer sleep garantiza que el primer delta de CPU e I/O
    // sea coherente (no un salto desde cero).
    CpuSample prev_cpu;
    prev_cpu.ts = std::chrono::steady_clock::now();
    {
        unsigned long long usec = 0;
        if (parse_cgroup_cpu(cpu_stat, usec))
            prev_cpu.usage_usec = usec;
    }

    IoSample prev_io;
    prev_io.ts = std::chrono::steady_clock::now();
    {
        unsigned long long rb = 0, wb = 0;
        parse_proc_io(host_pid, rb, wb);
        prev_io.read_bytes  = rb;
        prev_io.write_bytes = wb;
    }

    int misses = 0;   // contador de fallos consecutivos de lectura de cpu.stat

    // ── Bucle principal ───────────────────────────────────────────────────────
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));

        // Segunda comprobación tras el sleep: stop() puede haberse llamado
        // mientras dormíamos.
        if (!running_) break;

        const auto now = std::chrono::steady_clock::now();

        // Construir la nueva muestra sobre la pila (sin heap).
        Metrics m;

        // ── Identificación de PIDs ────────────────────────────────────────────
        // host_pid:      PID real del proceso contenedor visto desde el host.
        // container_pid: siempre 1 porque clone(CLONE_NEWPID) convierte al
        //                primer proceso del namespace en PID 1 dentro de él.
        m.host_pid      = host_pid;
        m.container_pid = 1;

        // ── Uptime ────────────────────────────────────────────────────────────
        m.uptime_secs = std::chrono::duration_cast<std::chrono::seconds>(
                            now - start_time).count();

        // ── CPU ───────────────────────────────────────────────────────────────
        //
        // Fórmula de tasa de cambio entre dos muestras consecutivas:
        //
        //   Δusage_usec = usage_usec₂ − usage_usec₁   (µs de CPU del cgroup)
        //   Δt_usec     = tiempo_real entre muestras en µs (steady_clock)
        //   cpu%        = Δusage_usec / Δt_usec × 100
        //
        // usage_usec acumula el tiempo de CPU de TODOS los procesos del cgroup
        // (raíz + hijos + nietos), por lo que captura cargas como 'stress'
        // que /proc/<pid>/stat no veía al ser procesos nietos.
        //
        // El resultado puede superar 100% en contenedores multi-hilo.
        {
            unsigned long long usec = 0;
            if (parse_cgroup_cpu(cpu_stat, usec)) {
                const double delta_usec = static_cast<double>(
                    usec - prev_cpu.usage_usec);
                const double delta_t_usec = static_cast<double>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        now - prev_cpu.ts).count());

                if (delta_t_usec > 1.0) {
                    m.cpu_percent = static_cast<float>(
                        delta_usec / delta_t_usec * 100.0);
                }

                prev_cpu.usage_usec = usec;
                prev_cpu.ts         = now;
                misses = 0;
            } else {
                // cpu.stat no está disponible.
                // Causa más probable: el contenedor terminó su ejecución.
                // Toleramos kMaxMisses fallos consecutivos antes de detener
                // el hilo para no fallar en la ventana de tiempo entre que
                // el proceso muere y que Container::run() llama a stop().
                if (++misses >= kMaxMisses) {
                    running_ = false;
                    break;
                }
            }
        }

        // ── RAM ───────────────────────────────────────────────────────────────
        // memory.current: consumo RSS real del cgroup en bytes; actualizado
        //                 por el kernel en cada alloc/free.
        // memory.max:     hard limit; 0 aquí = "max" (sin límite definido).
        m.mem_bytes = read_cgroup_long(mem_cur);
        m.mem_limit = read_cgroup_long(mem_max);

        // ── I/O de disco ──────────────────────────────────────────────────────
        //
        // Tasa [KB/s] = delta_bytes / delta_t / 1024
        //
        // Se usan read_bytes/write_bytes (E/S real al dispositivo de bloque)
        // y no rchar/wchar (que incluyen lecturas servidas por el page cache).
        // Esto refleja la presión real sobre el almacenamiento.
        {
            unsigned long long rb = 0, wb = 0;
            if (parse_proc_io(host_pid, rb, wb)) {
                const double delta_t = std::chrono::duration<double>(
                    now - prev_io.ts).count();

                if (delta_t > 1e-6) {
                    m.disk_read_kbs  = static_cast<float>(
                        static_cast<double>(rb - prev_io.read_bytes)
                        / delta_t / 1024.0);
                    m.disk_write_kbs = static_cast<float>(
                        static_cast<double>(wb - prev_io.write_bytes)
                        / delta_t / 1024.0);
                }

                prev_io.read_bytes  = rb;
                prev_io.write_bytes = wb;
                prev_io.ts          = now;
            }
            // Si /proc/<pid>/io falla (proceso muerto o sin permisos),
            // las tasas se quedan en 0 y el miss de CPU manejará la parada.
        }

        // ── Publicar métricas ─────────────────────────────────────────────────
        // El lock se adquiere solo para copiar la estructura (~16 bytes).
        // Todo el trabajo de I/O anterior se hizo sin el lock para minimizar
        // la contención con el hilo que llama a snapshot().
        {
            std::lock_guard<std::mutex> lock(metrics_mutex_);
            metrics_ = m;
        }
    }
}

} // namespace sentinel
