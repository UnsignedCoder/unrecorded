#pragma once
// Raw descriptor I/O for the jsbox loop: one implementation per platform (JsBoxIoWin.cpp over the
// CRT's _read/_write, JsBoxIoPosix.cpp over read/send), so JsBoxLoop.cpp has no #ifdef.

#include <cstddef>
#include <string_view>

namespace unsignedhx::jsbox {

    /** @brief Reads up to Size bytes; returns the count, 0 at end of input, -1 on error. Retries EINTR. */
    long ReadSome(int Fd, char* Buffer, std::size_t Size);

    /** @brief Writes all of Bytes; false if the peer is gone. Never raises SIGPIPE. */
    bool WriteAll(int Fd, std::string_view Bytes);

    /** @brief Puts descriptors 0 and 1 in binary mode (no CRLF translation on Windows; nothing elsewhere). */
    void UseBinaryStdio();

} // namespace unsignedhx::jsbox
