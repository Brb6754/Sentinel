#include "sentinel/namespace_manager.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>
#include <string>

#include <sched.h>        // clone(), CLONE_NEW*
#include <signal.h>       // SIGCHLD
#include <sys/mount.h>    // mount(), MS_*
#include <sys/stat.h>     // stat(), mkdir()
#include <sys/types.h>    // pid_t
#include <unistd.h>       // chroot(), chdir(), sethostname(), execv()

namespace sentinel {

// ─────────────────────────────────────────────────────────────────────────────
// Constantes
// ─────────────────────────────────────────────────────────────────────────────

static constexpr size_t kChildStackSize = 8 * 1024 * 1024;   // 8 MiB

// ─────────────────────────────────────────────────────────────────────────────
// Estructura que transporta argumentos al hijo a través de clone()
//
// clone() sin CLONE_VM crea una copia COW del espacio de direcciones del padre.
// El hijo ve los mismos datos (mismas direcciones virtuales), por lo que los
// punteros dentro de esta estructura son válidos hasta que el hijo llame a
// execv() y reemplace su imagen de proceso.
// ─────────────────────────────────────────────────────────────────────────────
struct ChildContext {
    const char*              rootfs;
    const char*              hostname;
    const char*              command;     // ruta absoluta dentro del rootfs
    std::vector<const char*> argv;        // argv[0] = command; termina en nullptr
};

// ─────────────────────────────────────────────────────────────────────────────
// Helpers
// ─────────────────────────────────────────────────────────────────────────────

// Crea 'path' si no existe; tolera EEXIST.
static int ensure_dir(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
        return 0;
    if (mkdir(path.c_str(), 0755) < 0 && errno != EEXIST) {
        perror(("[sentinel] mkdir " + path).c_str());
        return -1;
    }
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// child_fn — se ejecuta dentro de los nuevos namespaces
//
// Esta función es el "puente" (bridge) que recibe clone().
// Pasos:
//   1. UTS  → sethostname()
//   2. MNT  → marcar árbol de montajes como privado (MS_PRIVATE) para evitar
//              que nuestros montajes se propaguen al namespace del host.
//   3. FS   → chroot() hacia el rootfs de Debian
//   4. FS   → chdir("/") — obligatorio después de chroot
//   5. MNT  → montar procfs fresco, visible SOLO dentro del namespace PID
//   6. EXEC → execv() reemplaza la imagen del proceso con el comando pedido
//
// Todas las rutas de error terminan con _exit() para evitar el flush de los
// buffers stdio del padre (que son COW-compartidos hasta que se escriban).
// ─────────────────────────────────────────────────────────────────────────────
static int child_fn(void* arg) {
    auto* ctx = static_cast<ChildContext*>(arg);

    // ── 1. Hostname (namespace UTS) ───────────────────────────────────────────
    if (sethostname(ctx->hostname, std::strlen(ctx->hostname)) < 0) {
        perror("[sentinel/child] sethostname");
        _exit(1);
    }

    // ── 2. Aislar árbol de montajes (namespace MNT) ───────────────────────────
    // Sin esta llamada, los montajes del hijo propagan al padre si el punto
    // de montaje raíz es "shared" (comportamiento por defecto en muchos distros).
    // MS_REC garantiza que todos los submontajes también queden privados.
    if (mount("", "/", "", MS_REC | MS_PRIVATE, nullptr) < 0) {
        perror("[sentinel/child] mount --make-rprivate /");
        _exit(1);
    }

    // ── 3. chroot: cambiar raíz del sistema de archivos ──────────────────────
    if (chroot(ctx->rootfs) < 0) {
        perror("[sentinel/child] chroot");
        _exit(1);
    }

    // ── 4. chdir: navegar al nuevo '/' (requerido después de chroot) ──────────
    // Si se omite, el directorio de trabajo actual apunta fuera del rootfs.
    if (chdir("/") < 0) {
        perror("[sentinel/child] chdir /");
        _exit(1);
    }

    // ── 5. Montar /proc del namespace PID del contenedor ─────────────────────
    // 'ps', 'top', 'kill' solo verán los PIDs internos del contenedor.
    // Flags de hardening estándar: sin SUID, sin ejecución, sin dispositivos.
    if (mount("proc", "/proc", "proc",
              MS_NOSUID | MS_NOEXEC | MS_NODEV, nullptr) < 0) {
        perror("[sentinel/child] mount /proc");
        _exit(1);
    }

    // ── 6. exec: reemplazar imagen del proceso ────────────────────────────────
    // A partir de aquí el hijo es el comando pedido por el usuario.
    // argv ya está null-terminated (construido por launch()).
    execv(ctx->command, const_cast<char* const*>(ctx->argv.data()));

    // execv solo retorna si falla
    perror(("[sentinel/child] execv " + std::string(ctx->command)).c_str());
    _exit(1);
}

// ─────────────────────────────────────────────────────────────────────────────
// NamespaceManager
// ─────────────────────────────────────────────────────────────────────────────

NamespaceManager::NamespaceManager(NamespaceFlags flags) : flags_(flags) {}

// Construye el bitmask de flags para clone().
// SIGCHLD garantiza que el padre reciba la señal cuando el hijo termina,
// lo que permite usar waitpid() de forma estándar.
int NamespaceManager::build_clone_flags() const {
    int f = SIGCHLD;
    if (flags_.pid) f |= CLONE_NEWPID;
    if (flags_.mnt) f |= CLONE_NEWNS;
    if (flags_.uts) f |= CLONE_NEWUTS;
    if (flags_.net) f |= CLONE_NEWNET;
    if (flags_.ipc) f |= CLONE_NEWIPC;
    return f;
}

pid_t NamespaceManager::launch(const std::string& rootfs_path,
                                const std::string& hostname,
                                const std::string& command,
                                const std::vector<std::string>& args) {
    // ── Validar rootfs ────────────────────────────────────────────────────────
    struct stat st{};
    if (stat(rootfs_path.c_str(), &st) < 0 || !S_ISDIR(st.st_mode)) {
        std::fprintf(stderr,
            "[sentinel] rootfs '%s' no existe o no es un directorio\n",
            rootfs_path.c_str());
        return -1;
    }

    // El directorio /proc debe existir dentro del rootfs antes del chroot.
    if (ensure_dir(rootfs_path + "/proc") < 0) return -1;

    // ── Construir argv para execv ─────────────────────────────────────────────
    // argv_storage mantiene las copias de los strings; ctx.argv tiene los
    // punteros c_str() correspondientes. Ambos viven hasta después de clone(),
    // y el hijo COW-copia todo el heap, así que los punteros siguen siendo
    // válidos en el espacio de direcciones del hijo.
    std::vector<std::string> argv_storage;
    argv_storage.reserve(args.size() + 1);
    argv_storage.push_back(command);           // argv[0] = nombre del programa
    for (const auto& a : args)
        argv_storage.push_back(a);

    ChildContext ctx{};
    ctx.rootfs   = rootfs_path.c_str();
    ctx.hostname = hostname.c_str();
    ctx.command  = command.c_str();
    ctx.argv.reserve(argv_storage.size() + 1);
    for (const auto& s : argv_storage)
        ctx.argv.push_back(s.c_str());
    ctx.argv.push_back(nullptr);               // execv requiere terminador nulo

    // ── Pila del hijo ─────────────────────────────────────────────────────────
    // x86-64 y ARM64 tienen pila descendente: pasamos el extremo superior.
    // El vector vive en el heap del padre; COW lo hace accesible al hijo.
    std::vector<char> stack(kChildStackSize);
    char* stack_top = stack.data() + kChildStackSize;

    // ── clone() ───────────────────────────────────────────────────────────────
    const int clone_flags = build_clone_flags();
    const pid_t child_pid = ::clone(child_fn, stack_top, clone_flags, &ctx);
    if (child_pid < 0) {
        perror("[sentinel] clone");
        return -1;
    }

    std::printf("[sentinel] contenedor '%s' lanzado — PID host: %d\n",
                hostname.c_str(), child_pid);
    return child_pid;
}

} // namespace sentinel
