#ifndef DSPXMODEL_HANDLE_H
#define DSPXMODEL_HANDLE_H

#include <compare>
#include <functional>

#include <dspxmodelORM/DSPXModelORMGlobal.h>

namespace dspx {

    struct Handle {
        quint64 d = 0;

        auto operator<=>(const Handle &) const = default;
        bool operator==(const Handle &) const = default;
        bool operator!=(const Handle &) const = default;

        friend size_t qHash(const Handle &handle, size_t seed = 0) {
            return qHash(handle.d, seed);
        }

        constexpr bool isNull() const {
            return !d;
        }
        constexpr operator bool() const {
            return d;
        }
    };

}

namespace std {

    template <>
    struct hash<dspx::Handle> {
        size_t operator()(const dspx::Handle &handle) const noexcept {
            return std::hash<quintptr>{}(handle.d);
        }
    };

}

#endif // DSPXMODEL_HANDLE_H
