#include "jsbox/JsBoxIo.h"

#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>

namespace unsignedhx::jsbox {

long ReadSome(const int Fd, char* Buffer, const std::size_t Size) {
    while (true) {
        const ssize_t Got = read(Fd, Buffer, Size);
        if (Got >= 0) {
            return static_cast<long>(Got);
        }
        if (errno != EINTR) {
            return -1;
        }
    }
}

bool WriteAll(const int Fd, std::string_view Bytes) {
    while (!Bytes.empty()) {
        // send() with MSG_NOSIGNAL: a closed peer is an error, not a SIGPIPE; pipes and files use write().
        ssize_t Wrote = send(Fd, Bytes.data(), Bytes.size(), MSG_NOSIGNAL);
        if (Wrote < 0 && errno == ENOTSOCK) {
            Wrote = write(Fd, Bytes.data(), Bytes.size());
        }
        if (Wrote < 0 && errno == EINTR) {
            continue;
        }
        if (Wrote <= 0) {
            return false;
        }
        Bytes.remove_prefix(static_cast<std::size_t>(Wrote));
    }
    return true;
}

void UseBinaryStdio() {}

}// namespace unsignedhx::jsbox
