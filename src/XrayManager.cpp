#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "XrayManager.h"
#include "PortManager.h"
#include "Logger.h"
#include "Utils.h"
#include <thread>
#include <chrono>

XrayManager* XrayManager::instance_ = nullptr;
std::mutex XrayManager::instanceMutex_;

// P2-1: per-apiPort single-flight registry for evaluateInstanceHealthThrottled.
std::mutex XrayManager::g_portLockMapMutex;
std::map<int, std::shared_ptr<std::mutex>> XrayManager::g_portLocks;

/**
 * Bounded, crash-aware readiness check for a newly-started Xray instance.
 *
 * The wait SUCCEEDS as soon as the gRPC API port accepts a TCP connection
 * (which also implies the process is alive), so a healthy instance is reported
 * ready immediately instead of burning the full timeout.
 *
 * The wait FAILS immediately (without waiting out the timeout) if the backing
 * process has already exited — i.e. a startup flash-crash — so we never sit
 * polling a port that will never open.
 *
 * If neither happens within timeoutMs, it returns false (bounded worst case).
 */
static constexpr int INSTANCE_START_TIMEOUT_MS = 5000;
static constexpr int INSTANCE_START_STEP_MS = 100;

// Ensure Winsock is started before any socket()/connect() call in this file.
// waitInstanceReady uses raw Winsock, but previously relied on Winsock having
// been initialised elsewhere (XrayApi/DnsCache/Utils). An isolated caller that
// never touched Winsock (e.g. the XrayManagerStartupTest exe) would get
// WSANOTINITIALISED from socket() -> connect never attempted -> the API-readiness
// check always burned the full timeout. Mirror the ref-counted, success-cached
// pattern from XrayApi::ensureWinsock (mutex-guarded; a lock-free static bool
// had a startup race, and std::call_once would cache a failed WSAStartup).
static bool ensureWinsock() {
    static std::mutex mtx;
    static bool started = false;
    std::lock_guard<std::mutex> lock(mtx);
    if (started) return true;
    WSADATA wsa;
    const int rc = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (rc != 0) {
        Logger::write("[XrayManager] ensureWinsock: WSAStartup failed, error=" +
                          std::to_string(rc),
                      LogLevel::ERR);
        return false;
    }
    started = true;
    return true;
}

static bool waitInstanceReady(const XrayInstance* inst, int apiPort,
                               int timeoutMs = INSTANCE_START_TIMEOUT_MS,
                               int stepMs = INSTANCE_START_STEP_MS) {
    // The raw socket()/connect() below require Winsock to be initialised.
    // Fail fast (don't burn the timeout) if startup itself fails.
    if (!ensureWinsock()) {
        return false;
    }

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons(static_cast<uint16_t>(apiPort));

    for (int elapsed = 0; elapsed < timeoutMs; elapsed += stepMs) {
        // Crash-aware: if the Xray process has already exited (startup
        // flash-crash), do NOT keep waiting for an API port that will never
        // open — abort now instead of burning the rest of the timeout.
        // isRunning() also logs the death details (exit code + stderr tail) once.
        if (inst != nullptr && !inst->isRunning()) {
            Logger::write("[XrayManager] instance process exited before API port became ready (api="
                          + std::to_string(apiPort) + ")", LogLevel::ERR);
            return false;
        }

        SOCKET sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock != INVALID_SOCKET) {
            int rc = connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
            closesocket(sock);
            if (rc == 0) {
                return true;  // API port ready (process confirmed alive above)
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(stepMs));
    }
    return false;
}

XrayManager* XrayManager::getInstance() {
    std::lock_guard<std::mutex> lock(instanceMutex_);
    return instance_;
}

XrayManager* XrayManager::getInstance(const std::string& xrayPath, const std::string& configDir, int workers, sqlite3* db) {
    std::lock_guard<std::mutex> lock(instanceMutex_);
    if (instance_) {
        const bool backendChanged =
            (instance_->xrayPath_ != xrayPath) || (instance_->workers_ != workers);
        // 配置热更新（2026-11-20）：xray 可执行文件路径 / worker 数改变后，
        // 旧池必须立即失效。否则用户在配置对话框里改完路径点「确定」，测试
        // 仍会用进程启动时缓存的旧路径，直到重启程序 —— 表现为「配置不生效」。
        // 空闲时立即重建；有实例正在跑时保留旧池（不能拔掉正在使用它的任务），
        // 等任务结束后下一次取值自然重建。配置对话框在任务运行期间禁止保存，
        // 因此正常使用中不会走到 WARN 分支。
        if (backendChanged) {
            const int running = instance_->getInstanceCount();
            if (running == 0) {
                Logger::write("[XrayManager] backend changed (path '" + instance_->xrayPath_ +
                              "' -> '" + xrayPath + "', workers " +
                              std::to_string(instance_->workers_) + " -> " +
                              std::to_string(workers) +
                              "); recreating the idle pool with the new settings",
                              LogLevel::INFO);
                delete instance_;
                instance_ = nullptr;
            } else {
                Logger::write("[XrayManager] backend configuration changed but " +
                              std::to_string(running) + " instance(s) are still running; "
                              "the new xray settings apply when the current task finishes",
                              LogLevel::WARN);
            }
        }
    }
    if (!instance_) {
        instance_ = new XrayManager(xrayPath, configDir, workers, db);
    }
    return instance_;
}

void XrayManager::release() {
    std::lock_guard<std::mutex> lock(instanceMutex_);
    if (instance_) {
        int count = instance_->getInstanceCount();
        Logger::write("[XrayManager][release] shutting down " + std::to_string(count) + " instance(s)", LogLevel::REPORT);
        instance_->stopAll();
        // release() calls stopAll() then deletes the singleton;
        // the destructor also calls stopAll(), so if already shut down, defensively mark to skip.
        instance_->stopped_ = true;
        delete instance_;
        instance_ = nullptr;
        Logger::write("[XrayManager][release] done", LogLevel::REPORT);
    }
}

XrayManager::XrayManager(const std::string& xrayPath, const std::string& configDir, int workers, sqlite3* db)
    : xrayPath_(xrayPath), configDir_(configDir), workers_(workers), db_(db) {}

XrayManager::~XrayManager() {
    if (!stopped_) {
        stopAll();
    }
}

int XrayManager::start(int testCount) {
    return start(testCount, 1080, 10080);
}

int XrayManager::start(int count, int startPort, int apiPort) {
    if (count > workers_) {
        count = workers_;
    }
    
    Logger::write("XrayManager::start: count=" + std::to_string(count) + ", startPort=" + std::to_string(startPort) + ", apiPort=" + std::to_string(apiPort) + ", configDir=" + utils::toWindowsPath(configDir_), LogLevel::REPORT);
    
    std::vector<std::unique_ptr<XrayInstance>> startedInstances;
    int actualCount = 0;
    
    for (int i = 0; i < count; ++i) {
        // Reuse existing instance at this index if it is already running
        // to avoid unnecessary kill+restart.
        XrayInstance* existing = nullptr;
        {
            std::lock_guard<std::mutex> lock(instancesMutex_);
            if (i < static_cast<int>(instances_.size()) && instances_[i]->isRunning()) {
                existing = instances_[i].get();
            }
        }

        if (existing != nullptr) {
            Logger::write("XrayManager::start: reusing instance " + std::to_string(i)
                          + " (socks=" + std::to_string(existing->getSocksPort())
                          + ", api=" + std::to_string(existing->getApiPort()) + ")", LogLevel::INFO);
            actualCount++;
            continue;
        }

        int socksPort = PortManager::findAvailable(startPort + i, 1000);
        int apiPortAddr = PortManager::findAvailable(apiPort + i, 1000);

        if (socksPort <= 0 || apiPortAddr <= 0) {
            Logger::write("XrayManager: failed to find available ports", LogLevel::ERR);
            break;
        }

        std::unique_ptr<XrayInstance> instance = std::make_unique<XrayInstance>(xrayPath_, socksPort, apiPortAddr, configDir_, getDb());
        if (instance->start()) {
            if (!waitInstanceReady(instance.get(), apiPortAddr)) {
                Logger::write("XrayManager: API port " + std::to_string(apiPortAddr)
                              + " not ready within timeout for instance " + std::to_string(i), LogLevel::ERR);
                instance->stop();
                PortManager::freePort(socksPort);
                PortManager::freePort(apiPortAddr);
                break;
            }
            startedInstances.push_back(std::move(instance));
            actualCount++;
        } else {
            Logger::write("XrayManager: failed to start instance " + std::to_string(i), LogLevel::WARN);
            PortManager::freePort(socksPort);
            PortManager::freePort(apiPortAddr);
            break;
        }
    }
    
    // Commit started instances under lock. XrayInstance::start() (short spawn-grace
    // poll) and waitInstanceReady (bounded, crash-aware API readiness check) run
    // above without instancesMutex_ held; only the final move-in is locked.
    {
        std::lock_guard<std::mutex> lock(instancesMutex_);
        for (std::unique_ptr<XrayInstance>& inst : startedInstances) {
            instances_.push_back(std::move(inst));
        }
    }
    
    Logger::write("XrayManager::start: actualCount=" + std::to_string(actualCount), LogLevel::REPORT);
    return actualCount;
}

void XrayManager::stopAll() {
    std::lock_guard<std::mutex> lock(instancesMutex_);
    int prevSize = static_cast<int>(instances_.size());
    for (std::unique_ptr<XrayInstance>& inst : instances_) {
        inst->stop();
    }
    instances_.clear();
    PortManager::clearPorts();  // Release ports for reuse on next start
    Logger::write("[XrayManager][stopAll] cleared " + std::to_string(prevSize) + " instance(s)", LogLevel::INFO);
}

bool XrayManager::evaluateInstanceHealth(int apiPort) {
    // Phase 1 — locate the instance bound to apiPort, release its resources
    // (stop the process, free both ports) and remove it from the pool.
    // The heavy stop() call runs OUTSIDE instancesMutex_ to keep the critical
    // section short (stop() waits up to ~1s for process exit).
    // Phase 1 — locate the instance bound to apiPort, stop its process and
    // remove it from the pool. Both port reservations are deliberately KEPT
    // (see the comment at the erase below).
    // The heavy stop() call runs OUTSIDE instancesMutex_ to keep the critical
    // section short (stop() waits up to ~1s for process exit, and the
    // ~XrayInstance destructor may block on handle cleanup as well).
    int socksPort = -1;
    // P2-2: `stale` MUST be declared before the lock_guard. Declared inside,
    // its destructor would run while instancesMutex_ is still held, defeating
    // the whole point of moving stop() out of the critical section.
    std::unique_ptr<XrayInstance> stale;
    {
        std::lock_guard<std::mutex> lock(instancesMutex_);
        for (std::vector<std::unique_ptr<XrayInstance>>::iterator it = instances_.begin();
             it != instances_.end(); ++it) {
            if ((*it)->getApiPort() != apiPort) continue;

            socksPort = (*it)->getSocksPort();
            bool alive = (*it)->isRunning();
            if (!alive) {
                Logger::write("[XrayManager][evaluateInstanceHealth] instance (socks=" +
                              std::to_string(socksPort) + ", api=" + std::to_string(apiPort) +
                              ") is DEAD — releasing resources and relaunching with original config", LogLevel::ERR);
            } else {
                Logger::write("[XrayManager][evaluateInstanceHealth] instance (socks=" +
                              std::to_string(socksPort) + ", api=" + std::to_string(apiPort) +
                              ") process alive but API port unresponsive (possible hang) — releasing resources and relaunching with original config", LogLevel::WARN);
            }

            // P2-2 change 1: detach the instance here, still under the lock, so
            // the container stays consistent — but do NOT stop it here.
            stale = std::move(*it);
            instances_.erase(it);
            // P2-2 change 2: the two PortManager::freePort() calls that used to
            // sit here are gone. XrayManager::start() already registered both
            // ports in PortManager (src/PortManager.cpp:36 usedPorts_.insert),
            // and the replacement below binds the very same pair. Freeing them
            // would open a window in which another thread's findAvailable()
            // hands those ports to a different consumer — exactly the race R7
            // describes. Keeping the reservation is the fix; no reservePort()
            // is needed because the entries were never removed.
            break;
        }
    }
    if (stale) {
        // P2-2: heavy work with instancesMutex_ released, so other workers can
        // keep querying the instance list while the old process exits.
        // ~XrayInstance (via reset) also runs outside the lock, for the same
        // reason `stale` was declared before the lock_guard above.
        stale->stop();
        stale.reset();
    }

    if (socksPort < 0) {
        return false;  // no instance bound to apiPort
    }

    // Phase 2 — relaunch with the original config. The same ports yield the
    // same config file path (configDir + "/xray_config_<socksPort>.json"),
    // which XrayInstance::start() regenerates via createConfigFile().
    // start() + waitInstanceReady (bounded, crash-aware) must NOT run under instancesMutex_.
    std::unique_ptr<XrayInstance> replacement =
        // D4 (2026-10-19): db_ was missing here while the first-launch path passes
        // it. With a null db_ the instance builds a minimal config (no outbounds,
        // no routing), so every injection during the restart window failed. It must
        // match line 144 exactly.
        std::make_unique<XrayInstance>(xrayPath_, socksPort, apiPort, configDir_, getDb());
    if (replacement->start() && waitInstanceReady(replacement.get(), apiPort)) {
        Logger::write("[XrayManager][evaluateInstanceHealth] relaunched instance with original config (socks=" +
                      std::to_string(socksPort) + ", api=" + std::to_string(apiPort) + ")", LogLevel::WARN);
        std::lock_guard<std::mutex> lock(instancesMutex_);
        instances_.push_back(std::move(replacement));
        return true;
    }

    Logger::write("[XrayManager][evaluateInstanceHealth] relaunch FAILED (socks=" +
                  std::to_string(socksPort) + ", api=" + std::to_string(apiPort) +
                  ") — ports freed; instance will be re-created on next start()", LogLevel::ERR);
    replacement->stop();
    PortManager::freePort(socksPort);
    PortManager::freePort(apiPort);
    return false;  // relaunch failed — ports freed; re-created on next start()
}

XrayManager::InstanceHealthOutcome XrayManager::evaluateInstanceHealthThrottledEx(int apiPort) {
    std::shared_ptr<std::mutex> portLock;
    {
        std::lock_guard<std::mutex> mapLock(g_portLockMapMutex);
        std::map<int, std::shared_ptr<std::mutex>>::iterator it = g_portLocks.find(apiPort);
        if (it == g_portLocks.end()) {
            portLock = std::make_shared<std::mutex>();
            g_portLocks[apiPort] = portLock;
        } else {
            portLock = it->second;
        }
    }  // g_portLockMapMutex released here — before the per-port mutex is taken

    std::lock_guard<std::mutex> lock(*portLock);
    const ULONGLONG now = GetTickCount64();
    std::map<int, ULONGLONG>::iterator stamp = lastHealthRestart_.find(apiPort);
    if (stamp != lastHealthRestart_.end() && stamp->second != 0 &&
        (now - stamp->second) < kHealthRestartCooldownMs) {
        // D3: the instance is very likely already being handled by whoever armed
        // the cooldown. Report it as such instead of as a failure, so the caller
        // keeps its worker instead of retiring it.
        return InstanceHealthOutcome::Throttled;
    }
    lastHealthRestart_[apiPort] = now;  // arm the cooldown even if the relaunch fails
    return evaluateInstanceHealth(apiPort) ? InstanceHealthOutcome::Relaunched
                                           : InstanceHealthOutcome::RelaunchFailed;
}

bool XrayManager::evaluateInstanceHealthThrottled(int apiPort) {
    // D3: preserved exactly as before — only a real, successful relaunch is true.
    return evaluateInstanceHealthThrottledEx(apiPort) == InstanceHealthOutcome::Relaunched;
}

XrayInstance* XrayManager::getInstance(int index) {
    std::lock_guard<std::mutex> lock(instancesMutex_);
    if (index >= 0 && index < static_cast<int>(instances_.size())) {
        return instances_[index].get();
    }
    return nullptr;
}

int XrayManager::getInstanceCount() const {
    std::lock_guard<std::mutex> lock(instancesMutex_);
    return static_cast<int>(instances_.size());
}

std::vector<std::pair<int, int>> XrayManager::getPortPairs() {
    std::lock_guard<std::mutex> lock(instancesMutex_);
    std::vector<std::pair<int, int>> pairs;
    for (std::unique_ptr<XrayInstance>& inst : instances_) {
        pairs.push_back({inst->getSocksPort(), inst->getApiPort()});
    }
    return pairs;
}