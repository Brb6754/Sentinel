#pragma once
#include "sentinel/cgroup_manager.h"
#include <atomic>
#include <string>
#include <vector>

namespace sentinel {

enum class ContainerState { CREATED, RUNNING, STOPPED };

struct ContainerConfig {
    std::string id;
    std::string rootfs_path;
    std::string hostname;
    std::string command;
    std::vector<std::string> args;
    long memory_limit_bytes = 0;
    // 1-100 → porcentaje de CPU para cpu.max en cgroups v2.
    // 0 ó >100 → sin límite de CPU.
    int cpu_shares = 0;
};

class Container {
public:
    explicit Container(ContainerConfig cfg);
    ~Container();

    int  run();
    int  stop();
    ContainerState      state()    const;
    pid_t               host_pid() const;
    const std::string&  id()       const;
    CgroupManager&      cgroup();

private:
    ContainerConfig          cfg_;
    ContainerState           state_    = ContainerState::CREATED;
    std::atomic<pid_t>       host_pid_{-1};
    // Debe declararse después de cfg_: su constructor usa cfg_.id.
    CgroupManager            cgroup_;
};

} // namespace sentinel
