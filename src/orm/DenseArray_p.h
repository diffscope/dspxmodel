#ifndef DSPXMODEL_DENSEARRAY_P_H
#define DSPXMODEL_DENSEARRAY_P_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <dini/errors.h>

namespace dspx::orm {

    template <typename UInt>
    void writeLittleEndian(std::uint8_t *out, UInt value) {
        for (std::size_t i = 0; i < sizeof(UInt); ++i) {
            out[i] = static_cast<std::uint8_t>(value >> (8 * i));
        }
    }

    template <typename UInt>
    UInt readLittleEndian(const std::uint8_t *in) {
        UInt value = 0;
        for (std::size_t i = 0; i < sizeof(UInt); ++i) {
            value |= static_cast<UInt>(in[i]) << (8 * i);
        }
        return value;
    }

    inline int recordIndex(std::size_t offset, std::size_t width) {
        if (offset % width != 0 || offset / width > std::numeric_limits<int>::max()) {
            throw dini::RecoveryError("invalid dense array byte offset");
        }
        return static_cast<int>(offset / width);
    }

    inline std::size_t byteOffset(int index, std::size_t width) {
        if (static_cast<std::size_t>(index) > std::numeric_limits<std::size_t>::max() / width) {
            throw dini::ConstraintError("dense array exceeds maximum byte length");
        }
        return static_cast<std::size_t>(index) * width;
    }

    inline std::size_t maxDenseByteLength(std::size_t width) {
        return std::min(static_cast<std::size_t>(std::numeric_limits<int>::max()),
                        std::numeric_limits<std::size_t>::max() / width) * width;
    }

    template <typename Private, typename Array, typename Values>
    void applyDenseSplice(Array *array, int index, int length, const Values &values) {
        auto *d = Private::get(array);
        if (!d->suppressNotifications) {
            emit array->aboutToSplice(index, length, values);
            d->applySplice(index, length, values, true);
            emit array->spliced(index, length, values);
        }
    }

    template <typename Private, typename Array>
    void applyDenseRotation(Array *array, int first, int middle, int last) {
        auto *d = Private::get(array);
        if (!d->suppressNotifications) {
            emit array->aboutToRotate(first, middle, last);
            d->applyRotate(first, middle, last, true);
            emit array->rotated(first, middle, last);
        }
    }

}

#endif // DSPXMODEL_DENSEARRAY_P_H
