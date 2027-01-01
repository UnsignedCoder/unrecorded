#include "jsbox/JsBoxIo.h"

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <climits>

namespace unsignedhx::jsbox {

long ReadSome(const int Fd, char* Buffer, const std::size_t Size) {
    const int Got = _read(Fd, Buffer, static_cast<unsigned>(std::min<std::size_t>(Size, INT_MAX)));
    return Got < 0 ? -1 : static_cast<long>(Got);
}

bool WriteAll(const int Fd, std::string_view Bytes) {
    while (!Bytes.empty()) {
        const int Wrote = _write(Fd, Bytes.data(), static_cast<unsigned>(std::min<std::size_t>(Bytes.size(), INT_MAX)));
        if (Wrote <= 0) {
            return false;
        }
        Bytes.remove_prefix(static_cast<std::size_t>(Wrote));
    }
    return true;
}

void UseBinaryStdio() {
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
}

}// namespace unsignedhx::jsbox
