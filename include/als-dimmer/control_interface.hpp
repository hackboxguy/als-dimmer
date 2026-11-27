#ifndef ALS_DIMMER_CONTROL_INTERFACE_HPP
#define ALS_DIMMER_CONTROL_INTERFACE_HPP

#include "state_manager.hpp"
#include "config.hpp"
#include <string>
#include <vector>
#include <memory>
#include <thread>
#include <mutex>
#include <atomic>

namespace als_dimmer {

struct SystemStatus {
    OperatingMode mode;
    float lux;
    int target_brightness;
    int current_brightness;
    std::string zone;
    bool sensor_healthy;
    int manual_resume_in_sec;  // Time until auto-resume (for MANUAL_TEMPORARY)
    int uptime_sec;
};

enum class SocketType {
    TCP,
    UNIX
};

// Returned by getNextCommand() so the caller can reply to the correct client
struct QueuedCommand {
    std::string command;
    int client_fd = -1;
    bool close_after_response = false;  // Caller should close FD after sending response
};

class ControlInterface {
public:
    ControlInterface(const ControlConfig& config);
    ~ControlInterface();

    // Start listening for connections
    bool start();

    // Stop listening and close all connections
    void stop();

    // Check if a command is available
    bool hasCommand();

    // Get next command with originating client FD
    QueuedCommand getNextCommand();

    // Send response to a specific client
    void sendResponseTo(int client_fd, const std::string& response);

    // Broadcast message to all connected clients
    void broadcast(const std::string& message);

    // Update system status (for GET_STATUS command)
    void updateStatus(const SystemStatus& status);

private:
    void acceptTcpClients();
    void acceptUnixClients();
    void handleClient(int client_fd, SocketType socket_type);
    void startClientThread(int client_fd, SocketType socket_type);
    std::string processJsonCommand(const std::string& json_command);
    bool createUnixSocket();
    bool setUnixSocketPermissions();
    void removeStaleUnixSocket();

    ControlConfig config_;

    // TCP socket
    int tcp_server_fd_;
    std::thread tcp_accept_thread_;

    // Unix socket
    int unix_server_fd_;
    std::thread unix_accept_thread_;

    std::atomic<bool> running_;

    // One handler thread per connection. A finished handler is joined by the next accept
    // (startClientThread), so the vector holds only the live ones plus those finished since the
    // last accept; without that every connection left an exited, unjoined thread behind (its
    // 8 MB stack mapped, ~12 KB resident) until stop(). Both accept threads add to it.
    struct ClientThread {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<ClientThread> client_threads_;
    std::mutex client_threads_mutex_;
    std::vector<int> client_fds_;
    std::mutex clients_mutex_;

    // Command queue
    struct CommandEntry {
        std::string command;
        int client_fd;
        SocketType socket_type;
        bool close_after_response;  // FD should be closed after response is sent
    };
    std::vector<CommandEntry> command_queue_;
    std::mutex queue_mutex_;

    // System status
    SystemStatus status_;
    std::mutex status_mutex_;
};

} // namespace als_dimmer

#endif // ALS_DIMMER_CONTROL_INTERFACE_HPP
