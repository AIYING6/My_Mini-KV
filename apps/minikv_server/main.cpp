#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "minikv/db.h"
#include "minikv/tcp_protocol.h"

namespace {

bool WriteSocketAll(int fd, const std::string& data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t written = ::write(fd, data.data() + offset, data.size() - offset);
        if (written > 0) {
            offset += static_cast<std::size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

std::string StatsPayload(minikv::DB* db) {
    const auto stats = db->runtime_stats();
    std::ostringstream out;
    out << "writers=" << stats.writer_count
        << " group_commits=" << stats.group_commit_count
        << " wal_syncs=" << stats.wal_sync_count
        << " max_group_writers=" << stats.max_group_writers
        << " background_flushes=" << stats.background_flush_count
        << " background_compactions=" << stats.background_compaction_count
        << " write_stalls=" << stats.write_stall_count
        << " write_stall_us=" << stats.write_stall_micros
        << " memtable_entries=" << db->memtable_entries()
        << " immutable_entries=" << db->immutable_memtable_entries()
        << " sstables=" << db->sstable_count();
    return out.str();
}

std::string ExecuteCommand(const minikv::TcpCommand& command, minikv::DB* db, bool* quit) {
    switch (command.type) {
        case minikv::TcpCommandType::Ping:
            return minikv::EncodeTcpOk("PONG");
        case minikv::TcpCommandType::Health: {
            const auto status = db->background_status();
            return status.ok() ? minikv::EncodeTcpOk("status=ok")
                               : minikv::EncodeTcpError(status);
        }
        case minikv::TcpCommandType::Stats:
            return minikv::EncodeTcpOk(StatsPayload(db));
        case minikv::TcpCommandType::Quit:
            *quit = true;
            return minikv::EncodeTcpOk();
        case minikv::TcpCommandType::Put: {
            const auto status = db->Put(command.args[0], command.args[1]);
            return status.ok() ? minikv::EncodeTcpOk() : minikv::EncodeTcpError(status);
        }
        case minikv::TcpCommandType::Delete: {
            const auto status = db->Delete(command.args[0]);
            return status.ok() ? minikv::EncodeTcpOk() : minikv::EncodeTcpError(status);
        }
        case minikv::TcpCommandType::Get: {
            std::string value;
            const auto status = db->Get(command.args[0], &value);
            return status.ok() ? minikv::EncodeTcpOk(value) : minikv::EncodeTcpError(status);
        }
        case minikv::TcpCommandType::Scan: {
            std::vector<minikv::ScanEntry> rows;
            const auto status = db->Scan(command.args[0], command.args[1], &rows);
            if (!status.ok()) {
                return minikv::EncodeTcpError(status);
            }
            std::string reply = "OK";
            for (const auto& row : rows) {
                reply += " " + row.key + "=" + row.value;
            }
            reply += '\n';
            return reply;
        }
        case minikv::TcpCommandType::ScanReverse: {
            std::vector<minikv::ScanEntry> rows;
            const auto status =
                db->ScanReverse(command.args[0], command.args[1], &rows);
            if (!status.ok()) {
                return minikv::EncodeTcpError(status);
            }
            std::string reply = "OK";
            for (const auto& row : rows) {
                reply += " " + row.key + "=" + row.value;
            }
            reply += '\n';
            return reply;
        }
    }
    return "ERR unsupported command\n";
}

void ServeClient(int client_fd, minikv::DB* db) {
    std::string buffer;
    char chunk[1024];
    bool quit = false;

    while (!quit) {
        const ssize_t bytes_read = ::read(client_fd, chunk, sizeof(chunk));
        if (bytes_read <= 0) {
            break;
        }
        buffer.append(chunk, static_cast<std::size_t>(bytes_read));

        while (!quit) {
            const auto newline = buffer.find('\n');
            if (newline == std::string::npos) {
                break;
            }
            const std::string line = buffer.substr(0, newline);
            buffer.erase(0, newline + 1);

            minikv::TcpCommand command;
            const auto parse_status = minikv::ParseTcpCommand(line, &command);
            const std::string reply =
                parse_status.ok() ? ExecuteCommand(command, db, &quit)
                                  : minikv::EncodeTcpError(parse_status);
            if (!WriteSocketAll(client_fd, reply)) {
                quit = true;
            }
        }
    }
    ::close(client_fd);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: minikv-server <db-dir> <port> [workers]\n";
        return 2;
    }

    minikv::DBOptions options;
    std::unique_ptr<minikv::DB> db;
    const auto open_status = minikv::DB::Open(options, argv[1], &db);
    if (!open_status.ok()) {
        std::cerr << open_status.ToString() << '\n';
        return 1;
    }

    const std::size_t worker_count =
        argc > 3 ? std::max<std::size_t>(1U, std::stoull(argv[3])) : 4U;
    const int server_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (server_fd < 0) {
        return 1;
    }

    int reuse_address = 1;
    (void)::setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse_address, sizeof(reuse_address));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<std::uint16_t>(std::stoi(argv[2])));
    if (::bind(server_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
        ::listen(server_fd, 64) < 0) {
        perror("listen");
        ::close(server_fd);
        return 1;
    }

    std::mutex mutex;
    std::condition_variable cv;
    std::deque<int> pending_clients;
    bool stop = false;
    std::vector<std::thread> workers;
    workers.reserve(worker_count);

    for (std::size_t i = 0; i < worker_count; ++i) {
        workers.emplace_back([&] {
            for (;;) {
                int client_fd = -1;
                {
                    std::unique_lock lock(mutex);
                    cv.wait(lock, [&] { return stop || !pending_clients.empty(); });
                    if (stop && pending_clients.empty()) {
                        return;
                    }
                    client_fd = pending_clients.front();
                    pending_clients.pop_front();
                }
                ServeClient(client_fd, db.get());
            }
        });
    }

    std::cout << "listening=127.0.0.1:" << argv[2] << " workers=" << worker_count << '\n';
    for (;;) {
        const int client_fd = ::accept4(server_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        {
            std::lock_guard lock(mutex);
            pending_clients.push_back(client_fd);
        }
        cv.notify_one();
    }

    {
        std::lock_guard lock(mutex);
        stop = true;
    }
    cv.notify_all();
    for (auto& worker : workers) {
        worker.join();
    }
    ::close(server_fd);
    return db->Close().ok() ? 0 : 1;
}
