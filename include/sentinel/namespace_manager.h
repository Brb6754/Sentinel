#pragma once
#include <string>
#include <vector>
#include <sys/types.h>   // pid_t

namespace sentinel {

struct NamespaceFlags {
    bool pid  = true;
    bool mnt  = true;
    bool uts  = true;
    bool net  = false;
    bool ipc  = false;
};

class NamespaceManager {
public:
    explicit NamespaceManager(NamespaceFlags flags);

    // Crea el proceso hijo aislado con clone(). Devuelve el PID real del host
    // (desde la perspectiva del kernel) o -1 si algo falla.
    // El hijo ejecuta 'command' con 'args' dentro del rootfs dado.
    pid_t launch(const std::string& rootfs_path,
                 const std::string& hostname,
                 const std::string& command,
                 const std::vector<std::string>& args);

private:
    NamespaceFlags flags_;
    int build_clone_flags() const;
};

} // namespace sentinel
